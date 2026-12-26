/*
 * FactoryManager.cpp
 *
 *  Created on: Dec 1, 2014
 *      Author: rlcevg
 */

#include "module/FactoryManager.h"
#include "module/EconomyManager.h"
#include "module/BuilderManager.h"
#include "module/MilitaryManager.h"
#include "setup/SetupManager.h"
#include "terrain/TerrainManager.h"
#include "task/NilTask.h"
#include "task/IdleTask.h"
#include "task/static/WaitTask.h"
#include "task/static/RepairTask.h"
#include "task/static/ReclaimTask.h"
#include "task/builder/FactoryTask.h"
#include "map/ThreatMap.h"
#include "unit/FactoryData.h"
#include "CircuitAI.h"
#include "util/Scheduler.h"
#include "util/Utils.h"
#include "json/json.h"

#include "spring/SpringCallback.h"

#include "AIFloat3.h"
#include "AISCommands.h"
#include "Command.h"
#include "Feature.h"
#include "Log.h"

#include <algorithm>
#include <iterator>

namespace circuit {

using namespace springai;

// The engine's idle: no orders left
static bool IsIdle(CCircuitUnit* unit)
{
	auto commands = unit->GetUnit()->GetCurrentCommands();
	const bool isIdle = commands.empty();
	utils::free_clear(commands);
	return isIdle;
}

CFactoryManager::CFactoryManager(CCircuitAI* circuit)
		: IUnitModule(circuit)
		, updateIterator(0)
		, factoryPower(.0f)
		, assistDef(nullptr)
		, bpRatio(1.f)
		, bpSpotsPer(0.f)
		, bpSpotsMax(0)
		, reWeight(.5f)
{
	circuit->GetScheduler()->RunOnInit(std::make_shared<CGameTask>(&CFactoryManager::Init, this));

	/*
	 * factory handlers
	 */
	auto factoryCreatedHandler = [this](CCircuitUnit* unit, CCircuitUnit* builder) {
		if (unit->GetTask() == nullptr) {
			unit->SetManager(this);
			nilTask->AssignTo(unit);
			this->circuit->AddActionUnit(unit);
		}

		CTerrainManager* terrainMgr = this->circuit->GetTerrainManager();
		terrainMgr->AddZoneOwn(unit->GetPos(this->circuit->GetLastFrame()));
	};
	auto factoryFinishedHandler = [this](CCircuitUnit* unit) {
		if (unit->GetTask() == nullptr) {
			unit->SetManager(this);
			this->circuit->AddActionUnit(unit);
		}
		idleTask->AssignTo(unit);

		TRY_UNIT(this->circuit, unit,
			unit->GetUnit()->SetRepeat(false);
			unit->GetUnit()->SetIdleMode(0);
		)

		int frame = this->circuit->GetLastFrame();
		if (factories.empty() && (this->circuit->GetBuilderManager()->GetWorkerCount() <= 2)) {
			this->circuit->GetEconomyManager()->OpenStrategy(unit->GetCircuitDef(), unit->GetPos(frame));
		}

		EnableFactory(unit);
	};
	// factory.restart: factories and nanos get jobs in events (UnitFinished, AssistNear), not only from the idle pass
	// 20 frames on. A UnitIdle that comes once the new orders are given is the last job's: a unit with orders isn't
	// idle. Acting on it would end a repair or queue a second unit. A factory's Build reaches its queue a frame or more
	// later, so CRecruitTask::OnUnitIdle also skips an idle that soon after its own order
	auto staticIdleHandler = [](CCircuitUnit* unit) {
		if (IsIdle(unit)) {
			unit->GetTask()->OnUnitIdle(unit);
		}
	};
	auto factoryDestroyedHandler = [this](CCircuitUnit* unit, CEnemyInfo* attacker) {
		IUnitTask* task = unit->GetTask();
		task->OnUnitDestroyed(unit, attacker);  // can change task
		unit->GetTask()->RemoveAssignee(unit);  // Remove unit from IdleTask

		if (unit->GetTask()->GetType() != IUnitTask::Type::NIL) {
			RecordLoss(unit);  // before DisableFactory: its replacement (checkBuilderFactory) looks at the lost spot
		}

		// NOTE: Do not del if factory rotation wanted
//		DelFactory(unit->GetCircuitDef());
		DisableFactory(unit);

		CTerrainManager* terrainMgr = this->circuit->GetTerrainManager();
		terrainMgr->DelZoneOwn(unit->GetPos(this->circuit->GetLastFrame()));
	};

	/*
	 * armnanotc handlers
	 */
	auto assistCreatedHandler = [this](CCircuitUnit* unit, CCircuitUnit* builder) {
		if (unit->GetTask() == nullptr) {
			unit->SetManager(this);
			nilTask->AssignTo(unit);
			this->circuit->AddActionUnit(unit);
		}
	};
	auto assistFinishedHandler = [this](CCircuitUnit* unit) {
		if (unit->GetTask() == nullptr) {
			unit->SetManager(this);
			this->circuit->AddActionUnit(unit);
		}
		idleTask->AssignTo(unit);

		int frame = this->circuit->GetLastFrame();
		const AIFloat3& assPos = unit->GetPos(frame);
		TRY_UNIT(this->circuit, unit,
			unit->CmdPriority(0);
		)

		// check factory nano belongs to
		const float radius = unit->GetCircuitDef()->GetBuildDistance();
		const float sqRadius = SQUARE(radius);
		std::set<CCircuitUnit*>& facs = assists[unit];
		orphanFrame = -1;
		for (SFactory& fac : factories) {
			if (assPos.SqDistance2D(fac.unit->GetPos(frame)) >= sqRadius) {
				continue;
			}
			fac.nanos.insert(unit);
			facs.insert(fac.unit);
		}
		if (!facs.empty()) {
			factoryPower += unit->GetBuildSpeed();

			bool isInHaven = false;
			for (const AIFloat3& hav : havens) {
				if (assPos.SqDistance2D(hav) < sqRadius) {
					isInHaven = true;
					break;
				}
			}
			if (!isInHaven) {
				havens.push_back(assPos);
				// TODO: Send HavenFinished message?
			}
		}
	};
	auto assistDestroyedHandler = [this](CCircuitUnit* unit, CEnemyInfo* attacker) {
		IUnitTask* task = unit->GetTask();
		task->OnUnitDestroyed(unit, attacker);  // can change task
		unit->GetTask()->RemoveAssignee(unit);  // Remove unit from IdleTask

		if (task->GetType() == IUnitTask::Type::NIL) {
			return;
		}
		const AIFloat3& assPos = unit->GetPos(this->circuit->GetLastFrame());
		const float radius = unit->GetCircuitDef()->GetBuildDistance();
		const float sqRadius = SQUARE(radius);
		for (SFactory& fac : factories) {
			if ((fac.nanos.erase(unit) == 0) || !fac.nanos.empty()) {
				continue;
			}
			auto it = havens.begin();
			while (it != havens.end()) {
				if (it->SqDistance2D(assPos) < sqRadius) {
//					it = havens.erase(it);  // NOTE: micro-opt
					*it = havens.back();
					havens.pop_back();
					// TODO: Send HavenDestroyed message?
				} else {
					++it;
				}
			}
		}
		if (!assists[unit].empty()) {
			factoryPower -= unit->GetBuildSpeed();
		}
		assists.erase(unit);
		lostNanos.erase(unit);
		orphanFrame = -1;
	};

	float maxBuildDist = SQUARE_SIZE * 2;
	CCircuitDef* commDef = circuit->GetSetupManager()->GetCommChoice();

	for (CCircuitDef& cdef : circuit->GetCircuitDefs()) {
		// Auto-assign roles
		auto setRoles = [&cdef](CCircuitDef::RoleT type) {
			cdef.SetMainRole(type);
			cdef.AddEnemyRole(type);
			cdef.AddRole(type);
		};
		if (cdef.IsAbleToFly()) {
			setRoles(ROLE_TYPE(AIR));
		} else if (!cdef.IsMobile() && cdef.IsAttacker() && cdef.HasAntiLand()) {
			setRoles(ROLE_TYPE(STATIC));
		} else if (cdef.GetDef()->IsBuilder() && cdef.IsBuilder() && !cdef.IsRoleComm()) {
			setRoles(ROLE_TYPE(BUILDER));
		}
		if (cdef.IsRoleComm()) {
			// NOTE: Omit AddRole to exclude commanders from response
			cdef.SetMainRole(ROLE_TYPE(BUILDER));
			cdef.AddEnemyRole(ROLE_TYPE(COMM));
		}
	}

	ReadConfig();

	for (CCircuitDef& cdef : circuit->GetCircuitDefs()) {
		if (cdef.IsMobile() || !cdef.GetDef()->IsBuilder()) {
			continue;
		}

		CCircuitDef::Id unitDefId = cdef.GetId();
		if (cdef.IsBuilder() && (factoryDefs.find(unitDefId) != factoryDefs.end())) {
			createdHandler[unitDefId] = factoryCreatedHandler;
			finishedHandler[unitDefId] = factoryFinishedHandler;
			idleHandler[unitDefId] = staticIdleHandler;
			destroyedHandler[unitDefId] = factoryDestroyedHandler;
		} else if (cdef.IsAbleToAssist() &&
			(std::max(cdef.GetDef()->GetXSize(), cdef.GetDef()->GetZSize()) * SQUARE_SIZE < cdef.GetBuildDistance()))
		{
			createdHandler[unitDefId] = assistCreatedHandler;
			finishedHandler[unitDefId] = assistFinishedHandler;
			idleHandler[unitDefId] = staticIdleHandler;
			destroyedHandler[unitDefId] = assistDestroyedHandler;
			if (commDef->CanBuild(&cdef) && (maxBuildDist < cdef.GetBuildDistance())) {
				maxBuildDist = cdef.GetBuildDistance();
				assistDef = &cdef;
			}
			cdef.SetIsAssist(true);
		}
	}

	if (assistDef == nullptr) {
		assistDef = circuit->GetEconomyManager()->GetDefaultDef();
	}

	factoryData = circuit->GetAllyTeam()->GetFactoryData().get();
}

CFactoryManager::~CFactoryManager()
{
	for (IUnitTask* task : updateTasks) {
		task->ClearRelease();
	}
}

void CFactoryManager::ReadConfig()
{
	const Json::Value& root = circuit->GetSetupManager()->GetConfig();
	const std::string& cfgName = circuit->GetSetupManager()->GetConfigName();

	airpadDef = circuit->GetCircuitDef(root["economy"].get("airpad", "").asCString());
	if (airpadDef == nullptr) {
		airpadDef = circuit->GetEconomyManager()->GetDefaultDef();
	}

	/*
	 * Roles, attributes and retreat
	 */
	std::map<CCircuitDef::RoleT, std::set<CCircuitDef::Id>> roleDefs;
	CCircuitDef::RoleName& roleNames = CCircuitDef::GetRoleNames();
	CCircuitDef::AttrName& attrNames = CCircuitDef::GetAttrNames();
	CCircuitDef::FireName& fireNames = CCircuitDef::GetFireNames();
	// Commanders' target_dist_mod (quota.target_dist_mod.comm); a commander's own behaviour entry overrides it
	const Json::Value& commDistMod = root["quota"]["target_dist_mod"]["comm"];
	if (!commDistMod.isNull()) {
		const float mod = std::max(commDistMod.asFloat(), 0.01f);
		for (CCircuitDef& cdef : circuit->GetCircuitDefs()) {
			if (cdef.IsRoleComm()) {
				cdef.SetTargetDistMod(mod);
			}
		}
	}

	// raid_thr_mod (CCircuitDef::GetRaidThrMod): a number in 0.1..4, clamped; false (logged) if it isn't a number
	auto readRaidMod = [&](const Json::Value& value, const std::string& what, float& outMod) {
		if (!value.isNumeric()) {
			circuit->LOG("CONFIG %s: %s must be a number %g..%g, ignored", cfgName.c_str(), what.c_str(),
					CCircuitDef::MIN_RAID_THR_MOD, CCircuitDef::MAX_RAID_THR_MOD);
			return false;
		}
		const float mod = value.asFloat();
		outMod = utils::clamp(mod, CCircuitDef::MIN_RAID_THR_MOD, CCircuitDef::MAX_RAID_THR_MOD);
		if (outMod != mod) {
			circuit->LOG("CONFIG %s: %s %g is out of range %g..%g, using %g", cfgName.c_str(), what.c_str(), mod,
					CCircuitDef::MIN_RAID_THR_MOD, CCircuitDef::MAX_RAID_THR_MOD, outMod);
		}
		return true;
	};
	// quota.raid_thr_role: raid_thr_mod by main role, for units listed below without one of their own
	std::map<CCircuitDef::RoleT, float> raidRoleMods;
	const Json::Value& raidRoles = root["quota"]["raid_thr_role"];
	if (raidRoles.isObject()) {
		for (const std::string& roleName : raidRoles.getMemberNames()) {
			auto it = roleNames.find(roleName);
			if (it == roleNames.end()) {
				circuit->LOG("CONFIG %s: quota.raid_thr_role has unknown role '%s'", cfgName.c_str(), roleName.c_str());
				continue;
			}
			float mod;
			if (readRaidMod(raidRoles[roleName], "quota.raid_thr_role." + roleName, mod)) {
				raidRoleMods[it->second.type] = mod;
			}
		}
	} else if (!raidRoles.isNull()) {
		circuit->LOG("CONFIG %s: quota.raid_thr_role must be an object of role: multiplier, ignored", cfgName.c_str());
	}

	const Json::Value& behaviours = root["behaviour"];
	for (const std::string& defName : behaviours.getMemberNames()) {
		CCircuitDef* cdef = circuit->GetCircuitDef(defName.c_str());
		if (cdef == nullptr) {
			circuit->LOG("CONFIG %s: has unknown UnitDef '%s'", cfgName.c_str(), defName.c_str());
			continue;
		}

		// aa_value (CCircuitDef::GetAAValue) first: an entry may hold only this, for a building with no role of its own
		const Json::Value& behaviour = behaviours[defName];
		cdef->SetAAValue(std::max(behaviour.get("aa_value", cdef->GetAAValue()).asFloat(), 0.f));

		// Read roles from config
		const Json::Value& role = behaviour["role"];
		if (role.empty()) {
			if (!behaviour.isMember("aa_value") || (behaviour.size() > 1)) {
				circuit->LOG("CONFIG %s: '%s' has no role", cfgName.c_str(), defName.c_str());
			}
			continue;
		}

		const std::string& mainName = role[0].asString();
		auto it = roleNames.find(mainName);
		if (it == roleNames.end()) {
			circuit->LOG("CONFIG %s: %s has unknown main role '%s'", cfgName.c_str(), defName.c_str(), mainName.c_str());
			continue;
		}
		const CCircuitDef::RoleT mainRole = it->second.type;
		cdef->SetMainRole(mainRole);
		cdef->AddRole(mainRole, circuit->GetBindedRole(mainRole));
		roleDefs[mainRole].insert(cdef->GetId());

		// Auto-assigned "air" enemy role is dropped for units listed in config:
		// only units whose config roles include "air" count as enemy air (so scouts
		// like planelightscout don't trigger AA). Auto "static"/"builder"/"comm" stay.
		cdef->DelEnemyRoles(CCircuitDef::RoleMask::AIR);
//		if (role.size() < 2) {
			cdef->AddEnemyRoles(it->second.mask);
//		} else {
			for (unsigned i = 1; i < role.size(); ++i) {
				const std::string& enemyName = role[i].asString();
				it = roleNames.find(enemyName);
				if (it == roleNames.end()) {
					circuit->LOG("CONFIG %s: %s has unknown enemy role '%s'", cfgName.c_str(), defName.c_str(), enemyName.c_str());
					continue;
				}
				cdef->AddEnemyRoles(it->second.mask);
//				cdef->AddRole(it->second.type, circuit->GetBindedRole(it->second.type));
			}
//		}

		// Read optional roles and attributes
		const Json::Value& attributes = behaviour["attribute"];
		for (const Json::Value& attr : attributes) {
			const std::string& attrName = attr.asString();
			it = roleNames.find(attrName);
			if (it == roleNames.end()) {
				auto it = attrNames.find(attrName);
				if (it == attrNames.end()) {
					circuit->LOG("CONFIG %s: %s has unknown attribute '%s'", cfgName.c_str(), defName.c_str(), attrName.c_str());
					continue;
				} else {
					cdef->AddAttribute(it->second);
				}
			} else {
				cdef->AddRole(it->second.type, circuit->GetBindedRole(it->second.type));
				roleDefs[it->second.type].insert(cdef->GetId());
			}
		}
		if (cdef->IsAttrNoDGun()) {
			cdef->RemDGun();
		}

		const Json::Value& fire = behaviour["fire_state"];
		if (!fire.isNull()) {
			const std::string& fireName = fire.asString();
			auto itf = fireNames.find(fireName);
			if (itf == fireNames.end()) {
				circuit->LOG("CONFIG %s: %s has unknown fire state '%s'", cfgName.c_str(), defName.c_str(), fireName.c_str());
			} else {
				cdef->SetFireState(itf->second);
			}
		}

		const Json::Value& reload = behaviour["reload"];
		if (!reload.isNull()) {
			cdef->SetReloadTime(reload.asFloat() * FRAMES_PER_SEC);
		}

		const Json::Value& limit = behaviour["limit"];
		if (!limit.isNull()) {
			cdef->SetMaxThisUnit(std::min(limit.asInt(), cdef->GetMaxThisUnit()));
		}

		const Json::Value& since = behaviour["since"];
		if (!since.isNull()) {
			// Divided by the allied team size: 1v1 as set, 4v4 a quarter of it
			const float allies = std::max(circuit->GetAllyTeam()->GetSize(), 1);
			cdef->SetSinceFrame(int(since.asFloat() / allies * FRAMES_PER_SEC));
		}

		cdef->SetRetreat(behaviour.get("retreat", cdef->GetRetreat()).asFloat());
		cdef->SetRetreatShield(behaviour.get("retreat_shield", cdef->GetRetreatShield()).asFloat());

		cdef->SetCaptureHide(behaviour.get("capture_hide", cdef->GetCaptureHide()).asFloat());
		cdef->SetSquadSize(std::clamp(behaviour.get("squad", 1).asInt(), 1, 10));

		// Per-unit "light_plant": {"danger", "reach"}: the attribute, with its own values (unset: the global block's)
		const Json::Value& lightPlant = behaviour["light_plant"];
		if (lightPlant.isObject()) {
			cdef->AddAttribute(CCircuitDef::AttrType::LIGHT_PLANT);
			cdef->SetLightPlant(lightPlant.get("danger", -1.f).asFloat(), lightPlant.get("reach", -1.f).asFloat());
			for (const std::string& key : lightPlant.getMemberNames()) {
				if ((key != "danger") && (key != "reach")) {
					circuit->LOG("CONFIG %s: %s light_plant has unknown key '%s'", cfgName.c_str(), defName.c_str(), key.c_str());
				}
			}
		}
		const Json::Value& artyFlee = behaviour["artillery_flee_margin"];
		if (!artyFlee.isNull()) {
			cdef->SetArtyFleeMargin(artyFlee.asFloat());
		}
		const Json::Value& ahFlee = behaviour["antiheavy_flee_margin"];
		if (!ahFlee.isNull()) {
			cdef->SetAhFleeMargin(ahFlee.asFloat());
		}
		const Json::Value& builderFlee = behaviour["builder_flee_margin"];
		if (!builderFlee.isNull()) {
			cdef->SetBuilderFleeMargin(builderFlee.asFloat());
		}
		cdef->SetAhMaxGroup(std::max(0, behaviour.get("antiheavy_max_group", cdef->GetAhMaxGroup()).asInt()));
		const Json::Value& scoot = behaviour["reload_scoot"];
		if (scoot.isBool()) {
			cdef->SetReloadScoot(scoot.asBool() ? 0.8f : 0.f);  // true: back once 80% reloaded
		} else if (scoot.isNumeric()) {
			cdef->SetReloadScoot(utils::clamp(scoot.asFloat(), 0.f, 1.f));
		}
		const Json::Value& scootMargin = behaviour["reload_scoot_margin"];
		if (!scootMargin.isNull()) {
			cdef->SetReloadScootMargin(std::max(0.f, scootMargin.asFloat()));  // < 0 would read as "never scoots"
		}

		const Json::Value& pwrMod = behaviour["pwr_mod"];
		if (!pwrMod.isNull()) {
			cdef->ModPower(pwrMod.asFloat());
		}
		const Json::Value& thrMod = behaviour["thr_mod"];
		if (!thrMod.isNull()) {
			cdef->ModThreat(thrMod.asFloat());
		}
		const Json::Value& fleeThrMod = behaviour["flee_thr_mod"];
		if (!fleeThrMod.isNull()) {
			if (!fleeThrMod.isNumeric() || (fleeThrMod.asFloat() < 0.f)) {
				circuit->LOG("CONFIG %s: %s flee_thr_mod must be a number >= 0, ignored", cfgName.c_str(), defName.c_str());
			} else if (cdef->GetThreat() <= 0.f) {
				circuit->LOG("CONFIG %s: %s has no threat (unarmed or thr_mod 0): flee_thr_mod ignored", cfgName.c_str(),
						defName.c_str());
			} else {
				cdef->SetFleeThrMod(fleeThrMod.asFloat());
			}
		}
		// Its own raid_thr_mod, else its main role's in quota.raid_thr_role, else 1. On top of thr_mod
		const Json::Value& raidMod = behaviour["raid_thr_mod"];
		float raidThrMod = 1.f;
		if (raidMod.isNull() || !readRaidMod(raidMod, defName + " raid_thr_mod", raidThrMod)) {
			auto itr = raidRoleMods.find(mainRole);
			raidThrMod = (itr != raidRoleMods.end()) ? itr->second : 1.f;
		}
		cdef->SetRaidThrMod(raidThrMod);

		const Json::Value& distMod = behaviour["target_dist_mod"];
		if (!distMod.isNull()) {
			cdef->SetTargetDistMod(std::max(distMod.asFloat(), 0.01f));
		}

		cdef->SetFormationRow(std::max(-1, behaviour.get("formation_row", -1).asInt()));

		// batch_curve: [[income, batch size], ...]; the factory queues that many in a row once it rolls this type
		std::vector<std::pair<float, float>> batchCurve;
		CMilitaryManager::ReadCurve(circuit, behaviour["batch_curve"], defName + " batch_curve", "income", batchCurve);
		if (!batchCurve.empty()) {
			batchCurves[cdef->GetId()] = batchCurve;
		}
		cdef->SetIgnore(behaviour.get("ignore", cdef->IsIgnore()).asBool());
	}

	/*
	 * Priority targeting, behaviour.json "target_tiers" (CPriorityArtyTask). Read after the loop above, because a tier
	 * matches other types' roles and attributes. Each tier: "unit" (names), "role" (enemy roles), "attribute" and/or
	 * "any": true; optional "los" (true: only in LOS, false: only out of it, absent: both) and "splash" (value is the
	 * cost of enemy buildings within splash of the aim point). An enemy type takes the first tier it matches
	 */
	for (const std::string& defName : behaviours.getMemberNames()) {
		CCircuitDef* cdef = circuit->GetCircuitDef(defName.c_str());
		const Json::Value& behaviour = behaviours[defName];
		if ((cdef == nullptr) || !behaviour.isObject()) {
			continue;  // an unknown name is logged above
		}
		const Json::Value& tiers = behaviour["target_tiers"];
		if (tiers.isNull()) {
			continue;
		}
		if (!tiers.isArray() || tiers.empty()) {
			circuit->LOG("CONFIG %s: %s target_tiers must be a list of tiers, ignored", cfgName.c_str(), defName.c_str());
			continue;
		}
		struct STierSel {
			std::unordered_set<CCircuitDef::Id> units;
			CCircuitDef::RoleM roles = 0;
			CCircuitDef::AttrM attrs = 0;
			bool isAny = false;
			int los = -1;  // -1: both, 0: only out of LOS, 1: only in LOS
		};
		std::vector<STierSel> sels;
		auto tp = std::make_shared<STargetPriority>();
		for (const Json::Value& tier : tiers) {
			if (!tier.isObject()) {
				circuit->LOG("CONFIG %s: %s target_tiers has a tier that isn't an object, ignored", cfgName.c_str(), defName.c_str());
				continue;
			}
			STierSel sel;
			for (const Json::Value& name : tier["unit"]) {
				CCircuitDef* edef = circuit->GetCircuitDef(name.asCString());
				if (edef == nullptr) {
					circuit->LOG("CONFIG %s: %s target_tiers has unknown UnitDef '%s'", cfgName.c_str(), defName.c_str(), name.asCString());
				} else {
					sel.units.insert(edef->GetId());
				}
			}
			for (const Json::Value& name : tier["role"]) {
				auto it = roleNames.find(name.asString());
				if (it == roleNames.end()) {
					circuit->LOG("CONFIG %s: %s target_tiers has unknown role '%s'", cfgName.c_str(), defName.c_str(), name.asCString());
				} else {
					sel.roles |= it->second.mask;
				}
			}
			for (const Json::Value& name : tier["attribute"]) {
				auto it = attrNames.find(name.asString());
				if (it == attrNames.end()) {
					circuit->LOG("CONFIG %s: %s target_tiers has unknown attribute '%s'", cfgName.c_str(), defName.c_str(), name.asCString());
				} else {
					sel.attrs |= CCircuitDef::GetMask(static_cast<CCircuitDef::AttrT>(it->second));
				}
			}
			sel.isAny = tier.get("any", false).asBool();
			const Json::Value& los = tier["los"];
			if (los.isBool()) {
				sel.los = los.asBool() ? 1 : 0;
			}
			sels.push_back(sel);
			tp->isSplash.push_back(tier.get("splash", false).asBool());
			tp->hasSplash |= tp->isSplash.back();
		}
		if (sels.empty()) {
			continue;
		}
		const int tierCount = static_cast<int>(sels.size());
		auto firstTier = [&](const CCircuitDef* edef, int los) {
			for (int i = 0; i < tierCount; ++i) {
				const STierSel& sel = sels[i];
				if ((sel.los >= 0) && (sel.los != los)) {
					continue;
				}
				if (sel.isAny || ((edef != nullptr) && ((sel.units.find(edef->GetId()) != sel.units.end())
					|| edef->IsEnemyRoleAny(sel.roles) || edef->IsAttrAny(sel.attrs))))
				{
					return i;
				}
			}
			return static_cast<int>(STargetPriority::NO_TIER);
		};
		CCircuitAI::CircuitDefs& defs = circuit->GetCircuitDefs();
		tp->tierOf.assign(defs.size() + 1, {STargetPriority::NO_TIER, STargetPriority::NO_TIER});
		for (const CCircuitDef& edef : defs) {
			tp->tierOf[edef.GetId()] = {firstTier(&edef, 0), firstTier(&edef, 1)};
		}
		tp->unknownTier = {firstTier(nullptr, 0), firstTier(nullptr, 1)};

		const Json::Value& guard = behaviour["target_guard"];  // {"side": <x distance>, "along": <elmos>}
		tp->guardSide = std::max(guard.get("side", tp->guardSide).asFloat(), 0.f);
		tp->guardAlong = std::max(guard.get("along", tp->guardAlong).asFloat(), 0.f);
		const Json::Value& turn = behaviour["turn_rate"];  // [<heading>, <pitch>] degrees a second; pitch 0: free
		if (turn.isArray() && (turn.size() == 2)) {
			tp->turnYaw = std::max(turn[0].asFloat(), 0.1f);
			tp->turnPitch = std::max(turn[1].asFloat(), 0.f);
		}
		tp->isTurnFlip = behaviour.get("turn_flip", tp->isTurnFlip).asBool();
		tp->turnHalfValue = std::max(behaviour.get("turn_half_value", tp->turnHalfValue).asFloat(), 0.f);
		tp->splashRadius = behaviour.get("splash_radius", tp->splashRadius).asFloat();
		tp->shotGrace = std::max(behaviour.get("shot_grace", tp->shotGrace).asFloat(), 1.f);
		tp->mobileMove = behaviour.get("mobile_move", tp->mobileMove).asFloat();
		tp->isHighArc = behaviour.get("high_arc", tp->isHighArc).asBool();
		const Json::Value& beam = behaviour["beam"];  // {"height": <elmos>, "range": <elmos>, "dps": <damage/s>}
		if (beam.isObject()) {
			tp->beamHeight = std::max(beam.get("height", 0.f).asFloat(), 0.f);
			tp->beamRange = std::max(beam.get("range", 0.f).asFloat(), 0.f);
			tp->beamDps = std::max(beam.get("dps", tp->beamDps).asFloat(), 1.f);
			if (tp->beamRange <= tp->beamHeight) {
				circuit->LOG("CONFIG %s: %s beam needs a range above its height, ignored", cfgName.c_str(), defName.c_str());
				tp->beamHeight = 0.f;
			}
		}
		cdef->SetTargetPriority(tp);
	}

	/*
	 * Factories
	 */
	// nano_guard: a nano on a frame of its factory guards the factory (GetGuardFactory). Missing = off
	isNanoGuard = root.get("nano_guard", false).asBool();
	const bool warnProb = root.get("warn_probability", true).asBool();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	// income_tier_density: [[map player density, mult], ...] scales every factory's income_tier thresholds (and
	// nothing else); missing = x1
	const float tierMult = CMilitaryManager::ReadDensityMult(circuit, root["income_tier_density"], "income_tier_density");
	const Json::Value& factories = root["factory"];
	for (const std::string& fac : factories.getMemberNames()) {
		CCircuitDef* cdef = circuit->GetCircuitDef(fac.c_str());
		if (cdef == nullptr) {
			circuit->LOG("CONFIG %s: has unknown UnitDef '%s'", cfgName.c_str(), fac.c_str());
			continue;
		}

		const Json::Value& factory = factories[fac];
		SFactoryDef facDef;

		// NOTE: used to create tasks on Event (like DefendTask), fix/improve
		const std::unordered_set<CCircuitDef::Id>& options = cdef->GetBuildOptions();
		const CCircuitDef::RoleT roleSize = roleNames.size();
		facDef.roleDefs.resize(roleSize, nullptr);
		for (CCircuitDef::RoleT type = 0; type < roleSize; ++type) {
			float minCost = std::numeric_limits<float>::max();
			CCircuitDef* rdef = nullptr;
			const std::set<CCircuitDef::Id>& defIds = roleDefs[type];
			for (const CCircuitDef::Id bid : defIds) {
				if (options.find(bid) == options.end()) {
					continue;
				}
				CCircuitDef* tdef = circuit->GetCircuitDef(bid);
				if (minCost > tdef->GetCostM()) {
					minCost = tdef->GetCostM();
					rdef = tdef;
				}
			}
			facDef.roleDefs[type] = rdef;
		}

		facDef.isRequireEnergy = factory.get("require_energy", false).asBool();

		const Json::Value& items = factory["unit"];
		const Json::Value& tiers = factory["income_tier"];
		facDef.buildDefs.reserve(items.size());
		const unsigned tierSize = tiers.size();
		facDef.incomes.reserve(tierSize + 1);

		CCircuitDef* landDef = nullptr;
		CCircuitDef* waterDef = nullptr;
		float landSize = std::numeric_limits<float>::max();
		float waterSize = std::numeric_limits<float>::max();

		for (unsigned i = 0; i < items.size(); ++i) {
			CCircuitDef* udef = circuit->GetCircuitDef(items[i].asCString());
			if (udef == nullptr) {
				circuit->LOG("CONFIG %s: has unknown UnitDef '%s'", cfgName.c_str(), items[i].asCString());
				continue;
			}
			facDef.buildDefs.push_back(udef);

			// identify surface representatives
			if (udef->GetMobileId() < 0) {
				if (landDef == nullptr) {
					landDef = udef;
				}
				if (waterDef == nullptr) {
					waterDef = udef;
				}
				continue;
			}
			STerrainMapArea* area = terrainMgr->GetMobileTypeById(udef->GetMobileId())->areaLargest;
			if (area == nullptr) {
				continue;
			}
			if ((area->mobileType->maxElevation > 0.f) && (landSize > area->percentOfMap)) {
				landSize = area->percentOfMap;
				landDef = udef;
			}
			if (((area->mobileType->minElevation < 0.f) || udef->IsFloater()) && (waterSize > area->percentOfMap)) {
				waterSize = area->percentOfMap;
				waterDef = udef;
			}
		}
		if (facDef.buildDefs.empty()) {
			continue;  // ignore empty factory
		}
		facDef.landDef = landDef;
		facDef.waterDef = waterDef;

		auto fillProbs = [this, &cfgName, &facDef, &fac, &factory, warnProb](unsigned i, const char* type, SFactoryDef::Tiers& tiers) {
			const Json::Value& tierType = factory[type];
			if (tierType.isNull()) {
				return false;
			}
			const Json::Value& tier = tierType[utils::int_to_string(i, "tier%i")];
			if (tier.isNull()) {
				return false;
			}
			std::vector<float>& probs = tiers[i];
			probs.reserve(facDef.buildDefs.size());
			float sum = .0f;
			for (unsigned j = 0; j < facDef.buildDefs.size(); ++j) {
				const float p = tier[j].asFloat();
				sum += p;
				probs.push_back(p);
			}
			if (warnProb && (fabs(sum - 1.0f) > 0.0001f)) {
				circuit->LOG("CONFIG %s: %s's %s_tier%i total probability = %f", cfgName.c_str(), fac.c_str(), type, i, sum);
			}
			return true;
		};
		unsigned i = 0;
		for (; i < tierSize; ++i) {
			facDef.incomes.push_back(tiers[i].asFloat() * tierMult);
			fillProbs(i, "air", facDef.airTiers);
			fillProbs(i, "land", facDef.landTiers);
			fillProbs(i, "water", facDef.waterTiers);
		}
		fillProbs(i, "air", facDef.airTiers);
		fillProbs(i, "land", facDef.landTiers);
		fillProbs(i, "water", facDef.waterTiers);

//		if (facDef.incomes.empty()) {
			facDef.incomes.push_back(std::numeric_limits<float>::max());
//		}
		if (facDef.landTiers.empty()) {
			if (!facDef.airTiers.empty()) {
				facDef.landTiers = facDef.airTiers;
			} else if (!facDef.waterTiers.empty()) {
				facDef.landTiers = facDef.waterTiers;
			} else {
				facDef.landTiers[0];  // create empty tier
			}
		}
		if (facDef.waterTiers.empty()) {
			facDef.waterTiers = facDef.landTiers;
		}
		if (facDef.airTiers.empty()) {
			facDef.airTiers = terrainMgr->IsWaterMap() ? facDef.waterTiers : facDef.landTiers;
		}

		facDef.nanoCount = factory.get("caretaker", 1).asUInt();

		factoryDefs[cdef->GetId()] = facDef;
	}

	bpRatio = CMilitaryManager::ReadDensityNum(circuit, root["economy"]["buildpower"], "economy.buildpower", 1.f);
	auto readBuilderRatio = [&root](const char* name) {
		const Json::Value& cfg = root["economy"][name];
		SBuilderRatio br;
		br.ratio = cfg.get("ratio", 0.f).asFloat();
		br.frame = cfg.get("since", 0.f).asFloat() * FRAMES_PER_SEC;
		return br;
	};
	bpArmy = readBuilderRatio("buildpower_army");
	bpReclaim = readBuilderRatio("buildpower_reclaim");
	const Json::Value& spotsCfg = root["economy"]["buildpower_spots"];
	bpSpotsPer = std::max(CMilitaryManager::ReadDensityNum(circuit, spotsCfg["per_builder"],
			"economy.buildpower_spots.per_builder", 4.f), 0.f);
	bpSpotsMax = std::max(spotsCfg.get("max", 4).asInt(), 0);
	reWeight = root["response"].get("_weight_", .5f).asFloat();
}

void CFactoryManager::Init()
{
	CSetupManager::StartFunc subinit = [this](const AIFloat3& pos) {
		CScheduler* scheduler = circuit->GetScheduler().get();
		const int interval = 4;
		const int offset = circuit->GetSkirmishAIId() % interval;
		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CFactoryManager::UpdateIdle, this), interval, offset + 0);
		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CFactoryManager::UpdateFactory, this), interval, offset + 2);
		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CFactoryManager::UpdateRebuild, this),
								FRAMES_PER_SEC, offset + 3);

		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CFactoryManager::Watchdog, this),
								FRAMES_PER_SEC * 60,
								circuit->GetSkirmishAIId() * WATCHDOG_COUNT + 11);
	};

	circuit->GetSetupManager()->ExecOnFindStart(subinit);
}

void CFactoryManager::Release()
{
	// NOTE: Release expected to be called on CCircuit::Release.
	//       It doesn't stop scheduled GameTasks for that reason.
	for (IUnitTask* task : updateTasks) {
		// Not a task already stopped: it waits here for the update pass to delete it, and stopping it again reads what it
		// pointed to, which can be gone by now (a repair job's target unit, deleted once it died)
		if (!task->IsDead()) {
			AbortTask(task);
		}
		// NOTE: Do not delete task as other AbortTask may ask for it
	}
	for (IUnitTask* task : updateTasks) {
		// Every task is stopped by now. A unit can still point at one that was already stopped above (it joined after the
		// stop); it is moved to the idle task before the delete, so a later manager's Release that reads its task (a
		// repair job's Cancel reads its target's) finds a live one
		ReleaseDeadTask(task);
	}
	updateTasks.clear();
}

int CFactoryManager::UnitCreated(CCircuitUnit* unit, CCircuitUnit* builder)
{
	CCircuitDef* cdef = unit->GetCircuitDef();
	TRY_UNIT(circuit, unit,
		unit->GetUnit()->SetFireState(cdef->GetFireState());
	)

	auto search = createdHandler.find(cdef->GetId());
	if (search != createdHandler.end()) {
		search->second(unit, builder);
	}

	if ((builder == nullptr) || !unit->GetUnit()->IsBeingBuilt()) {
		return 0; //signaling: OK
	}

	IUnitTask* task = builder->GetTask();
	if ((task != nullptr) && (task->GetType() == IUnitTask::Type::FACTORY)) {
		CRecruitTask* taskR = static_cast<CRecruitTask*>(task);
		if (taskR->GetTarget() == nullptr) {
			taskR->SetTarget(unit);
			unfinishedUnits[unit] = taskR;
		}
	}
	AssistNear(unit);  // after SetTarget: IsHighPriority reads unfinishedUnits

	return 0; //signaling: OK
}

// The same look as ever (CreateAssistTask). On a hit, a waiting nano that looked in the last ASSIST_RELOOK frames is
// skipped: hits come many a frame in a fight, and one that found nothing would scan again for each. Never on a new
// frame: the idle pass gives a factory's nanos their 3 s wait while its last unit leaves the pad, often a few frames
// before the next one appears, and a skip there kept them off it for the whole wait
static constexpr int ASSIST_RELOOK = FRAMES_PER_SEC / 4;
void CFactoryManager::AssistNear(CCircuitUnit* unit, bool isHit)
{
	if (assists.empty()) {
		return;
	}
	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = unit->GetPos(frame);
	const float radius = unit->GetCircuitDef()->GetRadius();
	for (auto& kv : assists) {
		CCircuitUnit* nano = kv.first;
		const IUnitTask::Type type = nano->GetTask()->GetType();
		const bool isFree = (type == IUnitTask::Type::IDLE)
				|| ((type == IUnitTask::Type::WAIT) && (!isHit || (frame >= nano->GetTaskFrame() + ASSIST_RELOOK)));
		const float reach = nano->GetCircuitDef()->GetBuildDistance() + radius;
		if (isFree && (nano->GetPos(frame).SqDistance2D(pos) <= SQUARE(reach))) {
			AssignTask(nano, CreateAssistTask(nano));
		}
	}
}

int CFactoryManager::UnitFinished(CCircuitUnit* unit)
{
	auto iter = unfinishedUnits.find(unit);
	if (iter != unfinishedUnits.end()) {
		const std::set<CCircuitUnit*> facs = iter->second->GetAssignees();  // copy: the task is gone after DoneTask
		DoneTask(iter->second);
		// factory.restart: the factory's next order now, not from the idle pass (a build_delay wait stays)
		for (CCircuitUnit* fac : facs) {
			if (fac->GetTask() == idleTask) {  // as the idle pass does: MakeTask may give nothing
				AssignTask(fac);
				fac->GetTask()->Start(fac);
			}
		}
	}
	auto itre = repairedUnits.find(unit->GetId());
	if (itre != repairedUnits.end()) {
		DoneTask(itre->second);
	}

	auto search = finishedHandler.find(unit->GetCircuitDef()->GetId());
	if (search != finishedHandler.end()) {
		search->second(unit);
	}

	return 0; //signaling: OK
}

int CFactoryManager::UnitIdle(CCircuitUnit* unit)
{
	auto search = idleHandler.find(unit->GetCircuitDef()->GetId());
	if (search != idleHandler.end()) {
		search->second(unit);
	}

	return 0; //signaling: OK
}

int CFactoryManager::UnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker)
{
	// A repair job for the nanos in reach. Not for a hit that left full health (EMP, slow, capture): nothing to repair
	if (unit->GetUnit()->GetHealth() < unit->GetUnit()->GetMaxHealth()) {
		AssistNear(unit, true);
	}
	return 0; //signaling: OK
}

int CFactoryManager::UnitDestroyed(CCircuitUnit* unit, CEnemyInfo* attacker)
{
	auto iter = unfinishedUnits.find(unit);
	if (iter != unfinishedUnits.end()) {
		AbortTask(iter->second);
	}
	auto itre = repairedUnits.find(unit->GetId());
	if (itre != repairedUnits.end()) {
		AbortTask(itre->second);
	}

	auto search = destroyedHandler.find(unit->GetCircuitDef()->GetId());
	if (search != destroyedHandler.end()) {
		search->second(unit, attacker);
	}

	return 0; //signaling: OK
}

CRecruitTask* CFactoryManager::EnqueueTask(CRecruitTask::Priority priority,
										   CCircuitDef* buildDef,
										   const AIFloat3& position,
										   CRecruitTask::RecruitType type,
										   float radius)
{
	CRecruitTask* task = new CRecruitTask(this, priority, buildDef, position, type, radius);
	factoryTasks.push_back(task);
	updateTasks.push_back(task);
	return task;
}

IUnitTask* CFactoryManager::EnqueueWait(bool stop, int timeout)
{
	CSWaitTask* task = new CSWaitTask(this, stop, timeout);
	updateTasks.push_back(task);
	return task;
}

IBuilderTask* CFactoryManager::EnqueueReclaim(IBuilderTask::Priority priority,
											  const springai::AIFloat3& position,
											  float radius,
											  int timeout)
{
	IBuilderTask* task = new CSReclaimTask(this, priority, position, .0f, timeout, radius);
	updateTasks.push_back(task);
	return task;
}

IBuilderTask* CFactoryManager::EnqueueRepair(IBuilderTask::Priority priority,
											 CAllyUnit* target)
{
	auto it = repairedUnits.find(target->GetId());
	if (it != repairedUnits.end()) {
		return it->second;
	}
	IBuilderTask* task = new CSRepairTask(this, priority, target);
	updateTasks.push_back(task);
	repairedUnits[target->GetId()] = task;
	return task;
}

void CFactoryManager::DequeueTask(IUnitTask* task, bool done)
{
	switch (task->GetType()) {
		case IUnitTask::Type::FACTORY:{
			switch (static_cast<IBuilderTask*>(task)->GetBuildType()) {
				case IBuilderTask::BuildType::RECRUIT: {
					auto it = std::find(factoryTasks.begin(), factoryTasks.end(), task);
					if (it != factoryTasks.end()) {
						factoryTasks.erase(it);
					}
					unfinishedUnits.erase(static_cast<CRecruitTask*>(task)->GetTarget());
				} break;
				case IBuilderTask::BuildType::REPAIR: {
					repairedUnits.erase(static_cast<CSRepairTask*>(task)->GetTargetId());
				} break;
				default: break;  // RECLAIM
			}
		} break;
		default: break;
	}  // WAIT
	task->Dead();
	task->Stop(done);
}

IUnitTask* CFactoryManager::MakeTask(CCircuitUnit* unit)
{
	return DefaultMakeTask(unit);
}

void CFactoryManager::AbortTask(IUnitTask* task)
{
	DequeueTask(task, false);
}

void CFactoryManager::DoneTask(IUnitTask* task)
{
	DequeueTask(task, true);
}

void CFactoryManager::FallbackTask(CCircuitUnit* unit)
{
}

CCircuitUnit* CFactoryManager::NeedUpgrade()
{
	const int frame = circuit->GetLastFrame();
	unsigned facSize = factories.size();
	for (auto itF = factories.rbegin(); itF != factories.rend(); ++itF) {
		SFactory& fac = *itF;

		auto itD = factoryDefs.find(fac.unit->GetCircuitDef()->GetId());
		if (itD != factoryDefs.end()) {
			const SFactoryDef& facDef = itD->second;

			for (CCircuitDef* cdef : facDef.buildDefs) {
				if (cdef->IsAvailable(frame)) {
					if (fac.nanos.size() < facSize * fac.weight) {
						return fac.unit;
					} else {
						break;
					}
				}
			}
		}
	}
	return nullptr;
}

std::vector<CCircuitUnit*> CFactoryManager::GetFactoryUnits() const
{
	std::vector<CCircuitUnit*> units;
	for (const SFactory& fac : factories) {
		units.push_back(fac.unit);
	}
	return units;
}

CCircuitUnit* CFactoryManager::GetClosestFactory(AIFloat3 position)
{
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
//	CTerrainManager::CorrectPosition(position);
	const int iS = terrainMgr->GetSectorIndex(position);
	CCircuitUnit* factory = nullptr;
	float minSqDist = std::numeric_limits<float>::max();
	const int frame = circuit->GetLastFrame();
	for (SFactory& fac : factories) {
		STerrainMapArea* area = fac.unit->GetArea();
		if ((area != nullptr) && (area->sector.find(iS) == area->sector.end())) {
			continue;
		}
		const AIFloat3& facPos = fac.unit->GetPos(frame);
		float sqDist = position.SqDistance2D(facPos);
		if (minSqDist > sqDist) {
			minSqDist = sqDist;
			factory = fac.unit;
		}
	}
	return factory;
}

//CCircuitDef* CFactoryManager::GetClosestDef(AIFloat3& position, CCircuitDef::RoleT role)
//{
//	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
//	CTerrainManager::CorrectPosition(position);
//	int iS = terrainMgr->GetSectorIndex(position);
//	CCircuitDef* roleDef = nullptr;
//	float minSqDist = std::numeric_limits<float>::max();
//	const int frame = circuit->GetLastFrame();
//	for (SFactory& fac : factories) {
//		STerrainMapArea* area = fac.unit->GetArea();
//		if ((area != nullptr) && (area->sector.find(iS) == area->sector.end())) {
//			continue;
//		}
//		const AIFloat3& facPos = fac.unit->GetPos(frame);
//		float sqDist = position.SqDistance2D(facPos);
//		if (minSqDist < sqDist) {
//			continue;
//		}
//		const SFactoryDef& facDef = factoryDefs.find(fac.unit->GetCircuitDef()->GetId())->second;
//		CCircuitDef* cdef = facDef.GetRoleDef(role);
//		if (cdef != nullptr) {
//			roleDef = cdef;
//			minSqDist = sqDist;
//			position = facPos;
//		}
//	}
//	return roleDef;
//}

AIFloat3 CFactoryManager::GetClosestHaven(CCircuitUnit* unit) const
{
	if (havens.empty()) {
		return -RgtVector;
	}
	float metric = std::numeric_limits<float>::max();
	const AIFloat3& position = unit->GetPos(circuit->GetLastFrame());
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	auto it = havens.begin(), havIt = havens.end();
	for (; it != havens.end(); ++it) {
		if (!terrainMgr->CanMoveToPos(unit->GetArea(), *it)) {
			continue;
		}
		float qdist = it->SqDistance2D(position);
		if (qdist < metric) {
			havIt = it;
			metric = qdist;
		}
	}
	return (havIt != havens.end()) ? *havIt : AIFloat3(-RgtVector);
}

AIFloat3 CFactoryManager::GetClosestHaven(const AIFloat3& position) const
{
	if (havens.empty()) {
		return -RgtVector;
	}
	float metric = std::numeric_limits<float>::max();
	auto it = havens.begin(), havIt = havens.end();
	for (; it != havens.end(); ++it) {
		float qdist = it->SqDistance2D(position);
		if (qdist < metric) {
			havIt = it;
			metric = qdist;
		}
	}
	return (havIt != havens.end()) ? *havIt : AIFloat3(-RgtVector);
}

CRecruitTask* CFactoryManager::UpdateBuildPower(CCircuitUnit* unit)
{
	LogBuilders();
	// Coin flip first: every other factory job is left to UpdateFirePower whatever the rules say
	if (!CanEnqueueTask() || (rand() >= RAND_MAX / 2)) {
		return nullptr;
	}

	auto it = factoryDefs.find(unit->GetCircuitDef()->GetId());
	if (it == factoryDefs.end()) {
		return nullptr;
	}
	CCircuitDef* buildDef = it->second.GetRoleDef(ROLE_TYPE(BUILDER));
	const int frame = circuit->GetLastFrame();
	if ((buildDef == nullptr) || !buildDef->IsAvailable(frame)) {
		return nullptr;
	}

	const AIFloat3& pos = unit->GetPos(frame);
	BuilderWhy why = BuilderWhy::INCOME;
	if (!IsBuilderNeeded(buildDef, pos, &why)
		|| !circuit->GetTerrainManager()->CanBeBuiltAt(buildDef, pos, unit->GetCircuitDef()->GetBuildDistance()))
	{
		return nullptr;
	}
	CRecruitTask* task = EnqueueTask(CRecruitTask::Priority::NORMAL, buildDef, pos, CRecruitTask::RecruitType::BUILDPOWER, 64.f);
	if (task != nullptr) {
		CountBuilder(why);
	}
	return task;
}

CRecruitTask* CFactoryManager::UpdateSpotsBuilder(CCircuitUnit* unit)
{
	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	auto it = factoryDefs.find(unit->GetCircuitDef()->GetId());
	if ((bpSpotsPer <= 0.f) || !economyMgr->IsOpening() || (it == factoryDefs.end())) {
		return nullptr;
	}
	CCircuitDef* buildDef = it->second.GetRoleDef(ROLE_TYPE(BUILDER));
	const int frame = circuit->GetLastFrame();
	if ((buildDef == nullptr) || !buildDef->IsAvailable(frame)) {
		return nullptr;
	}
	unsigned int builders = circuit->GetBuilderManager()->GetWorkerCount();
	for (const CRecruitTask* t : factoryTasks) {
		builders += (t->GetBuildDef()->IsRoleBuilder() && !t->GetAssignees().empty()) ? 1 : 0;  // in a factory now
	}
	// Not before our first combat unit is finished: the opener's raider comes first, and is the escort to summon
	if ((builders >= bpSpotsMax) || (economyMgr->GetSafeSpotCount() <= bpSpotsPer * builders)
		|| (circuit->GetMilitaryManager()->GetArmyCost() <= 0.f) || IsArmyBehind())
	{
		return nullptr;
	}
	for (CRecruitTask* t : factoryTasks) {
		if ((t->GetRecruitType() == CRecruitTask::RecruitType::BUILDPOWER) && t->GetBuildDef()->IsRoleBuilder()
			&& t->GetAssignees().empty() && t->CanAssignTo(unit))
		{
			return t;
		}
	}
	const AIFloat3& pos = unit->GetPos(frame);
	if (!circuit->GetTerrainManager()->CanBeBuiltAt(buildDef, pos, unit->GetCircuitDef()->GetBuildDistance())) {
		return nullptr;
	}
	CRecruitTask* task = EnqueueTask(CRecruitTask::Priority::NORMAL, buildDef, pos, CRecruitTask::RecruitType::BUILDPOWER, 64.f);
	CountBuilder(BuilderWhy::SPOTS);
	return task;
}

bool CFactoryManager::IsArmyBehind() const
{
	float enemyPerTeam, ours;
	return (circuit->GetBuilderManager()->GetBuilderLosses(FRAMES_PER_SEC * 60) >= 2)
		|| (circuit->GetMilitaryManager()->GetEnemyArmyRatio(enemyPerTeam, ours) > 1.5f);
}

bool CFactoryManager::IsBuilderNeeded(CCircuitDef* buildDef, const AIFloat3& pos, BuilderWhy* outWhy) const
{
	// Cheapest rule first; the reclaim rule's feature scan (cached) runs only when the others are met
	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	const float metalIncome = std::min(economyMgr->GetAvgMetalIncome(), economyMgr->GetAvgEnergyIncome());
	auto ask = [outWhy](BuilderWhy why) {
		if (outWhy != nullptr) {
			*outWhy = why;
		}
		return true;
	};
	if (builderMgr->GetBuildPower() < metalIncome * bpRatio) {
		return ask(BuilderWhy::INCOME);
	}

	// A ratio of 0 never asks: workerCost >= 0
	const int frame = circuit->GetLastFrame();
	const float workerCost = builderMgr->GetWorkerCost();
	if ((frame >= bpArmy.frame) && (workerCost < circuit->GetMilitaryManager()->GetArmyCost() * bpArmy.ratio)) {
		return ask(BuilderWhy::ARMY);
	}
	if ((bpReclaim.ratio <= 0.f) || (frame < bpReclaim.frame)) {
		return false;
	}
	lastReclaim = economyMgr->GetReclaimMetal(buildDef, pos);
	return (workerCost < lastReclaim * bpReclaim.ratio) && ask(BuilderWhy::RECLAIM);
}

void CFactoryManager::LogBuilders()
{
	// Once a minute: the constructors queued since the last line, by the rule that asked (ROLL: picked by a factory's
	// tier weights in UpdateFirePower, outside every rule), and where each rule stands now
	const int frame = circuit->GetLastFrame();
	if (builderLogFrame < 0) {
		builderLogFrame = frame + FRAMES_PER_SEC * 60;
		return;
	}
	if (frame < builderLogFrame) {
		return;
	}
	builderLogFrame = frame + FRAMES_PER_SEC * 60;
	CEconomyManager* em = circuit->GetEconomyManager();
	CBuilderManager* bm = circuit->GetBuilderManager();
	const float income = std::min(em->GetAvgMetalIncome(), em->GetAvgEnergyIncome());
	const float armyCost = circuit->GetMilitaryManager()->GetArmyCost();
	const int* c = builderCounts;
	circuit->DLOG("BUILDERS last minute queued: income %i, army %i, reclaim %i, roll %i, opener %i, spots %i | now %u workers"
			" (%.0f m, commanders not counted), build power %.0f vs income %.1f x %.2f = %.0f, army %.0f m x %.2f = %.0f%s,"
			" reclaim %.0f m x %.2f = %.0f%s",
			c[0], c[1], c[2], c[3], c[4], c[5], bm->GetWorkerCount(), bm->GetWorkerCost(), bm->GetBuildPower(),
			income, bpRatio, income * bpRatio, armyCost, bpArmy.ratio, armyCost * bpArmy.ratio,
			(frame < bpArmy.frame) ? " (not yet)" : "", lastReclaim, bpReclaim.ratio, lastReclaim * bpReclaim.ratio,
			(frame < bpReclaim.frame) ? " (not yet)" : "");
	std::fill(std::begin(builderCounts), std::end(builderCounts), 0);
}

// Weighted random pick (weights >= 0; all 0 = an even pick). nullptr if there are no candidates, or (rarely)
// when rounding leaves the dice unspent
static CCircuitDef* RollCandidate(const std::vector<std::pair<CCircuitDef*, float>>& candidates, float magnitude)
{
	if (candidates.empty()) {
		return nullptr;
	}
	if (magnitude <= 0.f) {  // workaround for disabled units
		return candidates[rand() % candidates.size()].first;
	}
	float dice = (float)rand() / RAND_MAX * magnitude;
	for (const auto& pair : candidates) {
		dice -= pair.second;
		if (dice < 0.f) {
			return pair.first;
		}
	}
	return nullptr;
}

CRecruitTask* CFactoryManager::UpdateFirePower(CCircuitUnit* unit)
{
	if (!CanEnqueueTask()) {
		return nullptr;
	}

	auto it = factoryDefs.find(unit->GetCircuitDef()->GetId());
	if (it == factoryDefs.end()) {
		return nullptr;
	}
	const SFactoryDef& facDef = it->second;

	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	const float rawIncome = std::min(economyMgr->GetAvgMetalIncome(), economyMgr->GetAvgEnergyIncome());
	const float metalIncome = rawIncome * economyMgr->GetEcoFactor();
	const bool isWaterMap = circuit->GetTerrainManager()->IsWaterMap();
	const bool isAir = circuit->GetEnemyManager()->GetEnemyCost(ROLE_TYPE(AIR)) > 1.f;
	const SFactoryDef::Tiers& tiers = isAir ? facDef.airTiers : isWaterMap ? facDef.waterTiers : facDef.landTiers;
	// The first tier whose income_tier is above the income, else the last; the first while short of energy
	const bool isEnergyEmpty = facDef.isRequireEnergy && economyMgr->IsEnergyEmpty();
	auto tierAt = [&](float income) {
		auto it = isEnergyEmpty ? tiers.begin() : std::find_if(tiers.begin(), tiers.end(),
				[&](const SFactoryDef::Tiers::value_type& t) { return income < facDef.incomes[t.first]; });
		return (it == tiers.end()) ? std::prev(it) : it;
	};
	// Tier weights by perceived income (x ecoFactor), but constructors keep their share of the tier raw income reaches
	// (their raw weight x the rest's perceived / raw weight): eps_step must not change how many constructors are built
	const std::vector<float>& tierProbs = tierAt(metalIncome)->second;
	const std::vector<float>& rawProbs = tierAt(rawIncome)->second;
	auto isBuilder = [&](unsigned i) { return facDef.buildDefs[i]->GetMainRole() == ROLE_TYPE(BUILDER); };
	float tierRest = 0.f, rawRest = 0.f;
	for (unsigned i = 0; i < facDef.buildDefs.size(); ++i) {
		if (!isBuilder(i)) {
			tierRest += tierProbs[i];
			rawRest += rawProbs[i];
		}
	}
	const float builderMult = (rawRest > 0.f) ? tierRest / rawRest : 1.f;
	auto weight = [&](unsigned i) { return isBuilder(i) ? rawProbs[i] * builderMult : tierProbs[i]; };

	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	static std::vector<std::pair<CCircuitDef*, float>> candidates;  // NOTE: micro-opt
//	candidates.reserve(facDef.buildDefs.size());
	const int frame = circuit->GetLastFrame();
	const float energyNet = economyMgr->GetAvgEnergyIncome() - economyMgr->GetEnergyUse();
	const float maxCost = militaryMgr->GetArmyCost();
	const float range = unit->GetCircuitDef()->GetBuildDistance();
	const AIFloat3& pos = unit->GetPos(frame);

//	const int iS = terrainMgr->GetSectorIndex(pos);
//	auto isEnemyInArea = [iS, terrainMgr](int frame, CCircuitDef* bd) {
//		if (frame < FRAMES_PER_SEC * 60 * 10) {
//			return true;
//		}
//		STerrainMapArea* area;
//		bool isValid;
//		std::tie(area, isValid) = terrainMgr->GetCurrentMapArea(bd, iS);
//		return isValid && ((area == nullptr) || terrainMgr->IsEnemyInArea(area));
//	};

	// The factory can start it now: cloak upkeep we can pay, unlocked, room to build it
	auto isBuildable = [&](CCircuitDef* bd) {
		return !((bd->GetCloakCost() > .1f) && (energyNet < bd->GetCloakCost()))
			&& bd->IsAvailable(frame)
			&& terrainMgr->CanBeBuiltAt(bd, pos, range)
			/*&& isEnemyInArea(frame, bd)*/;
	};
	auto enqueue = [&](CCircuitDef* bd, CRecruitTask::Priority priority) {
		UnitDef* def = unit->GetCircuitDef()->GetDef();
		float radius = std::max(def->GetXSize(), def->GetZSize()) * SQUARE_SIZE / 2;
		// FIXME CCircuitDef::RoleType <-> CRecruitTask::RecruitType relations
		return EnqueueTask(priority, bd, pos, CRecruitTask::RecruitType::FIREPOWER, radius);
	};

	// batch_curve: a rolled type with a curve is ordered batch-size times in a row. The size is read from the income
	// once, at the roll, and the rest of the batch keeps it (no flip-flop as income moves around a curve point). The
	// rest skips the rolls below, one order each time this factory is free; it ends early if the type can't be built
	auto itF = std::find_if(factories.begin(), factories.end(), [unit](const SFactory& f) { return f.unit == unit; });
	SFactory* fac = (itF != factories.end()) ? &*itF : nullptr;
	if ((fac != nullptr) && (fac->batchLeft > 0)) {
		--fac->batchLeft;
		if (isBuildable(fac->batchDef)) {
			return enqueue(fac->batchDef, fac->batchPriority);
		}
		fac->batchLeft = 0;
	}
	auto recruit = [&](CCircuitDef* bd, CRecruitTask::Priority priority) {
		auto itB = batchCurves.find(bd->GetId());
		if ((fac != nullptr) && (itB != batchCurves.end())) {
			const int size = std::max(1, (int)std::round(utils::eval_curve(itB->second, metalIncome)));
			fac->batchDef = bd;
			fac->batchLeft = size - 1;
			fac->batchPriority = priority;
			if (size > 1) {
				circuit->DLOG("FACTORY: batch of %i %s at income %.1f", size, bd->GetDef()->GetName(), metalIncome);
			}
		}
		return enqueue(bd, priority);
	};

	// quota.raider floor first: while we have fewer raider units (army plus queued) than the quota, build one of
	// this factory's raiders, picked by its tier weights
	if (militaryMgr->IsRaiderQuotaOn()) {
		unsigned int raiders = militaryMgr->GetRaiderCount();
		for (const CRecruitTask* t : factoryTasks) {
			if ((t->GetBuildDef() != nullptr) && militaryMgr->IsRaider(t->GetBuildDef())) {
				++raiders;
			}
		}
		float magnitude = 0.f;
		for (unsigned i = 0; i < facDef.buildDefs.size(); ++i) {
			CCircuitDef* bd = facDef.buildDefs[i];
			if (militaryMgr->IsRaider(bd) && (raiders < militaryMgr->GetMinRaiders(bd)) && isBuildable(bd)) {
				candidates.push_back(std::make_pair(bd, weight(i)));
				magnitude += weight(i);
			}
		}
		if (!candidates.empty()) {
			CCircuitDef* raidDef = RollCandidate(candidates, magnitude);
			if (raidDef == nullptr) {
				raidDef = candidates.back().first;
			}
			candidates.clear();
			return recruit(raidDef, CRecruitTask::Priority::NORMAL);
		}
	}

	// Response: units the enemy's army calls for (response.json), hinted by the tier weights within a role
	float magnitude = 0.f;
	for (unsigned i = 0; i < facDef.buildDefs.size(); ++i) {
		CCircuitDef* bd = facDef.buildDefs[i];
		if ((bd->GetCostM() > maxCost) || !isBuildable(bd)) {
			continue;
		}
		// (tier weight + response_weight) hints preferable buildDef within same role
		float prob = militaryMgr->RoleProbability(bd) * (weight(i) + reWeight);
		if (prob > 0.f) {
			candidates.push_back(std::make_pair(bd, prob));
			magnitude += prob;
		}
	}

	// Otherwise the tier weights alone, without roles the response gates hold back (territory_max, unlock_after).
	// Gates leaving nothing to roll: roll without them, an idle factory only floats metal
	auto addTiers = [&](bool isGated) {
		for (unsigned i = 0; i < facDef.buildDefs.size(); ++i) {
			CCircuitDef* bd = facDef.buildDefs[i];
			if (isBuildable(bd) && (!isGated || militaryMgr->IsRoleAllowed(bd))) {
				candidates.push_back(std::make_pair(bd, weight(i)));
				magnitude += weight(i);
			}
		}
	};
	bool isResponse = !candidates.empty();
	if (!isResponse) {
		addTiers(true);
		if (magnitude <= 0.f) {
			candidates.clear();
			addTiers(false);
		}
	}

	CCircuitDef* buildDef = RollCandidate(candidates, magnitude);
	candidates.clear();

	if ((buildDef != nullptr) && buildDef->IsAvailable(frame)) {
		CRecruitTask* task = recruit(buildDef, isResponse ? CRecruitTask::Priority::HIGH : CRecruitTask::Priority::NORMAL);
		if ((task != nullptr) && (buildDef->GetMainRole() == ROLE_TYPE(BUILDER))) {
			CountBuilder(BuilderWhy::ROLL);
		}
		return task;
	}
	return nullptr;
}

bool CFactoryManager::IsHighPriority(CAllyUnit* unit) const
{
	auto it = unfinishedUnits.find(unit);
	if (it == unfinishedUnits.end()) {
		return false;
	}
	return IBuilderTask::Priority::HIGH == it->second->GetPriority();
}

static constexpr int REBUILD_SAFE_SEC = 3;  // a lost site is ready once safe at each check for this long
static constexpr int REBUILD_WAIT_SEC = 120;  // a replacement is owed this long after a loss, waiting for safety
static constexpr int REBUILD_BACKOFF_SEC = 180;  // a second loss at a site within this: no rebuild there for this long

void CFactoryManager::RecordLoss(CCircuitUnit* unit)
{
	if (factoryDefs.find(unit->GetCircuitDef()->GetId()) == factoryDefs.end()) {
		return;  // airpad
	}
	auto itFac = std::find_if(factories.begin(), factories.end(), [unit](const SFactory& f) { return f.unit == unit; });
	if (itFac == factories.end()) {
		return;
	}
	unsigned count = 0;
	for (CCircuitUnit* ass : itFac->nanos) {
		auto it = assists.find(ass);
		if ((it != assists.end()) && (it->second.size() == 1)) {  // in this factory's reach only
			lostNanos.insert(ass);
			++count;
		}
	}
	if (count == 0) {
		return;
	}
	orphanFrame = -1;

	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = unit->GetPos(frame);
	const int facing = unit->GetUnit()->GetBuildingFacing();
	const int backoff = FRAMES_PER_SEC * REBUILD_BACKOFF_SEC;
	// The rebuild of a site in reach lost too, soon: back off from there. Else the same spot again, or a new site
	const float sqReach = SQUARE(assistDef->GetBuildDistance());
	auto it = std::find_if(lostSites.begin(), lostSites.end(), [&pos, sqReach, frame, backoff](const SLostSite& s) {
		return (s.pos.SqDistance2D(pos) < sqReach) && (s.rebuildFrame >= 0) && (frame < s.rebuildFrame + backoff);
	});
	const bool isRepeat = (it != lostSites.end());
	if (isRepeat) {
		it->lostFrame = frame;
		it->dueFrame = -1;
		it->banFrame = frame + backoff;
	} else {
		const float sqSpot = SQUARE(std::max(unit->GetCircuitDef()->GetDef()->GetXSize(),
				unit->GetCircuitDef()->GetDef()->GetZSize()) * SQUARE_SIZE);
		it = std::find_if(lostSites.begin(), lostSites.end(), [&pos, sqSpot](const SLostSite& s) {
			return s.pos.SqDistance2D(pos) < sqSpot;
		});
		if (it == lostSites.end()) {
			lostSites.emplace_back();
			it = std::prev(lostSites.end());
			it->banFrame = it->rebuildFrame = -1;
		}
		it->pos = pos;
		it->facing = facing;
		it->def = unit->GetCircuitDef();
		it->lostFrame = frame;
		it->dueFrame = frame + FRAMES_PER_SEC * REBUILD_WAIT_SEC;
		it->safeFrame = -1;
	}
	circuit->DLOG("REBUILD %i:%02i lost %s at (%.0f, %.0f) with %u idle caretakers%s", frame / FRAMES_PER_SEC / 60,
			frame / FRAMES_PER_SEC % 60, unit->GetCircuitDef()->GetDef()->GetName(), pos.x, pos.z, count,
			isRepeat ? ": its rebuild lost too, none there for a while" : "");
}

const std::vector<CCircuitUnit*>& CFactoryManager::GetOrphanNanos()
{
	const int frame = circuit->GetLastFrame();
	if (orphanFrame == frame) {
		return orphanNanos;
	}
	orphanFrame = frame;
	orphanNanos.clear();
	for (auto it = lostNanos.begin(); it != lostNanos.end();) {
		auto ita = assists.find(*it);
		if ((ita == assists.end()) || !ita->second.empty()) {
			it = lostNanos.erase(it);  // dead, or a factory has it again
		} else {
			orphanNanos.push_back(*it++);
		}
	}
	return orphanNanos;
}

unsigned CFactoryManager::CountOrphanNanosAt(const AIFloat3& pos, float margin)
{
	const int frame = circuit->GetLastFrame();
	unsigned count = 0;
	for (CCircuitUnit* nano : GetOrphanNanos()) {
		const float reach = nano->GetCircuitDef()->GetBuildDistance() - margin;
		if (nano->GetPos(frame).SqDistance2D(pos) < SQUARE(reach)) {
			++count;
		}
	}
	return count;
}

CFactoryManager::SLostSite* CFactoryManager::GetRebuildSite(bool isReady, bool isOwed, CCircuitDef* facDef,
															 CCircuitUnit* unit)
{
	const int frame = circuit->GetLastFrame();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	SLostSite* best = nullptr;
	unsigned bestCount = 0;
	for (SLostSite& site : lostSites) {
		if ((frame < site.banFrame)
			|| (isReady && ((site.safeFrame < 0) || (frame < site.safeFrame + FRAMES_PER_SEC * REBUILD_SAFE_SEC)))
			|| (isOwed && (frame >= site.dueFrame))
			|| ((facDef != nullptr) && !terrainMgr->CanBeBuiltAt(facDef, site.pos))
			|| ((unit != nullptr) && !terrainMgr->CanReachAtSafe(unit, site.pos, unit->GetCircuitDef()->GetBuildDistance())))
		{
			continue;
		}
		const unsigned count = CountOrphanNanosAt(site.pos, 0.f);
		if (count > bestCount) {
			bestCount = count;
			best = &site;
		}
	}
	return best;
}

bool CFactoryManager::IsRebuildOwed() const
{
	const int frame = circuit->GetLastFrame();
	return std::any_of(lostSites.begin(), lostSites.end(), [frame](const SLostSite& s) { return frame < s.dueFrame; });
}

IBuilderTask* CFactoryManager::EnqueueRebuild(IBuilderTask::Priority priority, CCircuitDef* facDef, SLostSite& site,
											  const AIFloat3& fallbackPos)
{
	IBuilderTask* task = circuit->GetBuilderManager()->EnqueueFactory(priority, facDef, site.pos, 0.f);
	static_cast<CBFactoryTask*>(task)->SetRebuild(site.pos, site.facing, fallbackPos);
	const int frame = circuit->GetLastFrame();
	site.dueFrame = -1;
	site.rebuildFrame = frame;
	circuit->DLOG("REBUILD %i:%02i %s at (%.0f, %.0f), priority %i, %u idle caretakers in reach",
			frame / FRAMES_PER_SEC / 60, frame / FRAMES_PER_SEC % 60, facDef->GetDef()->GetName(), site.pos.x,
			site.pos.z, static_cast<int>(priority), CountOrphanNanosAt(site.pos, 0.f));
	return task;
}

void CFactoryManager::UpdateRebuild()
{
	if (lostSites.empty()) {
		return;
	}
	const int frame = circuit->GetLastFrame();
	CThreatMap* threatMap = circuit->GetThreatMap();
	for (auto it = lostSites.begin(); it != lostSites.end();) {
		if (CountOrphanNanosAt(it->pos, 0.f) == 0) {
			it->dueFrame = -1;  // nothing idle here any more
			if (frame >= std::max(it->lostFrame, it->rebuildFrame) + FRAMES_PER_SEC * REBUILD_BACKOFF_SEC) {
				it = lostSites.erase(it);  // nor a recent loss to back off from
				continue;
			}
		}
		if (threatMap->GetAllThreatAt(it->pos) > THREAT_MIN) {
			it->safeFrame = -1;
		} else if (it->safeFrame < 0) {
			it->safeFrame = frame;
		}
		++it;
	}

	// With no factory that makes constructors, checkBuilderFactory queued one at once (on the spot if it was safe)
	if (!HasBuilderFactory(frame)
		|| !circuit->GetBuilderManager()->GetTasks(IBuilderTask::BuildType::FACTORY).empty())
	{
		return;
	}
	SLostSite* site = GetRebuildSite(true, true);
	if (site == nullptr) {
		return;
	}
	CCircuitDef* facDef = site->def->IsAvailable(frame) ? site->def : GetFactoryToBuild(site->pos);
	if (facDef != nullptr) {
		EnqueueRebuild(IBuilderTask::Priority::HIGH, facDef, *site, circuit->GetSetupManager()->GetBasePos());
	}
}

CCircuitDef* CFactoryManager::GetFactoryToBuild(AIFloat3 position, bool isStart, bool isReset)
{
	CCircuitDef* facDef = factoryData->GetFactoryToBuild(circuit, position, isStart, isReset);
	if ((facDef == nullptr) && utils::is_valid(position)) {
		facDef = factoryData->GetFactoryToBuild(circuit, -RgtVector, isStart, isReset);
	}
	return facDef;
}

void CFactoryManager::AddFactory(const CCircuitDef* cdef)
{
	factoryData->AddFactory(cdef);
}

void CFactoryManager::DelFactory(const CCircuitDef* cdef)
{
	factoryData->DelFactory(cdef);
}

CCircuitDef* CFactoryManager::GetRoleDef(const CCircuitDef* facDef, CCircuitDef::RoleT role) const
{
	auto it = factoryDefs.find(facDef->GetId());
	return (it != factoryDefs.end()) ? it->second.GetRoleDef(role) : nullptr;
}

CCircuitDef* CFactoryManager::GetLandDef(const CCircuitDef* facDef) const
{
	auto it = factoryDefs.find(facDef->GetId());
	return (it != factoryDefs.end()) ? it->second.landDef : nullptr;
}

CCircuitDef* CFactoryManager::GetWaterDef(const CCircuitDef* facDef) const
{
	auto it = factoryDefs.find(facDef->GetId());
	return (it != factoryDefs.end()) ? it->second.waterDef : nullptr;
}

void CFactoryManager::EnableFactory(CCircuitUnit* unit)
{
	factoryPower += unit->GetBuildSpeed();
	orphanFrame = -1;  // it may take idle caretakers

	// check nanos around
	std::set<CCircuitUnit*> nanos;
	float radius = assistDef->GetBuildDistance();
	const AIFloat3& pos = unit->GetPos(circuit->GetLastFrame());
	COOAICallback* clb = circuit->GetCallback();
	auto units = clb->GetFriendlyUnitsIn(pos, radius);
	int teamId = circuit->GetTeamId();
	for (Unit* nano : units) {
		if (nano == nullptr) {
			continue;
		}
		int unitId = nano->GetUnitId();
		CCircuitDef* nDef = circuit->GetCircuitDef(clb->Unit_GetDefId(unitId));
		if (nDef->IsAssist() && (nano->GetTeam() == teamId) && !nano->IsBeingBuilt()) {
			CCircuitUnit* ass = circuit->GetTeamUnit(unitId);
			// NOTE: OOAICallback::GetFriendlyUnits may return yet unregistered units created in GamePreload
			if (ass != nullptr) {
				nanos.insert(ass);

				std::set<CCircuitUnit*>& facs = assists[ass];
				if (facs.empty()) {
					factoryPower += ass->GetBuildSpeed();
				}
				facs.insert(unit);
			}
		}
		delete nano;
	}
//	utils::free_clear(units);

	if (factories.empty()) {
		circuit->GetSetupManager()->SetBasePos(pos);
		circuit->GetMilitaryManager()->MakeBaseDefence(pos);
	}

	auto it = factoryDefs.find(unit->GetCircuitDef()->GetId());
	if (it != factoryDefs.end()) {
		const SFactoryDef& facDef = it->second;
		factories.emplace_back(unit, nanos, facDef.nanoCount, facDef.GetRoleDef(ROLE_TYPE(BUILDER)));
	} else {
		factories.emplace_back(unit, nanos, 0, nullptr);
	}

	if (unit->GetCircuitDef()->GetMobileId() < 0) {
		validAir.insert(unit);
	}
}

bool CFactoryManager::HasBuilderFactory(int frame) const
{
	for (const SFactory& fac : factories) {
		if ((fac.builder != nullptr) && fac.builder->IsAvailable(frame)) {
			return true;
		}
	}
	return false;
}

void CFactoryManager::DisableFactory(CCircuitUnit* unit)
{
	std::vector<CRecruitTask*> garbageTasks;
	for (CRecruitTask* task : factoryTasks) {
		if (task->GetAssignees().empty()) {
			garbageTasks.push_back(task);
		}
	}
	for (CRecruitTask* task : garbageTasks) {
		AbortTask(task);
	}

	// No factory left that makes constructors: one replacement at NOW (placed frames first), no other unplaced factory jobs
	auto checkBuilderFactory = [this](const int frame) {
		if (HasBuilderFactory(frame)) {
			return;
		}
		CBuilderManager* builderMgr = this->circuit->GetBuilderManager();
		bool hasFrame = false;  // a placed frame that makes constructors (maybe a NORMAL expansion)
		IBuilderTask* nowJob = nullptr;  // an unplaced NOW job an earlier loss queued
		const std::set<IBuilderTask*> tasks = builderMgr->GetTasks(IBuilderTask::BuildType::FACTORY);  // abort edits it
		for (IBuilderTask* task : tasks) {
			auto it = factoryDefs.find(task->GetBuildDef()->GetId());
			if (it == factoryDefs.end()) {
				continue;  // airpad
			}
			CCircuitDef* bdef = it->second.GetRoleDef(ROLE_TYPE(BUILDER));
			const bool isBuilderFac = (bdef != nullptr) && bdef->IsAvailable(frame);
			if (task->GetTarget() != nullptr) {
				if (isBuilderFac) {
					task->ChangePriority(IBuilderTask::Priority::NOW);
					hasFrame = true;
				}
			} else if (isBuilderFac && (nowJob == nullptr) && (task->GetPriority() == IBuilderTask::Priority::NOW)) {
				nowJob = task;
			} else {
				builderMgr->AbortTask(task);  // a NORMAL expansion out at a front cluster, or no constructors
			}
		}
		if (hasFrame) {
			if (nowJob != nullptr) {
				builderMgr->AbortTask(nowJob);  // finish the frame first
			}
		} else if (nowJob == nullptr) {
			// At once: no waiting with no constructor factory. A lost factory's spot (its caretakers idle) if it's safe
			// now; else next to the first constructor that takes it, which looks at the spot again then
			SLostSite* site = GetRebuildSite(false, false);
			CCircuitDef* facDef = nullptr;
			if ((site != nullptr) && site->def->IsAvailable(frame)) {
				CCircuitDef* bdef = GetRoleDef(site->def, ROLE_TYPE(BUILDER));
				facDef = ((bdef != nullptr) && bdef->IsAvailable(frame)) ? site->def : nullptr;
			}
			if (facDef == nullptr) {
				facDef = GetFactoryToBuild(-RgtVector, true, true);
			}
			if (facDef == nullptr) {
				return;
			}
			if ((site != nullptr) && (this->circuit->GetThreatMap()->GetAllThreatAt(site->pos) <= THREAT_MIN)) {
				EnqueueRebuild(IBuilderTask::Priority::NOW, facDef, *site, -RgtVector);
			} else {
				IBuilderTask* task = builderMgr->EnqueueFactory(IBuilderTask::Priority::NOW, facDef, -RgtVector);
				if (site != nullptr) {
					static_cast<CBFactoryTask*>(task)->SetRebuild(site->pos, site->facing, -RgtVector);
					site->dueFrame = -1;
					site->rebuildFrame = frame;
				}
			}
		}
	};

	if (unit->GetTask()->GetType() == IUnitTask::Type::NIL) {
		checkBuilderFactory(circuit->GetLastFrame());
		return;
	}
	factoryPower -= unit->GetBuildSpeed();
	for (auto it = factories.begin(); it != factories.end(); ++it) {
		if (it->unit != unit) {
			continue;
		}
		for (CCircuitUnit* ass : it->nanos) {
			std::set<CCircuitUnit*>& facs = assists[ass];
			facs.erase(unit);
			if (facs.empty()) {
				factoryPower -= ass->GetBuildSpeed();
			}
		}
//			factories.erase(it);  // NOTE: micro-opt
		*it = factories.back();
		factories.pop_back();
		break;
	}

	if (!factories.empty()) {
		const AIFloat3& pos = factories.front().unit->GetPos(circuit->GetLastFrame());
		circuit->GetSetupManager()->SetBasePos(pos);
	}

	if (unit->GetCircuitDef()->GetMobileId() < 0) {
		validAir.erase(unit);
	}

	checkBuilderFactory(circuit->GetLastFrame());
}

IUnitTask* CFactoryManager::DefaultMakeTask(CCircuitUnit* unit)
{
	const IUnitTask* task = nullptr;

	if (unit->GetCircuitDef()->IsAssist()) {
		task = CreateAssistTask(unit);

	} else {

		task = UpdateSpotsBuilder(unit);  // ahead of the queue
		// Escalation pause: queued army jobs wait, constructors and anti-air still get built
		const bool isEscalation = circuit->GetBuilderManager()->IsEscalationBusy();
		for (auto it = factoryTasks.begin(); (task == nullptr) && (it != factoryTasks.end()); ++it) {
			const CRecruitTask* candy = *it;
			if (isEscalation && (candy->GetRecruitType() != CRecruitTask::RecruitType::BUILDPOWER)
				&& (candy->GetRecruitType() != CRecruitTask::RecruitType::AA))
			{
				continue;
			}
			if (candy->CanAssignTo(unit)) {
				task = candy;
				break;
			}
		}

		if (task == nullptr) {
			task = CreateFactoryTask(unit);
		}
	}

	return const_cast<IUnitTask*>(task);  // if nullptr then continue to Wait (or Idle)
}

IUnitTask* CFactoryManager::CreateFactoryTask(CCircuitUnit* unit)
{
	if (unit->GetCircuitDef()->GetMobileId() < 0) {
		if (circuit->GetEnemyManager()->IsAirValid()) {
			if (validAir.find(unit) == validAir.end()) {
				EnableFactory(unit);
			}
		} else {
			if (validAir.find(unit) != validAir.end()) {
				DisableFactory(unit);
			}
			return EnqueueWait(false, FRAMES_PER_SEC * 10);
		}
	}

	IUnitTask* task = UpdateBuildPower(unit);
	if (task != nullptr) {
		return task;
	}
	// Escalation pause: no army, the metal goes to the superweapon. Anti-air still, if enemy air calls for it
	if (circuit->GetBuilderManager()->IsEscalationBusy()) {
		task = UpdateEscalationAA(unit);
		return (task != nullptr) ? task : EnqueueWait(false, FRAMES_PER_SEC * 3);
	}

	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	// Metal stalls (the constructors' latch) and the factories are over their ms_pull share, this one included: wait
	const bool isStalling = economyMgr->IsMetalStall() && economyMgr->IsFactoryOverShare(unit);
	const bool isNotReady = !economyMgr->IsExcessed() || isStalling;
	if (isNotReady) {
		return EnqueueWait(false, FRAMES_PER_SEC * 3);
	}

	task = UpdateFirePower(unit);
	if (task != nullptr) {
		return task;
	}

	return EnqueueWait(false, FRAMES_PER_SEC * 3);
}

CRecruitTask* CFactoryManager::UpdateEscalationAA(CCircuitUnit* unit)
{
	if (!CanEnqueueTask() || (circuit->GetEnemyManager()->GetEnemyCost(ROLE_TYPE(AIR)) < 1.f)) {
		return nullptr;
	}
	// One at a time: RoleProbability counts finished anti-air only, every paused factory would queue one
	for (const CRecruitTask* t : factoryTasks) {
		if (t->GetRecruitType() == CRecruitTask::RecruitType::AA) {
			return nullptr;
		}
	}
	auto it = factoryDefs.find(unit->GetCircuitDef()->GetId());
	if (it == factoryDefs.end()) {
		return nullptr;
	}
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = unit->GetPos(frame);
	const float range = unit->GetCircuitDef()->GetBuildDistance();
	std::vector<std::pair<CCircuitDef*, float>> candidates;
	float magnitude = 0.f;
	for (CCircuitDef* bd : it->second.buildDefs) {
		if ((bd->GetMainRole() != ROLE_TYPE(AA)) || !bd->IsAvailable(frame) || !terrainMgr->CanBeBuiltAt(bd, pos, range)) {
			continue;
		}
		const float prob = militaryMgr->RoleProbability(bd);  // > 0: enemy air outweighs our anti-air (response.json)
		if (prob > 0.f) {
			candidates.push_back(std::make_pair(bd, prob));
			magnitude += prob;
		}
	}
	if (candidates.empty()) {
		return nullptr;
	}
	CCircuitDef* buildDef = RollCandidate(candidates, magnitude);
	if (buildDef == nullptr) {
		buildDef = candidates.back().first;
	}
	UnitDef* def = unit->GetCircuitDef()->GetDef();
	const float radius = std::max(def->GetXSize(), def->GetZSize()) * SQUARE_SIZE / 2;
	return EnqueueTask(CRecruitTask::Priority::NORMAL, buildDef, pos, CRecruitTask::RecruitType::AA, radius);
}

bool CFactoryManager::IsRepairSlow(CAllyUnit* unit) const
{
	return circuit->GetLastFrame() < unit->GetDamagedFrame() + FRAMES_PER_SEC * 10;  // REPAIR_PENALTY_TIME = 300
}

CFactoryManager::SAssistJob CFactoryManager::PickAssistJob(CCircuitUnit* nano)
{
	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	const bool isMetalEmpty = economyMgr->IsMetalEmpty();
	const AIFloat3& pos = nano->GetPos(circuit->GetLastFrame());
	const float radius = nano->GetCircuitDef()->GetBuildDistance();

	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	CCircuitDef* terraDef = builderMgr->GetTerraDef();
	const float maxCost = economyMgr->GetMaxBuildSec() * economyMgr->GetAvgMetalIncome();
	CAllyUnit* buildTarget = nullptr;
	float curCost = std::numeric_limits<float>::max();
	bool isBuildHigh = false;
	CAllyUnit* repairTarget[2] = {nullptr, nullptr};  // [isSlow]: the most metal value its lost health stands for
	float curLoss[2] = {0.f, 0.f};
	circuit->UpdateFriendlyUnits();
	// NOTE: OOAICallback::GetFriendlyUnitsIn depends on unit's radius
	auto units = circuit->GetCallback()->GetFriendlyUnitsIn(pos, radius * 0.9f);
	for (Unit* u : units) {
		CAllyUnit* candUnit = circuit->GetFriendlyUnit(u);
		if ((candUnit == nullptr) || (candUnit == nano) || builderMgr->IsReclaimed(candUnit)) {
			continue;  // a nano can't repair itself
		}
		CCircuitDef* cdef = candUnit->GetCircuitDef();
		if (cdef == nullptr) {
			continue;  // an ally's unit of a def we don't know (CAllyTeam keeps those too)
		}
		const float maxHealth = u->GetMaxHealth();
		const float missing = (maxHealth - u->GetHealth()) / maxHealth;
		if (u->IsBeingBuilt()) {
			// Frames: high priority first, then the least build time left
			const bool isHigh = IsHighPriority(candUnit);
			const float buildTime = cdef->GetBuildTime() * missing;
			if ((!isHigh && isBuildHigh) || ((isHigh == isBuildHigh) && (buildTime >= curCost))) {
				continue;
			}
			if (isHigh || (!isMetalEmpty && cdef->IsAssistable()) || (*cdef == *terraDef) || (buildTime < maxCost)) {
				isBuildHigh = isHigh;
				curCost = buildTime;
				buildTarget = candUnit;
			}
		} else if (cdef->IsRepairable()) {
			const bool isSlow = IsRepairSlow(candUnit);
			const float loss = cdef->GetCostM() * missing;
			if (loss > curLoss[isSlow]) {
				curLoss[isSlow] = loss;
				repairTarget[isSlow] = candUnit;
			}
		}
	}
	utils::free_clear(units);

	using Kind = SAssistJob::Kind;
	if (repairTarget[false] != nullptr) {
		return {Kind::REPAIR, repairTarget[false], false};
	}
	if ((buildTarget != nullptr) && (!isMetalEmpty || isBuildHigh)) {
		return {Kind::FRAME, buildTarget};
	}
	if (repairTarget[true] != nullptr) {
		return {Kind::REPAIR, repairTarget[true], true};
	}
	if (isMetalEmpty && circuit->GetCallback()->IsFeaturesIn(pos, radius)) {
		return {Kind::RECLAIM};
	}
	if (buildTarget != nullptr) {
		return {Kind::FRAME, buildTarget};
	}
	return {};
}

IBuilderTask* CFactoryManager::EnqueueAssist(const SAssistJob& job, CCircuitUnit* nano)
{
	switch (job.kind) {
		case SAssistJob::Kind::REPAIR:
			return EnqueueRepair(IBuilderTask::Priority::NORMAL, job.target);
		case SAssistJob::Kind::FRAME:
			return EnqueueRepair(job.target->GetCircuitDef()->IsMobile() ? IBuilderTask::Priority::HIGH
					: IBuilderTask::Priority::NORMAL, job.target);
		case SAssistJob::Kind::RECLAIM:
			return EnqueueReclaim(IBuilderTask::Priority::NORMAL, nano->GetPos(circuit->GetLastFrame()),
					nano->GetCircuitDef()->GetBuildDistance());
		default:
			return nullptr;
	}
}

bool CFactoryManager::AssistNext(CCircuitUnit* nano)
{
	if (nano->GetTask() != idleTask) {
		return false;
	}
	IBuilderTask* task = EnqueueAssist(PickAssistJob(nano), nano);
	if (task == nullptr) {
		return false;
	}
	AssignTask(nano, task);
	return true;
}

IUnitTask* CFactoryManager::CreateAssistTask(CCircuitUnit* unit)
{
	IBuilderTask* task = EnqueueAssist(PickAssistJob(unit), unit);
	return (task != nullptr) ? static_cast<IUnitTask*>(task) : EnqueueWait(false, FRAMES_PER_SEC * 3);
}

void CFactoryManager::Watchdog()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	auto checkIdler = [this](CCircuitUnit* unit) {
		if (unit->GetTask()->GetType() == IUnitTask::Type::PLAYER) {
			return;
		}
		UnitIdle(unit);  // acts only if the unit has no orders
	};

	for (SFactory& fac : factories) {
		checkIdler(fac.unit);
	}

	for (auto& kv : assists) {
		checkIdler(kv.first);
	}
}

CCircuitUnit* CFactoryManager::GetGuardFactory(CCircuitUnit* nano, ICoreUnit::Id targetId)
{
	if (!isNanoGuard) {
		return nullptr;
	}
	CCircuitUnit* frame = circuit->GetTeamUnit(targetId);
	auto it = (frame != nullptr) ? unfinishedUnits.find(frame) : unfinishedUnits.end();
	auto itA = assists.find(nano);
	if ((it == unfinishedUnits.end()) || (itA == assists.end())) {
		return nullptr;
	}
	for (CCircuitUnit* fac : it->second->GetAssignees()) {
		if (itA->second.find(fac) != itA->second.end()) {
			return fac;
		}
	}
	return nullptr;
}

static constexpr int ENGINE_CMD_GUARD = 25;  // engine's CMD_GUARD

bool CFactoryManager::IsGuarding(CCircuitUnit* nano, CCircuitUnit* fac) const
{
	if (!isNanoGuard) {
		return false;
	}
	auto itA = assists.find(nano);
	if (itA == assists.end()) {
		return false;
	}
	// The engine's guard puts its repair of the factory's unit in front of the guard: look past it
	bool isGuard = false;
	auto commands = nano->GetUnit()->GetCurrentCommands();
	for (springai::Command* cmd : commands) {
		if (cmd->GetId() != ENGINE_CMD_GUARD) {
			continue;
		}
		const std::vector<float> params = cmd->GetParams();
		if (params.empty()) {
			continue;
		}
		const ICoreUnit::Id guardeeId = static_cast<ICoreUnit::Id>(params[0]);
		for (CCircuitUnit* f : itA->second) {
			if (((fac == nullptr) || (f == fac)) && (f->GetId() == guardeeId)) {
				isGuard = true;
				break;
			}
		}
		break;  // the first guard is the one the engine runs
	}
	utils::free_clear(commands);
	return isGuard;
}

bool CFactoryManager::GuardFactory(CCircuitUnit* nano, CCircuitUnit* fac)
{
	if (!isNanoGuard) {
		return false;
	}
	auto itA = assists.find(nano);
	if ((itA == assists.end()) || itA->second.empty()) {
		return false;
	}
	const int frame = circuit->GetLastFrame();
	if (fac == nullptr) {
		const AIFloat3& pos = nano->GetPos(frame);
		float bestSq = std::numeric_limits<float>::max();
		for (CCircuitUnit* f : itA->second) {
			const float sq = pos.SqDistance2D(f->GetPos(frame));
			if (sq < bestSq) {
				bestSq = sq;
				fac = f;
			}
		}
	}
	if (IsGuarding(nano, fac)) {
		return true;
	}
	TRY_UNIT(circuit, nano,
		nano->GetUnit()->Guard(fac->GetUnit(), UNIT_CMD_OPTION, frame + FRAMES_PER_SEC * 60);
	)
	return true;
}

void CFactoryManager::UpdateIdle()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	idleTask->Update();
}

void CFactoryManager::UpdateFactory()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	if (updateIterator >= updateTasks.size()) {
		updateIterator = 0;
	}

	int lastFrame = circuit->GetLastFrame();
	// stagger the Update's
	unsigned int n = (updateTasks.size() / TEAM_SLOWUPDATE_RATE) + 1;

	while ((updateIterator < updateTasks.size()) && (n != 0)) {
		IUnitTask* task = updateTasks[updateIterator];
		if (task->IsDead()) {
			updateTasks[updateIterator] = updateTasks.back();
			updateTasks.pop_back();
			ReleaseDeadTask(task);  // delete task (a unit still on it is moved off first)
		} else {
			int frame = task->GetLastTouched();
			int timeout = task->GetTimeout();
			if ((frame != -1) && (timeout > 0) && (lastFrame - frame >= timeout)) {
				AbortTask(task);
			} else {
				task->Update();
			}
			++updateIterator;
			n--;
		}
	}
}

} // namespace circuit
