/*
 * MilitaryManager.cpp
 *
 *  Created on: Sep 5, 2014
 *      Author: rlcevg
 */

#include "module/MilitaryManager.h"
#include "module/FactoryManager.h"
#include "module/AATurretPicker.h"
#include "module/AllyCover.h"
#include "module/AttackBalance.h"
#include "module/LossLog.h"
#include "module/Protect.h"
#include "module/SetPiece.h"
#include "module/Strategy.h"
#include "module/RaidDefence.h"
#include "task/fighter/FleeReach.h"
#include "module/BuilderManager.h"
#include "module/ChokeDefence.h"
#include "module/Frontline.h"
#include "module/SensorPlanner.h"
#include "module/CreepPlanner.h"
#include "module/TurretPicker.h"
#include "module/EconomyManager.h"
#include "map/InfluenceMap.h"
#include "map/ThreatMap.h"
#include "map/MapManager.h"
#include "resource/MetalManager.h"
#include "setup/SetupManager.h"
#include "setup/DefenceMatrix.h"
#include "task/NilTask.h"
#include "task/IdleTask.h"
#include "task/RetreatTask.h"
#include "task/builder/DefenceTask.h"
#include "task/fighter/RallyTask.h"
#include "task/fighter/GuardTask.h"
#include "task/fighter/DefendTask.h"
#include "task/fighter/ScoutTask.h"
#include "task/fighter/RaidTask.h"
#include "task/fighter/RaidDefendTask.h"
#include "task/fighter/AttackTask.h"
#include "task/fighter/GunshipTask.h"
#include "task/fighter/ClusterAttackTask.h"
#include "task/fighter/BombTask.h"
#include "task/fighter/ArtilleryTask.h"
#include "task/fighter/AntiAirTask.h"
#include "task/fighter/AntiHeavyTask.h"
#include "task/fighter/SupportTask.h"
#include "task/static/SuperTask.h"
#include "task/static/PriorityArtyTask.h"
#include "terrain/ChokeMap.h"
#include "terrain/TerrainManager.h"
#include "terrain/path/PathFinder.h"
#include "terrain/path/QueryPathMulti.h"
#include "terrain/path/QueryCostMap.h"
#include "unit/ally/AllyUnit.h"
#include "unit/enemy/EnemyUnit.h"
#include "unit/enemy/EnemyManager.h"
#include "module/ClusterPlanner.h"
#include "CircuitAI.h"
#include "util/Scheduler.h"
#include "util/Utils.h"
#include "json/json.h"

#include "spring/SpringCallback.h"
#include "spring/SpringMap.h"
#include "Game.h"

#include <cmath>
#include <iterator>
#include <limits>

#include "AISCommands.h"
#include "Command.h"
#include "Team.h"
#include "Log.h"

namespace circuit {

using namespace springai;

#define RESPONSE_HOLD		3  // UpdateResponseGates samples (2 s apart) a gate change or an unlock must hold
#define POOL_COPIES			8  // QueueTowers: most walks of a pooled list
#define SPOT_GIVE_UP		(FRAMES_PER_SEC * 600)  // choke.spot.enable: two failures this close give a type up this long

// A quota object's number (quota.<quota>.<key>): missing, def; not a number, logged and def; else clamped to lo..hi
// (logged when it is)
static float ReadQuotaNum(CCircuitAI* circuit, const std::string& cfgName, const char* quota, const Json::Value& q,
		const char* key, float def, float lo, float hi)
{
	const Json::Value& v = q[key];
	if (v.isNull()) {
		return def;
	}
	if (!v.isNumeric()) {
		circuit->LOG("CONFIG %s: quota.%s.%s must be a number %g..%g, using %g", cfgName.c_str(), quota, key, lo, hi, def);
		return def;
	}
	const float val = v.asFloat();
	const float clamped = utils::clamp(val, lo, hi);
	if (clamped != val) {
		circuit->LOG("CONFIG %s: quota.%s.%s %g clamped to %g", cfgName.c_str(), quota, key, val, clamped);
	}
	return clamped;
}

// A quota object's flag (quota.<quota>.<key>): missing, def; not true or false, logged and def
static bool ReadQuotaFlag(CCircuitAI* circuit, const std::string& cfgName, const char* quota, const Json::Value& q,
		const char* key, bool def)
{
	const Json::Value& v = q[key];
	if (!v.isNull() && !v.isBool()) {
		circuit->LOG("CONFIG %s: quota.%s.%s must be true or false, using %s", cfgName.c_str(), quota, key,
				def ? "true" : "false");
	}
	return v.isBool() ? v.asBool() : def;
}

// A quota object's keys. Not an object: logged, and every key is missing (so its feature is off)
struct SQuota {
	SQuota(CCircuitAI* circuit, const std::string& cfgName, const Json::Value& quotas, const char* name)
			: circuit(circuit), cfgName(cfgName), name(name)
			, q(quotas[name].isObject() ? quotas[name] : Json::Value::nullSingleton())
	{
		if (!quotas[name].isNull() && !quotas[name].isObject()) {
			circuit->LOG("CONFIG %s: quota.%s must be an object, it is off", cfgName.c_str(), name);
		}
	}
	float Num(const char* key, float def, float lo, float hi) const {
		return ReadQuotaNum(circuit, cfgName, name, q, key, def, lo, hi);
	}
	bool Flag(const char* key, bool def) const { return ReadQuotaFlag(circuit, cfgName, name, q, key, def); }

	CCircuitAI* circuit;
	const std::string& cfgName;
	const char* name;
	const Json::Value& q;
};

CMilitaryManager::CMilitaryManager(CCircuitAI* circuit)
		: IUnitModule(circuit)
		, fightIterator(0)
		, defenceIdx(0)
		, sweepIdx(0)
		, isCallingOff(false)
		, scoutIdx(0)
		, armyCost(0.f)
		, isAttackThreatFloor(false)
		, enemyHalfLife(0.f)
		, attackThreatFloorLogFrame(0)
		, attackRally(IFighterTask::FightType::ATTACK, false, "RALLY")
		, raidRally(IFighterTask::FightType::RAID, true, "RAID RALLY")
		, attackBaseGather(true)
		, attackIdleMerge(true)
		, heavySeenFrame(-1)
		, heavySeenAge(std::numeric_limits<int>::max())
		, radarDef(nullptr)
		, sonarDef(nullptr)
		, bigGunDef(nullptr)
{
	const float width = CTerrainManager::GetTerrainWidth();
	const float height = CTerrainManager::GetTerrainHeight();
	invMapDiagonal = 1.f / std::max(sqrtf(width * width + height * height), 1.f);

	circuit->GetScheduler()->RunOnInit(std::make_shared<CGameTask>(&CMilitaryManager::Init, this));

	/*
	 * Defence handlers
	 */
	auto defenceFinishedHandler = [this](CCircuitUnit* unit) {
		TRY_UNIT(this->circuit, unit,
			unit->GetUnit()->Stockpile(UNIT_COMMAND_OPTION_SHIFT_KEY | UNIT_COMMAND_OPTION_CONTROL_KEY);
		)
	};
	auto defenceDestroyedHandler = [this](CCircuitUnit* unit, CEnemyInfo* attacker) {
		if (offPointsTowers.erase(unit->GetId()) > 0) {
			return;  // no defence point counted it
		}
		int frame = this->circuit->GetLastFrame();
		float defCost = unit->GetCircuitDef()->GetCostM();
		CDefenceMatrix::SDefPoint* point = defence->GetDefPoint(unit->GetPos(frame), defCost);
		if (point != nullptr) {
			point->cost = std::max(point->cost - defCost, 0.f);  // GetDefPoint may fall back to a point without that cost
		}
	};

	/*
	 * Attacker handlers
	 */
	auto attackerCreatedHandler = [this](CCircuitUnit* unit, CCircuitUnit* builder) {
		if (unit->GetTask() == nullptr) {
			unit->SetManager(this);
			nilTask->AssignTo(unit);
			this->circuit->AddActionUnit(unit);
		}
	};
	auto attackerFinishedHandler = [this](CCircuitUnit* unit) {
		if (unit->GetTask() == nullptr) {
			unit->SetManager(this);
			this->circuit->AddActionUnit(unit);
		}
		idleTask->AssignTo(unit);

		army.insert(unit);
		AddArmyCost(unit);

		// "guarded" attribute: this unit gets a guard slot like an early builder
		if (unit->GetCircuitDef()->IsAttrGuarded() && !unit->GetCircuitDef()->IsAbleToFly()) {
			AddGuardTask(unit);
		}

		TRY_UNIT(this->circuit, unit,
			if (unit->GetCircuitDef()->IsAbleToFly()) {
				if (unit->GetCircuitDef()->IsAttrNoStrafe()) {
					unit->CmdAirStrafe(0);
				}
				if (unit->GetCircuitDef()->IsRoleMine()) {
					unit->GetUnit()->SetIdleMode(1);
				}
			}
			if (unit->GetCircuitDef()->IsAttrStock()) {
				unit->GetUnit()->Stockpile(UNIT_COMMAND_OPTION_SHIFT_KEY | UNIT_COMMAND_OPTION_CONTROL_KEY);
				unit->CmdMiscPriority(2);
			}
		)
	};
	auto attackerIdleHandler = [this](CCircuitUnit* unit) {
		// NOTE: Avoid instant task reassignment, though it may be not relevant for attackers
		if (this->circuit->GetLastFrame() > unit->GetTaskFrame()/* + FRAMES_PER_SEC*/) {
			unit->GetTask()->OnUnitIdle(unit);
		}
	};
	auto attackerDamagedHandler = [](CCircuitUnit* unit, CEnemyInfo* attacker) {
		unit->GetTask()->OnUnitDamaged(unit, attacker);
	};
	auto attackerDestroyedHandler = [this](CCircuitUnit* unit, CEnemyInfo* attacker) {
		DelGuardTask(unit);  // its own guard slot, if it has the "guarded" attribute
		IUnitTask* task = unit->GetTask();
		task->OnUnitDestroyed(unit, attacker);  // can change task
		unit->GetTask()->RemoveAssignee(unit);  // Remove unit from IdleTask

		if (task->GetType() == IUnitTask::Type::NIL) {
			return;
		}

		DelArmyCost(unit);
		army.erase(unit);
	};

	/*
	 * Superweapon handlers
	 */
	auto superCreatedHandler = [this](CCircuitUnit* unit, CCircuitUnit* builder) {
		if (unit->GetTask() == nullptr) {
			unit->SetManager(this);
			nilTask->AssignTo(unit);
			this->circuit->AddActionUnit(unit);
		}
	};
	auto superFinishedHandler = [this](CCircuitUnit* unit) {
		if (unit->GetTask() == nullptr) {
			unit->SetManager(this);
			this->circuit->AddActionUnit(unit);
		}
		idleTask->AssignTo(unit);

		TRY_UNIT(this->circuit, unit,
			unit->GetUnit()->SetTrajectory(1);
			if (unit->GetCircuitDef()->IsAttrStock()) {
				unit->GetUnit()->Stockpile(UNIT_COMMAND_OPTION_SHIFT_KEY | UNIT_COMMAND_OPTION_CONTROL_KEY);
				unit->CmdMiscPriority(2);
			}
		)
	};
	auto superDestroyedHandler = [](CCircuitUnit* unit, CEnemyInfo* attacker) {
		IUnitTask* task = unit->GetTask();
		task->OnUnitDestroyed(unit, attacker);  // can change task
		unit->GetTask()->RemoveAssignee(unit);  // Remove unit from IdleTask
	};

	/*
	 * Defend buildings handler
	 */
//	auto structDamagedHandler = [this](CCircuitUnit* unit, CEnemyInfo* attacker) {
//		const std::set<IFighterTask*>& tasks = GetTasks(IFighterTask::FightType::DEFEND);
//		if (tasks.empty()) {
//			return;
//		}
//		int frame = this->circuit->GetLastFrame();
//		const AIFloat3& pos = unit->GetPos(frame);
//		CTerrainManager* terrainMgr = this->circuit->GetTerrainManager();
//		CDefendTask* defendTask = nullptr;
//		float minSqDist = std::numeric_limits<float>::max();
//		for (IFighterTask* task : tasks) {
//			CDefendTask* dt = static_cast<CDefendTask*>(task);
//			const float sqDist = pos.SqDistance2D(dt->GetPosition());
//			if ((minSqDist <= sqDist) || !terrainMgr->CanMoveToPos(dt->GetLeader()->GetArea(), pos)) {
//				continue;
//			}
//			if ((dt->GetTarget() == nullptr) ||
//				(dt->GetTarget()->GetPos().SqDistance2D(dt->GetLeader()->GetPos(frame)) > sqDist))
//			{
//				minSqDist = sqDist;
//				defendTask = dt;
//			}
//		}
//		if (defendTask != nullptr) {
//			defendTask->SetPosition(pos);
//			defendTask->SetWantedTarget(attacker);
//		}
//	};

	// NOTE: IsRole used below
	ReadConfig();

	for (const CCircuitDef* cdef : defenderDefs) {
		destroyedHandler[cdef->GetId()] = defenceDestroyedHandler;
	}

	const Json::Value& root = circuit->GetSetupManager()->GetConfig();
	const Json::Value& retreat = root["retreat"]["fighter"];
	const float fighterRet = retreat.get((unsigned)0, 0.5f).asFloat();
	const float retMod = retreat.get((unsigned)1, 1.0f).asFloat();
	const float commMod = root["quota"]["thr_mod"].get("comm", 1.f).asFloat();
	const float commPwrMod = root["quota"]["pwr_mod"].get("comm", 1.f).asFloat();
	float maxRadarDivCost = 0.f;
	float maxSonarDivCost = 0.f;
	CCircuitDef* commDef = circuit->GetSetupManager()->GetCommChoice();

	for (CCircuitDef& cdef : circuit->GetCircuitDefs()) {
		CCircuitDef::Id unitDefId = cdef.GetId();
		if (cdef.IsRoleComm()) {
			cdef.ModThreat(commMod);
			cdef.ModPower(commPwrMod);  // quota.pwr_mod.comm: on top of any per-unit pwr_mod
		}
		if (cdef.GetDef()->IsBuilder()) {
//			damagedHandler[unitDefId] = structDamagedHandler;
			continue;
		}
		const std::map<std::string, std::string>& customParams = cdef.GetDef()->GetCustomParams();
		auto it = customParams.find("is_drone");
		if ((it != customParams.end()) && (utils::string_to_int(it->second) == 1)) {
			continue;
		}
		if (cdef.IsMobile()) {
			createdHandler[unitDefId] = attackerCreatedHandler;
			finishedHandler[unitDefId] = attackerFinishedHandler;
			idleHandler[unitDefId] = attackerIdleHandler;
			damagedHandler[unitDefId] = attackerDamagedHandler;
			destroyedHandler[unitDefId] = attackerDestroyedHandler;

			if (cdef.GetRetreat() < 0.f) {
				cdef.SetRetreat(fighterRet);
			} else {
				cdef.SetRetreat(cdef.GetRetreat() * retMod);
			}
			cdef.SetRetreatShield(circuit->GetSetupManager()->GetRetreatShield(cdef.GetRetreatShield()));
		} else {
//			damagedHandler[unitDefId] = structDamagedHandler;
			if (cdef.IsAttacker()) {
				if (cdef.IsRoleSuper()) {
					createdHandler[unitDefId] = superCreatedHandler;
					finishedHandler[unitDefId] = superFinishedHandler;
					destroyedHandler[unitDefId] = superDestroyedHandler;
				} else if (cdef.IsAttrStock()) {
					finishedHandler[unitDefId] = defenceFinishedHandler;
				}
			}
			if (commDef->CanBuild(&cdef)) {
				float range = cdef.GetDef()->GetRadarRadius();
				float areaDivCost = M_PI * SQUARE(range) / cdef.GetCostM();
				if (maxRadarDivCost < areaDivCost) {
					maxRadarDivCost = areaDivCost;
					radarDef = &cdef;
				}
				range = cdef.GetDef()->GetSonarRadius();
				areaDivCost = M_PI * SQUARE(range) / cdef.GetCostM();
				if (maxSonarDivCost < areaDivCost) {
					maxSonarDivCost = areaDivCost;
					sonarDef = &cdef;
				}
			}
		}
	}

	if (prevent.isGeo) {
		// Our finished geothermal (a morph into the upgrade finishes again: no new tower, same point) is defended
		// as a finished mex is by its build_chain "porc", at its vent's point (CDefenceMatrix::AddGeoPoints)
		auto geoFinishedHandler = [this](CCircuitUnit* unit) {
			MakeDefence(unit->GetPos(this->circuit->GetLastFrame()));
		};
		CEconomyManager* economyMgr = circuit->GetEconomyManager();
		for (CCircuitDef& cdef : circuit->GetCircuitDefs()) {
			if (economyMgr->IsGeoDef(&cdef)) {
				finishedHandler[cdef.GetId()] = geoFinishedHandler;
			}
		}
	}

	defence = circuit->GetAllyTeam()->GetDefenceMatrix().get();
	chokeDefence = std::make_unique<CChokeDefence>(circuit);
	spotScorer = std::make_unique<CSpotScorer>(circuit);
	// choke.radar.heavy: the radar planner's long-range radar
	const std::string& heavyName = circuit->GetChokeMap()->GetConfig().radarHeavy;
	CCircuitDef* heavyDef = heavyName.empty() ? nullptr : circuit->GetCircuitDef(heavyName.c_str());
	if (!heavyName.empty() && (heavyDef == nullptr)) {
		circuit->LOG("CONFIG %s: choke.radar.heavy has unknown UnitDef '%s'",
				circuit->GetSetupManager()->GetConfigName().c_str(), heavyName.c_str());
	}
	sensorPlanner = std::make_unique<CSensorPlanner>(circuit, radarDef, heavyDef);
	creepPlanner = std::make_unique<CCreepPlanner>(circuit);
	frontline = std::make_unique<CFrontline>(circuit);
	turretPicker = std::make_unique<CTurretPicker>(circuit);
	aaPicker = std::make_unique<CAATurretPicker>(circuit);

	fightTasks.resize(static_cast<IFighterTask::FT>(IFighterTask::FightType::_SIZE_));
}

CMilitaryManager::~CMilitaryManager()
{
	for (IUnitTask* task : fightUpdates) {
		task->ClearRelease();
	}
}

float CMilitaryManager::GetMapDensity(CCircuitAI* circuit)
{
	return (circuit->GetMap()->GetWidth() / 64.f) * (circuit->GetMap()->GetHeight() / 64.f) * 0.5f
			/ std::max(circuit->GetAllyTeam()->GetSize(), 1);
}

void CMilitaryManager::ReadCurve(CCircuitAI* circuit, const Json::Value& value, const std::string& key, const char* xName,
		std::vector<std::pair<float, float>>& curve)
{
	// [[x, multiplier >= 0], ...], sorted by x; bad points are logged and skipped; missing = empty
	if (value.isNull()) {
		return;
	}
	const std::string& cfgName = circuit->GetSetupManager()->GetConfigName();
	if (!value.isArray()) {
		circuit->LOG("CONFIG %s: %s must be a list of [<%s>, <multiplier>] points", cfgName.c_str(), key.c_str(), xName);
		return;
	}
	for (const Json::Value& pt : value) {
		if (!pt.isArray() || (pt.size() < 2) || !pt[0].isNumeric() || !pt[1].isNumeric() || (pt[1].asFloat() < 0.f)) {
			circuit->LOG("CONFIG %s: %s points must be [<%s>, <multiplier >= 0>]", cfgName.c_str(), key.c_str(), xName);
			continue;
		}
		curve.push_back(std::make_pair(pt[0].asFloat(), pt[1].asFloat()));
	}
	std::sort(curve.begin(), curve.end());
}

float CMilitaryManager::ReadDensityMult(CCircuitAI* circuit, const Json::Value& value, const std::string& key)
{
	std::vector<std::pair<float, float>> curve;
	ReadCurve(circuit, value, key, "density", curve);
	if (curve.empty()) {
		return 1.f;
	}
	const float density = GetMapDensity(circuit);
	const float mult = utils::eval_curve(curve, density);
	circuit->DLOG("DENSITY: %s x%.3f (map player density %.2f)", key.c_str(), mult, density);
	return mult;
}

float CMilitaryManager::ReadDensityNum(CCircuitAI* circuit, const Json::Value& value, const std::string& key, float def)
{
	if (value.isNumeric()) {
		return value.asFloat();
	}
	std::vector<std::pair<float, float>> curve;
	ReadCurve(circuit, value, key, "density", curve);
	const float density = GetMapDensity(circuit);
	const float num = utils::eval_curve(curve, density, def);
	circuit->DLOG("DENSITY: %s = %.3f (map player density %.2f)", key.c_str(), num, density);
	return num;
}

float CMilitaryManager::ReadMapSeconds(CCircuitAI* circuit, const Json::Value& value, const std::string& key, float defSec)
{
	if (value.isNumeric()) {
		return std::max(value.asFloat(), 0.f);
	}
	std::vector<std::pair<float, float>> curve;
	ReadCurve(circuit, value, key, "map size", curve);
	const float mapSize = std::sqrt(float(CTerrainManager::GetTerrainWidth()) * CTerrainManager::GetTerrainHeight()) / 512.f;
	return utils::eval_curve(curve, mapSize, defSec);
}

void CMilitaryManager::ReadConfig()
{
	const Json::Value& root = circuit->GetSetupManager()->GetConfig();
	const std::string& cfgName = circuit->GetSetupManager()->GetConfigName();
	CCircuitDef::RoleName& roleNames = CCircuitDef::GetRoleNames();

	const Json::Value& responses = root["response"];
	const float teamSize = circuit->GetAllyTeam()->GetSize();
	const float density = GetMapDensity(circuit);  // a role's density_curve maps it to a response multiplier
	circuit->DLOG("RESPONSE: %g allies, map player density %.2f", teamSize, density);
	roleInfos.resize(roleNames.size(), {.0f});
	isResponseGates = false;
	// One response entry: response.<role> (units of that main role) or response.<unit def> (that unit alone)
	auto readResponse = [&](const std::string& key, const Json::Value& response, SRoleInfo& info) {
		info.name = key;

		if (response.isNull()) {
			info.maxPerc = 1.0f;
			info.densityMult = 1.0f;
			return;
		}

		info.maxPerc = response.get("max_percent", 1.0f).asFloat();
		if (!response["eps_step"].isNull()) {
			circuit->LOG("CONFIG %s: response.%s.eps_step is no longer read, use density_curve", cfgName.c_str(), key.c_str());
		}
		info.densityMult = ReadDensityMult(circuit, response["density_curve"], "response." + key + ".density_curve");

		// Number in [lo, hi] or the default, logged
		auto readNum = [&](const Json::Value& v, const std::string& field, float def, float lo, float hi) {
			if (v.isNull()) {
				return def;
			}
			if (!v.isNumeric()) {
				circuit->LOG("CONFIG %s: response.%s.%s must be a number, using %g", cfgName.c_str(), key.c_str(), field.c_str(), def);
				return def;
			}
			const float val = v.asFloat();
			const float clamped = utils::clamp(val, lo, hi);
			if (clamped != val) {
				circuit->LOG("CONFIG %s: response.%s.%s %g clamped to %g", cfgName.c_str(), key.c_str(), field.c_str(), val, clamped);
			}
			return clamped;
		};
		info.territoryMax = readNum(response["territory_max"], "territory_max", 1.f, 0.f, 1.f);
		const Json::Value& unlock = response["unlock_after"];
		if (!unlock.isNull()) {
			if (!unlock.isObject()) {
				circuit->LOG("CONFIG %s: response.%s.unlock_after must be an object {income, territory}, ignored", cfgName.c_str(), key.c_str());
			} else {
				info.unlockIncome = readNum(unlock["income"], "unlock_after.income", 0.f, 0.f, std::numeric_limits<float>::max());
				info.unlockTerritory = readNum(unlock["territory"], "unlock_after.territory", 0.f, 0.f, 1.f);
				// Both 0 = nothing to wait for: unlocked from the start
				info.isUnlocked = info.isAllowed = (info.unlockIncome <= 0.f) && (info.unlockTerritory <= 0.f);
			}
		}
		ReadCurve(response["income_curve"], "response." + key + ".income_curve", "income", info.incomeCurve);
		if (std::all_of(info.incomeCurve.begin(), info.incomeCurve.end(), [](const auto& pt) { return pt.second == 1.f; })) {
			info.incomeCurve.clear();  // flat 1 = no curve
		}
		if ((info.territoryMax < 1.f) || !info.isUnlocked || !info.incomeCurve.empty()) {
			isResponseGates = true;
		}

		// vs entry: a role, else a unit def, else "_army_". "own": true (every entry) or [bool, ...] (per entry, like
		// ratio) counts this AI's own units instead of the enemy's
		const Json::Value& vs = response["vs"];
		const Json::Value& ratio = response["ratio"];
		const Json::Value& importance = response["importance"];
		const Json::Value& own = response["own"];
		if (!own.isNull() && !own.isBool() && !own.isArray()) {
			circuit->LOG("CONFIG %s: response.%s.own must be true/false or [true/false, ...], ignored", cfgName.c_str(), key.c_str());
		}
		using Target = SRoleInfo::SVsInfo::Target;
		for (unsigned i = 0; i < vs.size(); ++i) {
			const std::string& name = vs[i].asString();
			Target target = Target::ROLE;
			int id = -1;
			auto it = roleNames.find(name);
			if (it != roleNames.end()) {
				id = it->second.type;
			} else if (name == "_army_") {
				target = Target::ARMY;
			} else if (CCircuitDef* vsDef = circuit->GetCircuitDef(name.c_str())) {
				target = Target::DEF;
				id = vsDef->GetId();
			} else {
				circuit->LOG("CONFIG %s: response %s vs unknown role or unit '%s'", cfgName.c_str(), key.c_str(), name.c_str());
				continue;
			}
			const Json::Value& o = own.isArray() ? own[i] : own;
			const bool isOwn = o.isBool() && o.asBool();
			info.vs.push_back({target, id, isOwn, ratio.get(i, 1.0f).asFloat(), importance.get(i, 1.0f).asFloat()});
			if (isOwn || (target != Target::ROLE)) {
				circuit->DLOG("RESPONSE: %s vs %s '%s' ratio %g importance %g", key.c_str(), isOwn ? "own" : "enemy",
						name.c_str(), info.vs.back().ratio, info.vs.back().importance);
			}
		}
	};
	for (const auto& pair : roleNames) {
		readResponse(pair.first, responses[pair.first], roleInfos[pair.second.type]);
	}
	// response.<unit def>: a role name wins over a unit def of the same name; "_..." keys are settings (_weight_)
	defInfos.clear();
	for (const std::string& key : responses.getMemberNames()) {
		if ((key.rfind("_", 0) == 0) || (roleNames.find(key) != roleNames.end())) {
			continue;
		}
		CCircuitDef* respDef = circuit->GetCircuitDef(key.c_str());
		if ((respDef == nullptr) || !respDef->IsMobile()) {
			circuit->LOG("CONFIG %s: response.%s is neither a role nor a mobile unit, ignored", cfgName.c_str(), key.c_str());
			continue;
		}
		readResponse(key, responses[key], defInfos[respDef->GetId()]);
		circuit->DLOG("RESPONSE: %s has its own response", key.c_str());
	}

	const Json::Value& artyCfg = root["artillery"];
	artillery.allyThreat = artyCfg.get("ally_threat", -1.f).asFloat();
	artillery.allyRadius = std::max(0.f, artyCfg.get("ally_radius", 500.f).asFloat());
	artillery.maxPathThreat = artyCfg.get("max_path_threat", -1.f).asFloat();
	artillery.followDist = std::max(0.f, artyCfg.get("follow_dist", 0.f).asFloat());
	artillery.isNoScout = artyCfg.get("no_scout", false).asBool();
	artillery.isShieldTargets = artyCfg.get("shield_targets", false).asBool();
	artillery.fleeMargin = artyCfg.get("artillery_flee_margin", -1.f).asFloat();
	artillery.arrival = std::max(0.f, artyCfg.get("arrival", 0.f).asFloat());

	const Json::Value& quotas = root["quota"];
	{
		// Scout and raider quotas (quota.scout / raider, *_per_mex, *_max, *_map_size) and spot scoring
		// (quota.scout_spot / raider_spot). Every raider key missing = no raider floor, old raid roaming
		auto readCount = [&](const std::string& key, float def) {
			const Json::Value& v = quotas[key];
			if (v.isNull()) {
				return def;
			}
			if (!v.isNumeric() || (v.asFloat() < 0.f)) {
				circuit->LOG("CONFIG %s: quota.%s must be a number >= 0, using %g", cfgName.c_str(), key.c_str(), def);
				return def;
			}
			return v.asFloat();
		};
		using MapCurve = std::vector<std::pair<float, float>>;
		auto readMapCurve = [&](const std::string& key, MapCurve& curve, const MapCurve& def) {
			curve.clear();
			const Json::Value& qmap = quotas[key];
			if (qmap.isNull()) {
				curve = def;
				return;
			}
			ReadCurve(qmap, "quota." + key, "map size", curve);
		};
		auto readQuota = [&](const std::string& name, SUnitQuota& q, float defMin, float defPerMex, float defMax,
				const MapCurve& defCurve) {
			q.min = static_cast<unsigned int>(readCount(name, defMin));
			q.perMex = readCount(name + "_per_mex", defPerMex);
			q.max = static_cast<unsigned int>(readCount(name + "_max", defMax));
			readMapCurve(name + "_map_size", q.mapCurve, defCurve);
		};
		readQuota("scout", scoutQuota, 3.f, 1.f, 12.f, {{8.f, 1.f}, {20.f, 4.f}});
		readQuota("raider", raiderQuota, 0.f, 0.f, 0.f, scoutQuota.mapCurve);  // missing curve = the scout one
		scoutShare = readCount("scout_share", 0.f);
		if (scoutShare > 1.f) {
			circuit->LOG("CONFIG %s: quota.scout_share must be 0..1, using 1", cfgName.c_str());
			scoutShare = 1.f;
		}
		if ((scoutShare >= 1.f) && (scoutQuota.max == 0)) {
			// Every such raider would scout, so the raider floor would never fill and factories would build raiders forever
			circuit->LOG("CONFIG %s: quota.scout_share 1 needs a scout_max, using 0.9", cfgName.c_str());
			scoutShare = 0.9f;
		}

		// Returns whether the object was given
		auto readSpot = [&](const std::string& name, SSpotCfg& cfg) {
			const Json::Value& qspot = quotas[name];
			const bool isObject = qspot.isObject();
			if (!qspot.isNull() && !isObject) {
				circuit->LOG("CONFIG %s: quota.%s must be an object, ignored", cfgName.c_str(), name.c_str());
			}
			auto get = [&](const char* key, float def) {
				const Json::Value& v = isObject ? qspot[key] : Json::Value::nullSingleton();
				if (v.isNull()) {
					return def;
				}
				if (!v.isNumeric()) {
					circuit->LOG("CONFIG %s: quota.%s.%s must be a number, using %g", cfgName.c_str(), name.c_str(), key, def);
					return def;
				}
				return v.asFloat();
			};
			cfg.enemy = get("enemy", 1.f);
			cfg.stale = get("stale", 1.f);
			cfg.travel = get("travel", 0.5f);
			cfg.staleTime = get("stale_time", 90.f) * FRAMES_PER_SEC;
			cfg.claimTime = get("claim_time", 20.f) * FRAMES_PER_SEC;
			cfg.rangeMult = get("static_range_mult", 1.f);
			cfg.homeRatio = get("home_ratio", 0.5f);
			cfg.mex = std::max(get("mex", 0.f), 0.f);
			cfg.arrival = std::max(get("arrival", 0.f), 0.f);
			cfg.zone = std::max(get("enemy_zone", 0.f), 0.f);
			return isObject;
		};
		readSpot("scout_spot", scoutSpot);
		isRaiderSpot = readSpot("raider_spot", raiderSpot);
	}
	const Json::Value& qraid = quotas["raid"];
	raid.min = ReadDensityNum(circuit, qraid.get((unsigned)0, 3.f), "quota.raid[0]", 3.f);
	raid.avg = qraid.get((unsigned)1, 5.f).asFloat();
	minAttackers = quotas.get("attack", 8.f).asFloat();
	const Json::Value& qfleeShare = quotas.get("raid_flee_share", 0.5f);
	if (!qfleeShare.isNumeric()) {
		circuit->LOG("CONFIG %s: quota.raid_flee_share must be a number 0..1, using 0.5", cfgName.c_str());
	}
	raidFleeShare = utils::clamp(qfleeShare.isNumeric() ? qfleeShare.asFloat() : 0.5f, 0.f, 1.f);
	// Attack group numbers: a missing key uses the default, a non-number logs and uses it, others are clamped
	auto readAttackNum = [&](const char* key, float def, float lo, float hi) {
		const Json::Value& v = quotas.get(key, def);
		if (v.isNumeric()) {
			return utils::clamp(v.asFloat(), lo, hi);
		}
		if (hi < std::numeric_limits<float>::max()) {
			circuit->LOG("CONFIG %s: quota.%s must be a number %g..%g, using %g", cfgName.c_str(), key, lo, hi, def);
		} else {
			circuit->LOG("CONFIG %s: quota.%s must be a number >= %g, using %g", cfgName.c_str(), key, lo, def);
		}
		return def;
	};
	const float noMax = std::numeric_limits<float>::max();
	attackFleeShare = readAttackNum("attack_flee_share", 0.5f, 0.f, 1.f);
	// Seconds an engaged group re-spots before it flees, while its target still passes; 0 = off (flee at once)
	attackFleeGrace = static_cast<int>(readAttackNum("attack_flee_grace", 2.f, 0.f, 10.f) * FRAMES_PER_SEC);
	raidFleeGrace = static_cast<int>(readAttackNum("raid_flee_grace", 2.f, 0.f, 10.f) * FRAMES_PER_SEC);
	{
		// [<flee>, <resume>]: shares of full shield charge, flee <= resume < 1 (at 1 it would never resume); [0, x] = off
		const Json::Value& q = quotas["attack_shield_flee"];
		const bool isOk = q.isNull() || (q.isArray() && (q.size() == 2) && q[0u].isNumeric() && q[1u].isNumeric()
				&& (q[0u].asFloat() >= 0.f) && (q[0u].asFloat() <= q[1u].asFloat()) && (q[1u].asFloat() < 1.f));
		if (!isOk) {
			circuit->LOG("CONFIG %s: quota.attack_shield_flee must be [<flee 0..1>, <resume flee..below 1>], using [0.25, 0.5]", cfgName.c_str());
		}
		attackShieldFlee = (isOk && !q.isNull()) ? std::make_pair(q[0u].asFloat(), q[1u].asFloat())
				: std::make_pair(0.25f, 0.5f);
	}
	{
		const Json::Value& q = quotas["danger_margin"];
		const bool isOk = q.isNull() || (q.isArray() && (q.size() == 2) && q[0u].isNumeric() && q[1u].isNumeric()
				&& (q[0u].asFloat() > 0.f) && (q[0u].asFloat() <= 1.f) && (q[1u].asFloat() >= 1.f));
		if (!isOk) {
			circuit->LOG("CONFIG %s: quota.danger_margin must be [<share 0..1>, <cost x >= 1>], using [0.75, 3]", cfgName.c_str());
		}
		dangerMargin = (isOk && !q.isNull()) ? q[0u].asFloat() : 0.75f;
		dangerMarginMod = (isOk && !q.isNull()) ? q[1u].asFloat() : 3.f;
	}
	attackKeepThreat = readAttackNum("attack_keep_threat", 1.34f, 1.f, noMax);  // below 1 = off
	const Json::Value& qraidFactor = quotas.get("raid_attack_factor", true);
	if (!qraidFactor.isBool()) {
		circuit->LOG("CONFIG %s: quota.raid_attack_factor must be true or false, using true", cfgName.c_str());
	}
	isRaidAttackFactor = qraidFactor.isBool() ? qraidFactor.asBool() : true;
	const Json::Value& qscoutRaid = quotas.get("scout_to_raid", false);
	if (!qscoutRaid.isBool()) {
		circuit->LOG("CONFIG %s: quota.scout_to_raid must be true or false, it is off", cfgName.c_str());
	}
	isScoutToRaid = qscoutRaid.isBool() && qscoutRaid.asBool();
	const Json::Value& qfleeMex = quotas.get("flee_to_mex", false);
	if (!qfleeMex.isBool()) {
		circuit->LOG("CONFIG %s: quota.flee_to_mex must be true or false, it is off", cfgName.c_str());
	}
	isFleeToMex = qfleeMex.isBool() && qfleeMex.asBool();
	auto readRaiderRule = [&](const char* key) {
		const Json::Value& value = quotas.get(key, false);
		if (!value.isBool()) {
			circuit->LOG("CONFIG %s: quota.%s must be true or false, it is off", cfgName.c_str(), key);
			return false;
		}
		if (value.asBool() && circuit->GetSetupManager()->IsChickenGame()) {
			// nearly every chicken is a raider: the rule would keep raid groups off them
			circuit->DLOG("CONFIG %s: quota.%s off in a chicken game", cfgName.c_str(), key);
			return false;
		}
		return value.asBool();
	};
	isRaidHomeRaiders = readRaiderRule("raid_home_raiders");
	isRaidSkipHomeRaiders = readRaiderRule("raid_skip_home_raiders");
	raidClearWay = readAttackNum("raid_clear_way", 0.f, 0.f, 2000.f);
	raidTurretFirst = (int)(readAttackNum("raid_turret_first", 0.f, 0.f, 30.f) * FRAMES_PER_SEC);
	raidRouteRange = readAttackNum("raid_route_range", 0.f, 0.f, 20000.f);
	if ((raidClearWay > 0.f) && circuit->GetSetupManager()->IsChickenGame()) {
		raidClearWay = 0.f;  // as the raider rules it is an exception to: off
		circuit->DLOG("CONFIG %s: quota.raid_clear_way off in a chicken game", cfgName.c_str());
	}
	if ((raidRouteRange > 0.f) && circuit->GetSetupManager()->IsChickenGame()) {
		raidRouteRange = 0.f;  // no mexes to roam to: the roosts, wherever they are, are the raid's goals
		circuit->DLOG("CONFIG %s: quota.raid_route_range off in a chicken game", cfgName.c_str());
	}
	{
		// quota.group_count_power is read by the threat map (CThreatMap::GetCountPower), clamped. Allied AIs share
		// that map: the ally that built it first decides the value for all
		const float countPower = circuit->GetThreatMap()->GetCountPower();
		const Json::Value& qcount = quotas["group_count_power"];
		if (qcount.isNumeric() && (qcount.asFloat() != countPower)) {
			circuit->LOG("CONFIG %s: quota.group_count_power %g: using %g (0..%g; allied AIs share the first one's)",
					cfgName.c_str(), qcount.asFloat(), countPower, CThreatMap::MAX_COUNT_POWER);
		}
	}
	countAoe = readAttackNum("group_count_aoe", 64.f, 0.f, noMax);  // 0 = off
	if (countAoe > 0.f) {  // for tuning: the mobile types that count as area damage
		std::string names;
		for (CCircuitDef& cdef : circuit->GetCircuitDefs()) {
			if (cdef.IsMobile() && IsAreaDamage(&cdef)) {
				names += names.empty() ? "" : ", ";
				names += cdef.GetDef()->GetName();
			}
		}
		circuit->LOG("CONFIG %s: quota.group_count_aoe %g: area damage: %s", cfgName.c_str(), countAoe,
				names.empty() ? "none" : names.c_str());
	}
	attackOwnGroundFrame = static_cast<int>(readAttackNum("attack_own_ground_time", 270.f, 0.f, 3600.f) * FRAMES_PER_SEC);  // 0 = off
	attackFloorHold = readAttackNum("attack_floor_hold", 0.75f, 0.f, 1.f);  // 1 = no hysteresis
	{
		const Json::Value& q = quotas["attack_threat_floor"];
		const bool isOk = q.isNull() || (q.isArray() && (q.size() == 2) && q[0u].isNumeric() && q[1u].isNumeric()
				&& (q[0u].asFloat() >= 0.f) && (q[1u].asFloat() >= q[0u].asFloat()));
		if (!isOk) {
			circuit->LOG("CONFIG %s: quota.attack_threat_floor must be [<on >= 0>, <off >= on>], using [0.66, 0.8]", cfgName.c_str());
		}
		attackThreatFloor = (isOk && !q.isNull()) ? SThreatFloor{q[0u].asFloat(), q[1u].asFloat()} : SThreatFloor{0.66f, 0.8f};
	}
	enemyHalfLife = readAttackNum("enemy_half_life", 180.f, 0.f, 3600.f) * FRAMES_PER_SEC;  // 0 = no fading
	{
		const Json::Value& qcont = quotas["contested"];
		if (!qcont.isNull() && !qcont.isObject()) {
			circuit->LOG("CONFIG %s: quota.contested must be an object, using defaults", cfgName.c_str());
		}
		const Json::Value& qc = qcont.isObject() ? qcont : Json::Value::nullSingleton();
		auto num = [&](const char* key, float def, float lo) {
			const Json::Value& v = qc.get(key, def);
			if (!v.isNumeric() || (v.asFloat() < lo)) {
				circuit->LOG("CONFIG %s: quota.contested.%s must be a number >= %g, using %g", cfgName.c_str(), key, lo, def);
				return def;
			}
			return v.asFloat();
		};
		contested.bonus = num("bonus", 2.f, 1.f);
		contested.maxAge = static_cast<int>(num("age", 60.f, 1.f) * FRAMES_PER_SEC);
		contested.range = num("range", 300.f, 0.f);
		circuit->GetMetalManager()->SetWallThreat(std::max(num("wall", THREAT_MIN, 0.f), THREAT_MIN));
	}
	attackPathIgnoreThreat = readAttackNum("attack_path_ignore_threat", 0.25f, 0.f, 1.f);
	// 0 = off. At most 0.75: each group counts a neighbour's whole strength, so two groups facing separate threats
	// could commit to (1 + this) x their joint strength; at 1 cover would leave no margin
	allyCover = std::make_unique<CAllyCover>(circuit, readAttackNum("attack_ally_cover", 0.f, 0.f, 0.75f));
	{
		// quota.attack_balance: {ratio, horizon_sec, log_only}. Missing (or not an object): off; a missing key uses
		// its default, a non-number logs and uses it, others are clamped (as readAttackNum)
		const Json::Value& q = quotas["attack_balance"];
		if (!q.isNull() && !q.isObject()) {
			circuit->LOG("CONFIG %s: quota.attack_balance must be an object, it is off", cfgName.c_str());
		}
		CAttackBalance::SConfig cfg;  // off
		if (q.isObject()) {
			auto num = [&](const char* key, float def, float lo, float hi) {
				return ReadQuotaNum(circuit, cfgName, "attack_balance", q, key, def, lo, hi);
			};
			cfg.ratio = num("ratio", 1.2f, 0.f, 10.f);  // 0 = off
			cfg.horizon = num("horizon_sec", 10.f, 1.f, 60.f);
			cfg.isLogOnly = ReadQuotaFlag(circuit, cfgName, "attack_balance", q, "log_only", true);
		}
		attackBalance = std::make_unique<CAttackBalance>(circuit, cfg);
		lossLog = std::make_unique<CLossLog>(circuit, cfg);
	}
	{
		// quota.protect: {enable, zone, keep_sec, respond_sec, go_ratio} (CProtect). Missing (or not an object): off; a
		// missing key uses its default, a non-number logs and uses it, others are clamped (as attack_balance)
		const Json::Value& q = quotas["protect"];
		if (!q.isNull() && !q.isObject()) {
			circuit->LOG("CONFIG %s: quota.protect must be an object, it is off", cfgName.c_str());
		}
		CProtect::SConfig cfg;  // off
		if (q.isObject()) {
			auto num = [&](const char* key, float def, float lo, float hi) {
				return ReadQuotaNum(circuit, cfgName, "protect", q, key, def, lo, hi);
			};
			const Json::Value& qen = q["enable"];
			if (!qen.isNull() && !qen.isBool()) {
				circuit->LOG("CONFIG %s: quota.protect.enable must be true or false, it is off", cfgName.c_str());
			}
			cfg.isEnabled = qen.isBool() && qen.asBool();
			cfg.zone = num("zone", 1200.f, 200.f, 4000.f);
			cfg.keepFrames = static_cast<int>(num("keep_sec", 12.f, 1.f, 120.f) * FRAMES_PER_SEC);
			cfg.respondSec = num("respond_sec", 12.f, 1.f, 120.f);
			cfg.goRatio = num("go_ratio", 1.f, 0.1f, 10.f);
		}
		protect = std::make_unique<CProtect>(circuit, cfg);
	}
	{
		// quota.set_piece: {enable, log_only, label, chat, min_threat, scouts, arty, reach, comm_reach, start_ratio,
		// away_start_ratio, abandon_ratio, enough_ratio, gather_sec, stall_sec, pass_share, held_sec, cooldown_sec}
		// (CSetPiece). Keys as quota.protect's; a flag that isn't true or false logs and uses its default
		const Json::Value& q = quotas["set_piece"];
		if (!q.isNull() && !q.isObject()) {
			circuit->LOG("CONFIG %s: quota.set_piece must be an object, it is off", cfgName.c_str());
		}
		CSetPiece::SConfig cfg;  // off
		if (q.isObject()) {
			auto num = [&](const char* key, float def, float lo, float hi) {
				return ReadQuotaNum(circuit, cfgName, "set_piece", q, key, def, lo, hi);
			};
			auto flag = [&](const char* key, bool def) {
				return ReadQuotaFlag(circuit, cfgName, "set_piece", q, key, def);
			};
			cfg.isEnabled = flag("enable", false);
			cfg.isLogOnly = flag("log_only", false);
			cfg.isLabel = flag("label", true) && circuit->IsDebugLog();  // debug_log false: off
			cfg.isChat = flag("chat", true) && circuit->IsDebugLog();
			// min_threat: a number, or a curve by game time ([[game second, T 0..10000], ...]; none valid: 30)
			const Json::Value& minThreat = q["min_threat"];
			if (minThreat.isArray()) {
				cfg.minThreat.clear();
				ReadCurve(circuit, minThreat, "quota.set_piece.min_threat", "game second", cfg.minThreat);
				for (auto& pt : cfg.minThreat) {
					pt.second = std::min(pt.second, 10000.f);
				}
				if (cfg.minThreat.empty()) {
					circuit->LOG("CONFIG %s: quota.set_piece.min_threat has no valid point, using 30", cfgName.c_str());
					cfg.minThreat = {{0.f, 30.f}};
				}
			} else {
				cfg.minThreat = {{0.f, num("min_threat", 30.f, 0.f, 10000.f)}};
			}
			cfg.isScouts = flag("scouts", true);
			cfg.isArty = flag("arty", true);
			cfg.reach = num("reach", 3000.f, 500.f, 10000.f);
			cfg.commReach = num("comm_reach", 1000.f, 0.f, 5000.f);
			cfg.startRatio = num("start_ratio", 1.1f, 0.5f, 5.f);
			cfg.awayRatio = num("away_start_ratio", 1.5f, 0.5f, 5.f);
			cfg.abandonRatio = std::min(num("abandon_ratio", 0.75f, 0.f, 5.f), cfg.startRatio);  // or it ends as it starts
			const float enough = num("enough_ratio", 0.f, 0.f, 10.f);  // 0: off, else 1 at least (under it can't start)
			cfg.enoughRatio = (enough > 0.f) ? std::max(enough, 1.f) : 0.f;
			cfg.gatherSec = num("gather_sec", 45.f, 5.f, 300.f);
			cfg.stallFrames = static_cast<int>(num("stall_sec", 15.f, 1.f, 120.f) * FRAMES_PER_SEC);
			cfg.passShare = num("pass_share", 0.25f, 0.f, 10.f);
			cfg.heldFrames = static_cast<int>(num("held_sec", 60.f, 0.f, 600.f) * FRAMES_PER_SEC);
			cfg.cooldownFrames = static_cast<int>(num("cooldown_sec", 30.f, 0.f, 600.f) * FRAMES_PER_SEC);
		}
		setPiece = std::make_unique<CSetPiece>(circuit, cfg);
	}
	{
		// quota.fire_band: {on, margin_sec, outranged} (IFighterTask::GetFireBand). Missing (or not an object): off; keys as
		// quota.set_piece's
		const SQuota q(circuit, cfgName, quotas, "fire_band");
		fireBandCfg.isOn = q.Flag("on", false);
		fireBandCfg.marginSec = q.Num("margin_sec", 1.f, 0.f, 5.f);
		fireBandCfg.outranged = q.Num("outranged", 0.7f, 0.3f, 0.9f);
	}
	{
		// quota.strategy: {enable, log_only, ally_share, label, interval_sec, cap, horizon_sec, delay_sec, peak_radius,
		// choke_bonus, cover_weight, strike_weight, switch_margin, min_commit_sec, travel_add_sec, max_peaks} (CStrategy).
		// Keys as quota.set_piece's. It judges with attack_balance's lines, so it stays off while the balance is off
		const Json::Value& q = quotas["strategy"];
		if (!q.isNull() && !q.isObject()) {
			circuit->LOG("CONFIG %s: quota.strategy must be an object, it is off", cfgName.c_str());
		}
		CStrategy::SConfig cfg;  // off
		if (q.isObject()) {
			auto num = [&](const char* key, float def, float lo, float hi) {
				return ReadQuotaNum(circuit, cfgName, "strategy", q, key, def, lo, hi);
			};
			auto flag = [&](const char* key, bool def) {
				return ReadQuotaFlag(circuit, cfgName, "strategy", q, key, def);
			};
			cfg.isEnabled = flag("enable", false);
			cfg.isLogOnly = flag("log_only", true);
			cfg.isAllyShare = flag("ally_share", true);
			cfg.isLabel = flag("label", true);
			cfg.intervalFrames = static_cast<int>(num("interval_sec", 2.f, 1.f, 30.f) * FRAMES_PER_SEC);
			cfg.cap = num("cap", 1000.f, 0.f, 10000.f);  // 0: uncapped
			cfg.horizon = num("horizon_sec", 30.f, 5.f, 120.f);
			cfg.delay = num("delay_sec", 5.f, 0.f, 60.f);
			cfg.peakRadius = num("peak_radius", 400.f, 128.f, 2000.f);
			cfg.chokeBonus = num("choke_bonus", 0.5f, 0.f, 5.f);
			const Json::Value& curve = q["cover_weight"];
			if (!curve.isNull()) {
				std::vector<std::pair<float, float>> points;
				ReadCurve(curve, "quota.strategy.cover_weight", "army ratio", points);
				if (!points.empty()) {
					cfg.coverCurve = points;
				}
			}
			const Json::Value& strike = q["strike_weight"];  // a number, or a curve on the army ratio
			if (strike.isNumeric()) {
				cfg.strikeCurve = {{1.f, num("strike_weight", 8.f, 0.f, 20.f)}};
			} else {
				std::vector<std::pair<float, float>> points;
				ReadCurve(strike, "quota.strategy.strike_weight", "our army / the enemy's", points);
				if (!points.empty()) {
					cfg.strikeCurve = points;
				}
			}
			cfg.switchMargin = num("switch_margin", 1.25f, 1.f, 5.f);
			cfg.minCommitFrames = static_cast<int>(num("min_commit_sec", 10.f, 0.f, 120.f) * FRAMES_PER_SEC);
			cfg.travelAdd = num("travel_add_sec", 10.f, 0.f, 120.f);
			cfg.maxPeaks = static_cast<int>(num("max_peaks", 24.f, 1.f, 200.f));
			if (cfg.isEnabled && !attackBalance->IsOn()) {
				circuit->LOG("CONFIG %s: quota.strategy needs quota.attack_balance (its lines), it is off", cfgName.c_str());
				cfg.isEnabled = false;
			}
		}
		// quota.arrival_map: {on, look_sec, route_cost} and quota.attack_window: {on, delay_sec, full_sec, weight}
		// (CArrivalMap). Missing (or not an object): off
		const SQuota qa(circuit, cfgName, quotas, "arrival_map");
		CArrivalMap::SConfig& arrivalCfg = cfg.arrival;
		arrivalCfg.isOn = qa.Flag("on", false);
		arrivalCfg.look = qa.Num("look_sec", 10.f, 5.f, 60.f);
		arrivalCfg.routeCost = qa.Num("route_cost", 1.f, 0.f, 20.f);
		arrivalCfg.isRaidEscape = qa.Flag("raid_escape", false);
		arrivalCfg.isRaiders = arrivalCfg.isRaidEscape || (raiderSpot.arrival > 0.f);
		arrivalCfg.isScouts = scoutSpot.arrival > 0.f;
		arrivalCfg.isRearEscape = qa.Flag("rear_escape", false);
		arrivalCfg.isCommEscape = qa.Flag("comm_escape", false);
		arrivalCfg.commJobs = qa.Num("comm_jobs", 0.f, 0.f, 1.f);
		arrivalCfg.isComms = arrivalCfg.isCommEscape || (arrivalCfg.commJobs > 0.f);
		arrivalCfg.isArty = arrivalCfg.isRearEscape || (artillery.arrival > 0.f);
		const SQuota qw(circuit, cfgName, quotas, "attack_window");
		windowCfg.isOn = qw.Flag("on", false);
		windowCfg.delay = qw.Num("delay_sec", 2.f, 0.f, 30.f);
		windowCfg.fullSec = qw.Num("full_sec", 8.f, 0.f, 45.f);
		windowCfg.weight = qw.Num("weight", 0.8f, 0.f, 5.f);
		if (arrivalCfg.isOn && !cfg.isEnabled) {
			circuit->LOG("CONFIG %s: quota.arrival_map needs quota.strategy (its route maps), it is off", cfgName.c_str());
			arrivalCfg.isOn = false;
		}
		if (windowCfg.isOn && !arrivalCfg.isOn) {
			circuit->LOG("CONFIG %s: quota.attack_window needs quota.arrival_map, it is off", cfgName.c_str());
			windowCfg.isOn = false;
		}
		if (windowCfg.isOn && (windowCfg.fullSec > arrivalCfg.look)) {
			circuit->LOG("CONFIG %s: quota.attack_window.full_sec can't be over quota.arrival_map.look_sec, it is %.0f",
					cfgName.c_str(), arrivalCfg.look);
			windowCfg.fullSec = arrivalCfg.look;
		}
		cfg.arrivalDelay = windowCfg.delay;
		strategy = std::make_unique<CStrategy>(circuit, cfg);
	}
	{
		// quota.raid_defence (CRaidDefence): see behaviour.json. Missing (or not an object): off; keys as quota.protect's
		const Json::Value& q = quotas["raid_defence"];
		if (!q.isNull() && !q.isObject()) {
			circuit->LOG("CONFIG %s: quota.raid_defence must be an object, it is off", cfgName.c_str());
		}
		CRaidDefence::SConfig cfg;  // off
		if (q.isObject()) {
			auto num = [&](const char* key, float def, float lo, float hi) {
				return ReadQuotaNum(circuit, cfgName, "raid_defence", q, key, def, lo, hi);
			};
			// Role lists (names as guard.roles); missing: raider; none known: the default
			auto roles = [&](const char* key, CCircuitDef::RoleM def) {
				const Json::Value& v = q[key];
				if (v.isNull()) {
					return def;
				}
				CCircuitDef::RoleM mask = 0;
				for (const Json::Value& r : v) {
					auto it = roleNames.find(r.asString());
					if (it == roleNames.end()) {
						circuit->LOG("CONFIG %s: quota.raid_defence.%s has unknown role '%s'", cfgName.c_str(), key,
								r.asString().c_str());
						continue;
					}
					mask |= CCircuitDef::GetMask(it->second.type);
				}
				return (mask != 0) ? mask : def;
			};
			auto flag = [&](const char* key) {  // missing: false
				const Json::Value& v = q[key];
				if (!v.isNull() && !v.isBool()) {
					circuit->LOG("CONFIG %s: quota.raid_defence.%s must be true or false, it is off", cfgName.c_str(), key);
				}
				return v.isBool() && v.asBool();
			};
			auto frames = [&](const char* key, int def, float lo, float hi) {  // seconds in the config
				return int(num(key, float(def) / FRAMES_PER_SEC, lo, hi) * FRAMES_PER_SEC);
			};
			cfg.isEnabled = flag("enable");
			// min_density: off on a map more crowded than this (map player density, as density_curve's); 0: never
			const float minDensity = num("min_density", 0.f, 0.f, 100000.f);
			if (cfg.isEnabled && (density < minDensity)) {
				cfg.isEnabled = false;
				circuit->DLOG("RAIDDEF off: map player density %.2f under min_density %.2f", density, minDensity);
			}
			cfg.isRaidFactor = flag("raid_factor");
			cfg.isInterposeFirst = flag("interpose_first");
			cfg.isMoveAtOnce = flag("move_at_once");
			cfg.roleMask = roles("roles", CCircuitDef::RoleMask::RAIDER);
			cfg.enemyRoleMask = roles("enemy_roles", CCircuitDef::RoleMask::RAIDER);
			const std::string blipAs = q.get("blip_as", "shieldraid").asString();
			cfg.blipDef = blipAs.empty() ? nullptr : circuit->GetCircuitDef(blipAs.c_str());
			if (!blipAs.empty() && (cfg.blipDef == nullptr)) {
				circuit->LOG("CONFIG %s: quota.raid_defence.blip_as has unknown unit '%s', it is off", cfgName.c_str(),
						blipAs.c_str());
			}
			cfg.blipSpeed = num("blip_speed", cfg.blipSpeed, 0.f, 1000.f);
			cfg.mexShare = num("mex_share", cfg.mexShare, 0.f, 1.f);
			cfg.maxFrames = frames("max_sec", cfg.maxFrames, 0.f, 7200.f);
			cfg.margin = num("margin", cfg.margin, 0.5f, 5.f);
			cfg.maxShare = num("max_share", cfg.maxShare, 0.f, 1.f);
			cfg.minShare = utils::clamp(ReadDensityNum(circuit, q["min_share"], "raid_defence.min_share", cfg.minShare), 0.f, 1.f);
			cfg.riotCut = num("riot_cut", cfg.riotCut, 0.f, 1.f);
			cfg.riotCalmFrames = frames("riot_release_sec", cfg.riotCalmFrames, 0.f, 600.f);
			cfg.riotCalmRaiders = num("riot_release_raiders", cfg.riotCalmRaiders, 0.f, 50.f);
			cfg.riotKeep = int(num("riot_keep", float(cfg.riotKeep), 0.f, 20.f));
			cfg.cofAttack = num("cof_attack", cfg.cofAttack, 0.1f, 10.f);
			cfg.cofFight = std::min(num("cof_fight", cfg.cofFight, 0.1f, 10.f), cfg.cofAttack);
			cfg.cofIdeal = std::max(num("cof_ideal", cfg.cofIdeal, 0.1f, 10.f), cfg.cofAttack);
			cfg.holdFrames = frames("posture_hold_sec", cfg.holdFrames, 0.f, 60.f);
			cfg.convergeCoolFrames = frames("converge_cooldown_sec", cfg.convergeCoolFrames, 0.f, 60.f);
			cfg.anchorLeash = num("anchor_leash", cfg.anchorLeash, 0.f, 3000.f);
			cfg.anchorMoveDist = num("anchor_move_dist", cfg.anchorMoveDist, 0.f, 1000.f);
			cfg.repathDist = num("repath_dist", cfg.repathDist, 0.f, 1000.f);
			cfg.mergeDist = num("merge_dist", cfg.mergeDist, 0.f, 3000.f);
			cfg.mergeCountDist = num("merge_count_dist", cfg.mergeCountDist, 0.f, 3000.f);
			cfg.riotLeash = num("riot_leash", cfg.riotLeash, 0.f, 2.f);
			cfg.isRiotMelee = flag("riot_melee");
			cfg.isRiotFree = flag("riot_ignore_raiders");
			cfg.isPicketShortfall = flag("picket_shortfall");
			cfg.concentration = num("concentration", cfg.concentration, 0.f, 1.f);
			cfg.rebalanceShare = num("rebalance_share", cfg.rebalanceShare, 0.f, 1.f);
			cfg.lostShare = num("lost_share", cfg.lostShare, 0.f, 1.f);
			cfg.dwellShare = num("dwell_share", cfg.dwellShare, 0.f, 2.f);
			cfg.isConvergeGuards = flag("converge_guards");
			cfg.riotSpreadDist = num("riot_spread_dist", cfg.riotSpreadDist, 0.f, 3000.f);
			cfg.riotStaySec = num("riot_stay_sec", cfg.riotStaySec, 0.f, 600.f);
			cfg.isRiotBmax = flag("riot_bmax");
			cfg.watchDist = num("watch_dist", cfg.watchDist, 0.f, 5000.f);
			cfg.horizonSec = num("horizon_sec", cfg.horizonSec, 1.f, 120.f);
			cfg.leadSec = num("lead_sec", cfg.leadSec, 0.f, 30.f);
			cfg.leadFullSec = num("lead_full_sec", cfg.leadFullSec, 0.f, 60.f);
			cfg.leadNoneSec = num("lead_none_sec", cfg.leadNoneSec, 0.f, 60.f);
			cfg.interposeNearSec = num("interpose_near_sec", cfg.interposeNearSec, 0.f, 60.f);
			cfg.interposeFarSec = num("interpose_far_sec", cfg.interposeFarSec, 0.f, 60.f);
			cfg.buildSec = num("strongpoint_build_sec", cfg.buildSec, 0.f, 600.f);
			cfg.fortifyShare = num("fortify_share", cfg.fortifyShare, 0.f, 2.f);
			cfg.fortifyMax = int(num("fortify_max", float(cfg.fortifyMax), 0.f, 20.f));
			cfg.maxSites = size_t(num("max_sites", float(cfg.maxSites), 1.f, 20.f));
			cfg.siteMergeDist = num("site_merge_dist", cfg.siteMergeDist, 0.f, 3000.f);
			cfg.builderJoinDist = num("builder_join_dist", cfg.builderJoinDist, 0.f, 3000.f);
			cfg.siegeMin = num("siege_min", cfg.siegeMin, 0.f, 50.f);
			cfg.siegeHoldFrames = frames("siege_hold_sec", cfg.siegeHoldFrames, 0.f, 120.f);
			cfg.siegePrevent = num("siege_prevent", cfg.siegePrevent, 0.f, 10.f);
			cfg.siegePreventFrames = frames("siege_prevent_sec", cfg.siegePreventFrames, 0.f, 600.f);
			cfg.siegeZeroDist = num("siege_zero_dist", cfg.siegeZeroDist, 0.f, 5000.f);
			cfg.siegeLostFrames = frames("siege_lost_sec", cfg.siegeLostFrames, 0.f, 600.f);
		}
		raidDefence = std::make_unique<CRaidDefence>(circuit, cfg);
	}
	{
		// quota.flee_reach: missing = off
		CFleeReach::SConfig cfg;
		const Json::Value& q = quotas["flee_reach"];
		if (!q.isNull() && !q.isObject()) {
			circuit->LOG("CONFIG %s: quota.flee_reach must be an object, off", cfgName.c_str());
		} else if (q.isObject()) {
			const Json::Value& qmode = q.get("mode", "on");
			const std::string mode = qmode.isString() ? qmode.asString() : "";
			cfg.mode = (mode == "on") ? CFleeReach::Mode::ON : (mode == "log") ? CFleeReach::Mode::LOG
					: CFleeReach::Mode::OFF;
			if ((mode != "on") && (mode != "log") && (mode != "off")) {
				circuit->LOG("CONFIG %s: quota.flee_reach.mode must be \"on\", \"log\" or \"off\", off", cfgName.c_str());
			}
			const Json::Value& qtasks = q["tasks"];
			if (!qtasks.isNull()) {
				cfg.isRaid = cfg.isRaidDefend = cfg.isCluster = false;
				if (!qtasks.isArray()) {
					circuit->LOG("CONFIG %s: quota.flee_reach.tasks must be a list of \"raid\", \"raid_defend\", \"cluster\"",
							cfgName.c_str());
				}
				for (const Json::Value& t : qtasks) {
					const std::string name = t.isString() ? t.asString() : "";
					if (name == "raid") {
						cfg.isRaid = true;
					} else if (name == "raid_defend") {
						cfg.isRaidDefend = true;
					} else if (name == "cluster") {
						cfg.isCluster = true;
					} else {
						circuit->LOG("CONFIG %s: quota.flee_reach.tasks has an unknown task '%s', ignored", cfgName.c_str(),
								name.c_str());
					}
				}
			}
			auto num = [&](const char* key, float def, float lo, float hi) {
				return ReadQuotaNum(circuit, cfgName, "flee_reach", q, key, def, lo, hi);
			};
			auto flag = [&](const char* key, bool def) {
				return ReadQuotaFlag(circuit, cfgName, "flee_reach", q, key, def);
			};
			cfg.catchRatio = num("catch_ratio", cfg.catchRatio, 0.1f, 1.f);
			cfg.pollFrames = (int)num("poll_frames", (float)cfg.pollFrames, 1.f, 30.f);
			cfg.grantSec = num("grant_sec", cfg.grantSec, 0.f, 5.f);
			cfg.coneSec = num("cone_sec", cfg.coneSec, 0.5f, 10.f);
			cfg.coneMinDeg = num("cone_min_deg", cfg.coneMinDeg, 0.f, 180.f);
			cfg.isTerrainSearch = flag("terrain_search", cfg.isTerrainSearch);
			cfg.isTurnCredit = flag("turn_credit", cfg.isTurnCredit);
			cfg.isSoftFlee = flag("soft_flee", cfg.isSoftFlee);
			cfg.isPathAhead = flag("path_ahead", cfg.isPathAhead);
			cfg.scoutWarnSec = num("scout_warn_sec", cfg.scoutWarnSec, 0.f, 10.f);
			const Json::Value& qnever = q["never"];
			if (!qnever.isNull()) {
				if (!qnever.isArray()) {
					circuit->LOG("CONFIG %s: quota.flee_reach.never must be a list of unit names, using [\"jumpsumo\"]",
							cfgName.c_str());
				} else {
					cfg.never.clear();
					for (const Json::Value& n : qnever) {
						if (n.isString()) {
							cfg.never.insert(n.asString());
						} else {
							circuit->LOG("CONFIG %s: quota.flee_reach.never must list unit names, one ignored", cfgName.c_str());
						}
					}
				}
			}
			circuit->DLOG("FLEE_REACH config: mode %s, raid %i, raid_defend %i, cluster %i, catch %.2f, poll %i"
					" frames, grant %.2f s, cone %.1f s %.0f deg, terrain %i, turn %i, soft_flee %i, path_ahead %i, scout_warn %.1f s",
					mode.c_str(), cfg.isRaid, cfg.isRaidDefend, cfg.isCluster, cfg.catchRatio, cfg.pollFrames, cfg.grantSec,
					cfg.coneSec, cfg.coneMinDeg, cfg.isTerrainSearch, cfg.isTurnCredit, cfg.isSoftFlee, cfg.isPathAhead,
					cfg.scoutWarnSec);
		}
		fleeReach = std::make_unique<CFleeReach>(circuit, cfg);
	}
	{
		// quota.cluster (CClusterPlanner): missing (or not an object) = off
		CClusterPlanner::SConfig cfg;
		const Json::Value& q = quotas["cluster"];
		if (!q.isNull() && !q.isObject()) {
			circuit->LOG("CONFIG %s: quota.cluster must be an object, off", cfgName.c_str());
		} else if (q.isObject()) {
			auto num = [&](const char* key, float def, float lo, float hi) {
				return ReadQuotaNum(circuit, cfgName, "cluster", q, key, def, lo, hi);
			};
			auto flag = [&](const char* key, bool def) {
				return ReadQuotaFlag(circuit, cfgName, "cluster", q, key, def);
			};
			cfg.isEnabled = flag("enable", true);
			cfg.joinSec = num("join_sec", cfg.joinSec, 0.5f, 10.f);
			cfg.keepSec = std::max(num("keep_sec", cfg.keepSec, 0.5f, 15.f), cfg.joinSec);  // or members drop as they join
			cfg.engage = num("engage", cfg.engage, 0.1f, 10.f);
			cfg.keep = std::min(num("keep", cfg.keep, 0.1f, 10.f), cfg.engage);  // or a fight ends as it starts
			cfg.horizonSec = num("horizon_sec", cfg.horizonSec, 3.f, 60.f);
			cfg.releaseSec = num("release_sec", cfg.releaseSec, 0.f, 10.f);
			cfg.isDraw = flag("draw", cfg.isDraw);
			cfg.isOneSquad = flag("one_squad", cfg.isOneSquad);
			cfg.isScoutHome = flag("scouts_home", cfg.isScoutHome);
			cfg.maxRadius = num("max_radius", cfg.maxRadius, 200.f, 5000.f);
			cfg.nearRange = num("near_range", cfg.nearRange, 100.f, 3000.f);
			// A word from a list; anything else: the default, with a CONFIG line
			auto word = [&](const char* key, const std::vector<const char*>& names, int def) {
				const Json::Value& v = q[key];
				if (v.isNull()) {
					return def;
				}
				const std::string name = v.isString() ? v.asString() : "";
				for (size_t i = 0; i < names.size(); ++i) {
					if (name == names[i]) {
						return static_cast<int>(i);
					}
				}
				std::string list;
				for (size_t i = 0; i < names.size(); ++i) {
					list += std::string(i == 0 ? "\"" : (i + 1 == names.size()) ? " or \"" : ", \"") + names[i] + "\"";
				}
				circuit->LOG("CONFIG %s: quota.cluster.%s must be %s, using \"%s\"", cfgName.c_str(), key, list.c_str(),
						names[def]);
				return def;
			};
			using FleeCheck = CClusterPlanner::FleeCheck;
			using FallBack = CClusterPlanner::FallBack;
			cfg.fleeCheck = static_cast<FleeCheck>(word("flee_check", {"ratio", "raid", "either"},
					static_cast<int>(cfg.fleeCheck)));
			cfg.fallBack = static_cast<FallBack>(word("fall_back", {"group", "release", "raid"},
					static_cast<int>(cfg.fallBack)));
			circuit->DLOG("CLUSTER config: enable %i, join %.1f s, keep %.1f s, engage %.2f, keep %.2f, horizon %.0f s,"
					" release %.1f s, draw %i, one_squad %i, scouts_home %i, max_radius %.0f, near_range %.0f, flee_check %s, fall_back %s",
					cfg.isEnabled, cfg.joinSec, cfg.keepSec, cfg.engage, cfg.keep, cfg.horizonSec, cfg.releaseSec,
					cfg.isDraw, cfg.isOneSquad, cfg.isScoutHome, cfg.maxRadius, cfg.nearRange,
					CClusterPlanner::FleeCheckName(cfg.fleeCheck),
					CClusterPlanner::FallBackName(cfg.fallBack));
		}
		clusterPlanner = std::make_unique<CClusterPlanner>(circuit, cfg);
	}
	{
		// quota.joint_spots (default true): joint firing-spot assignment in every fighting task
		const Json::Value& q = quotas["joint_spots"];
		if (!q.isNull() && !q.isBool()) {
			circuit->LOG("CONFIG %s: quota.joint_spots must be true or false, using true", cfgName.c_str());
		}
		isJointSpots = q.isBool() ? q.asBool() : true;
	}
	{
		// Each route kind on or off (default on); a bare true/false sets them all
		static const char* const kinds[] = {"target", "reinforce", "front", "flee", "cornered"};
		const Json::Value& qdyn = quotas["attack_path_dynamic_cost"];
		for (int i = 0; i < static_cast<int>(AttackRoute::_SIZE_); ++i) {
			bool value = true;
			if (qdyn.isBool()) {
				value = qdyn.asBool();
			} else if (qdyn.isObject()) {
				const Json::Value& v = qdyn[kinds[i]];
				if (v.isBool()) {
					value = v.asBool();
				} else if (!v.isNull()) {
					circuit->LOG("CONFIG %s: quota.attack_path_dynamic_cost.%s must be true or false, using true",
							cfgName.c_str(), kinds[i]);
				}
			} else if (!qdyn.isNull()) {
				circuit->LOG("CONFIG %s: quota.attack_path_dynamic_cost must be an object of true/false, using true",
						cfgName.c_str());
			}
			attackPathDynamic[i] = value;
		}
	}
	attackFleePathMaxWeight = readAttackNum("attack_flee_path_max_weight", 3.f, 1.f, noMax);
	const Json::Value& qspotThreat = quotas.get("attack_spot_threat", 1.f);
	if (!qspotThreat.isNumeric() || (qspotThreat.asFloat() < 0.f)) {
		circuit->LOG("CONFIG %s: quota.attack_spot_threat must be a number >= 0, using 1.0", cfgName.c_str());
	}
	attackSpotThreat = (qspotThreat.isNumeric() && (qspotThreat.asFloat() >= 0.f)) ? qspotThreat.asFloat() : 1.f;
	attackMeleeSpot = readAttackNum("attack_melee_spot", 32.f, -1.f, noMax);
	attackMeleeMax = static_cast<int>(readAttackNum("attack_melee_max", 6.f, 0.f, 64.f));
	attackMeleeSpread = readAttackNum("attack_melee_spread", 400.f, 0.f, noMax);
	attackMeleeBlast = readAttackNum("attack_melee_blast", 0.1f, -1.f, noMax);
	kiteRange = readAttackNum("kite", 0.85f, 0.f, 0.9f);
	// quota.attack_merge.rally, quota.raid_rally: {match, margin, range, seen_sec}; not an object (or match 0) = off
	auto readRallyCfg = [&](const Json::Value& q, const char* name, float defRange, SRallyCfg& outCfg) {
		if (!q.isNull() && !q.isObject()) {
			circuit->LOG("CONFIG %s: quota.%s must be an object, it is off", cfgName.c_str(), name);
		}
		if (!q.isObject()) {
			return;
		}
		auto readNum = [&](const char* key, float def) {
			const Json::Value& v = q[key];
			if (v.isNull()) {
				return def;
			}
			if (!v.isNumeric() || (v.asFloat() < 0.f)) {
				circuit->LOG("CONFIG %s: quota.%s.%s must be a number >= 0, using %g", cfgName.c_str(), name, key, def);
				return def;
			}
			return v.asFloat();
		};
		outCfg.match = readNum("match", 1.f);
		outCfg.margin = readNum("margin", 0.25f);
		outCfg.range = readNum("range", defRange);
		outCfg.seenFrames = static_cast<int>(readNum("seen_sec", 20.f) * FRAMES_PER_SEC);
	};
	readRallyCfg(quotas["raid_rally"], "raid_rally", 0.f, raidRally.cfg);
	{
		const Json::Value& qmerge = quotas["attack_merge"];
		if (!qmerge.isNull() && !qmerge.isObject()) {
			circuit->LOG("CONFIG %s: quota.attack_merge must be an object, using defaults", cfgName.c_str());
		}
		// Missing keys use the default; a non-number or a value below the minimum logs and uses the default
		auto readNum = [&](const char* name, float def, float minVal) {
			const Json::Value& v = qmerge.isObject() ? qmerge[name] : Json::Value();
			if (v.isNull()) {
				return def;
			}
			if (!v.isNumeric() || (v.asFloat() < minVal)) {
				circuit->LOG("CONFIG %s: quota.attack_merge.%s must be a number >= %g, using %g", cfgName.c_str(), name, minVal, def);
				return def;
			}
			return v.asFloat();
		};
		attackMerge.speedRatio = readNum("speed_ratio", 1.5f, 1.f);
		attackMerge.distance = readNum("distance", 2000.f, 1.f);  // 0 would stop merging but not reinforcing
		attackMerge.travelSec = readNum("travel_sec", 30.f, 1.f);
		if (attackMerge.travelSec > MAX_TRAVEL_SEC) {  // ISquadTask::CheckMergeTask has its own fixed limit
			circuit->LOG("CONFIG %s: quota.attack_merge.travel_sec above %i has no effect, using %i", cfgName.c_str(), MAX_TRAVEL_SEC, MAX_TRAVEL_SEC);
			attackMerge.travelSec = MAX_TRAVEL_SEC;
		}
		const Json::Value& qjoin = qmerge.isObject() ? qmerge["join_interval"] : Json::Value();
		const bool isJoinOk = qjoin.isNull() || (qjoin.isArray() && (qjoin.size() == 2)
				&& qjoin[0u].isNumeric() && qjoin[1u].isNumeric() && (qjoin[0u].asInt() >= 1) && (qjoin[1u].asInt() >= 1));
		if (!isJoinOk) {
			circuit->LOG("CONFIG %s: quota.attack_merge.join_interval must be [<small group >= 1>, <army >= 1>], using [4, 32]", cfgName.c_str());
		}
		attackMerge.joinSmall = (isJoinOk && !qjoin.isNull()) ? qjoin[0u].asInt() : 4;
		attackMerge.joinArmy = (isJoinOk && !qjoin.isNull()) ? qjoin[1u].asInt() : 32;
		attackMerge.absorb = static_cast<int>(readNum("absorb_interval", 8.f, 1.f));
		attackMerge.supportRadius = readNum("support_radius", 400.f, 0.f);
		attackMerge.reinforceRange = readNum("reinforce_range", 800.f, 0.f);
		attackMerge.reinforceFails = static_cast<int>(readNum("reinforce_fails", 10.f, 1.f));
		attackMerge.reinforceRetry = static_cast<int>(readNum("reinforce_retry", 10.f, 0.f) * FRAMES_PER_SEC);

		const Json::Value& qgather = qmerge.isObject() ? qmerge["base_gather"] : Json::Value();
		if (!qgather.isNull() && !qgather.isBool()) {
			circuit->LOG("CONFIG %s: quota.attack_merge.base_gather must be true or false, using true", cfgName.c_str());
		}
		attackBaseGather = qgather.isBool() ? qgather.asBool() : true;

		const Json::Value& qidle = qmerge.isObject() ? qmerge["idle_merge"] : Json::Value();
		if (!qidle.isNull() && !qidle.isBool()) {
			circuit->LOG("CONFIG %s: quota.attack_merge.idle_merge must be true or false, using true", cfgName.c_str());
		}
		attackIdleMerge = qidle.isBool() ? qidle.asBool() : true;

		readRallyCfg(qmerge.isObject() ? qmerge["rally"] : Json::Value(), "attack_merge.rally", 3000.f, attackRally.cfg);
	}
	{
		const Json::Value& qescort = quotas["escort"];
		if (!qescort.isNull() && !qescort.isObject()) {
			circuit->LOG("CONFIG %s: quota.escort must be an object, using defaults", cfgName.c_str());
		}
		// Missing keys use the default; a non-number or a value out of range logs and uses the default
		auto readNum = [&](const char* name, float def, float minVal, float maxVal) {
			const Json::Value& v = qescort.isObject() ? qescort[name] : Json::Value();
			if (v.isNull()) {
				return def;
			}
			if (!v.isNumeric() || (v.asFloat() < minVal) || (v.asFloat() > maxVal)) {
				circuit->LOG("CONFIG %s: quota.escort.%s must be a number in [%g, %g], using %g", cfgName.c_str(), name, minVal, maxVal, def);
				return def;
			}
			return v.asFloat();
		};
		const float big = std::numeric_limits<float>::max();
		escortCfg.stayRadius = readNum("stay_radius", 250.f, 0.f, big);
		escortCfg.offsetCap = readNum("offset_cap", 400.f, 0.f, big);
		escortCfg.keepMod = readNum("keep_mod", 1.3f, 1.f, big);
		escortCfg.coreShareOn = readNum("core_share_on", 0.35f, 0.f, 1.f);
		escortCfg.coreShareOff = readNum("core_share_off", 0.2f, 0.f, 1.f);
		if (escortCfg.coreShareOff > escortCfg.coreShareOn) {
			circuit->LOG("CONFIG %s: quota.escort.core_share_off above core_share_on, using core_share_on", cfgName.c_str());
			escortCfg.coreShareOff = escortCfg.coreShareOn;
		}
		escortCfg.modeHoldFrames = static_cast<int>(readNum("mode_hold_sec", 10.f, 0.f, 600.f) * FRAMES_PER_SEC);
		escortCfg.speedMin = readNum("speed_min", 0.75f, 0.f, 1.f);
		const Json::Value& qflags = qescort.isObject() ? qescort : Json::Value();
		escortCfg.isNoHitHold = ReadQuotaFlag(circuit, cfgName, "escort", qflags, "no_hit_hold", true);
		escortCfg.isNoAaPower = ReadQuotaFlag(circuit, cfgName, "escort", qflags, "no_aa_power", true);
	}
	{
		const Json::Value& q = quotas["attack_group_radius"];
		const bool isOk = q.isNull() || (q.isArray() && (q.size() == 2) && q[0u].isNumeric() && q[1u].isNumeric()
				&& (q[0u].asFloat() >= 0.f) && (q[1u].asFloat() >= 0.f));
		if (!isOk) {
			circuit->LOG("CONFIG %s: quota.attack_group_radius must be [<x group range >= 0>, <min elmos >= 0>], using [2, 800]", cfgName.c_str());
		}
		attackGroupRadius = (isOk && !q.isNull()) ? std::make_pair(q[0u].asFloat(), q[1u].asFloat()) : std::make_pair(2.f, 800.f);
	}
	{
		// Missing object or key: the default (off when the object is missing); a wrong value logs and uses the default
		const Json::Value& q = quotas["attack_static_cells"];
		if (!q.isNull() && !q.isObject()) {
			circuit->LOG("CONFIG %s: quota.attack_static_cells must be an object, using defaults (off)", cfgName.c_str());
		}
		const Json::Value& qc = q.isObject() ? q : Json::Value::nullSingleton();
		auto num = [&](const char* key, float def, float lo, float hi) {
			const Json::Value& v = qc[key];
			if (v.isNull()) {
				return def;
			}
			if (!v.isNumeric() || (v.asFloat() < lo) || (v.asFloat() > hi)) {
				circuit->LOG("CONFIG %s: quota.attack_static_cells.%s must be a number %g..%g, using %g", cfgName.c_str(), key, lo, hi, def);
				return def;
			}
			return v.asFloat();
		};
		SAttackCells& c = attackCells;
		const Json::Value& qon = qc["on"];
		if (!qon.isNull() && !qon.isBool()) {
			circuit->LOG("CONFIG %s: quota.attack_static_cells.on must be true or false, using false", cfgName.c_str());
		}
		c.isOn = qon.isBool() && qon.asBool();
		c.rings = {0.9f, 0.7f};
		const Json::Value& qrings = qc["rings"];
		bool isRingsOk = qrings.isArray() && (qrings.size() >= 2) && (qrings.size() <= 4);
		for (Json::ArrayIndex i = 0; isRingsOk && (i < qrings.size()); ++i) {
			isRingsOk = qrings[i].isNumeric() && (qrings[i].asFloat() > 0.f) && (qrings[i].asFloat() <= 1.f);
		}
		if (isRingsOk) {
			c.rings.clear();
			for (const Json::Value& r : qrings) {
				c.rings.push_back(r.asFloat());
			}
		} else if (!qrings.isNull()) {
			circuit->LOG("CONFIG %s: quota.attack_static_cells.rings must be 2 to 4 numbers 0..1, using [0.9, 0.7]", cfgName.c_str());
		}
		c.innerGoalRadius = num("inner_goal_radius", 128.f, SQUARE_SIZE * 4, 512.f);
		c.noLofBanFrames = static_cast<int>(num("no_lof_ban_sec", 60.f, 0.f, 600.f) * FRAMES_PER_SEC);
		c.sectors = static_cast<int>(num("sectors", 8.f, 1.f, 32.f));
		c.angles = std::max(static_cast<int>(num("angles", 16.f, 1.f, 128.f)), c.sectors);
		c.threatWeight = num("threat_weight", 1.f, 0.f, std::numeric_limits<float>::max());
		c.scoreSlack = num("score_slack", 0.5f, 0.f, std::numeric_limits<float>::max());
		c.aimHeight = num("cell_aim_height", 16.f, 0.f, 1000.f);
		c.parkedFrames = static_cast<int>(num("parked_sec", 0.f, 0.f, 600.f) * FRAMES_PER_SEC);
		c.siegeBonus = num("siege_bonus", 1.f, 1.f, 10.f);
	}
	{
		// Missing object: off. A missing key: its default; a wrong value logs and uses the default
		const Json::Value& q = quotas["fight_stall"];
		if (!q.isNull() && !q.isObject()) {
			circuit->LOG("CONFIG %s: quota.fight_stall must be an object, using defaults (off)", cfgName.c_str());
		}
		const Json::Value& qs = q.isObject() ? q : Json::Value::nullSingleton();
		auto flag = [&](const char* key, bool def) {
			const Json::Value& v = qs[key];
			if (!v.isNull() && !v.isBool()) {
				circuit->LOG("CONFIG %s: quota.fight_stall.%s must be true or false, using %s", cfgName.c_str(), key,
						def ? "true" : "false");
			}
			return q.isObject() && (v.isBool() ? v.asBool() : def);
		};
		auto num = [&](const char* key, float def, float lo, float hi) {
			const Json::Value& v = qs[key];
			if (v.isNull()) {
				return def;
			}
			if (!v.isNumeric() || (v.asFloat() < lo) || (v.asFloat() > hi)) {
				circuit->LOG("CONFIG %s: quota.fight_stall.%s must be a number %g..%g, using %g", cfgName.c_str(), key, lo, hi, def);
				return def;
			}
			return v.asFloat();
		};
		SFightStall& f = fightStall;
		f.isOn = flag("on", true);
		f.isFineLof = flag("fine_lof", true);
		f.stallFrames = static_cast<int>(num("stall_sec", 5.f, 1.f, 60.f) * FRAMES_PER_SEC);
		f.stallHitFrames = static_cast<int>(num("stall_sec_hit", 2.f, 0.5f, 60.f) * FRAMES_PER_SEC);
		f.stallShare = num("stall_share", 0.75f, 0.1f, 1.f);
		f.spotBanFrames = static_cast<int>(num("spot_ban_sec", 20.f, 0.f, 300.f) * FRAMES_PER_SEC);
		f.isCliffReach = f.isFineLof && flag("cliff_reach", false);  // a new rule: off unless set
		f.cliffMargin = num("cliff_margin", 24.f, 0.f, 200.f);
	}
	const Json::Value& raidTargets = quotas["raid_target_roles"];
	if (!raidTargets.isArray()) {  // legacy: constructors and commanders
		if (!raidTargets.isNull()) {
			circuit->LOG("CONFIG %s: quota.raid_target_roles must be a list of roles, using [\"builder\", \"commander\"]", cfgName.c_str());
		}
		raidTargetRoles = CCircuitDef::RoleMask::BUILDER | CCircuitDef::RoleMask::COMM;
	} else {
		raidTargetRoles = 0;
		for (const Json::Value& rt : raidTargets) {
			const std::string roleName = rt.isString() ? rt.asString() : rt.toStyledString();
			auto it = roleNames.find(roleName);
			if (!rt.isString() || (it == roleNames.end())) {
				circuit->LOG("CONFIG %s: quota.raid_target_roles has unknown role '%s'", cfgName.c_str(), roleName.c_str());
				continue;
			}
			raidTargetRoles |= CCircuitDef::GetMask(it->second.type);
		}
	}
	const Json::Value& qthrMod = quotas["thr_mod"];
	// Raid and scout tasks have their own [min, max]; missing = same as "attack" (old behaviour)
	auto readThrMod = [this, &qthrMod, &cfgName](const char* name, const SThreatQuota& fallback) {
		const Json::Value& q = qthrMod[name];
		if (q.isNull()) {
			return fallback;
		}
		// Non-numbers would throw (AI fails to load) and values <= 0 give an infinite/negative powerMod
		const Json::Value& q0 = q.get((unsigned)0, Json::Value());
		const Json::Value& q1 = q.get((unsigned)1, q0);
		if (!q.isArray() || !q0.isNumeric() || !q1.isNumeric() || (q0.asFloat() <= 0.f) || (q1.asFloat() <= 0.f)) {
			circuit->LOG("CONFIG %s: quota.thr_mod.%s must be [<min > 0>, <max > 0>], using [%.2f, %.2f]", cfgName.c_str(), name, fallback.min, fallback.min + fallback.len);
			return fallback;
		}
		SThreatQuota mod;
		mod.min = q0.asFloat();
		mod.len = q1.asFloat() - mod.min;
		return mod;
	};
	const Json::Value& qbaseBonus = qthrMod.get("base_bonus", 2.f);
	SThreatQuota defaultMod;
	defaultMod.min = 1.f;
	defaultMod.len = 0.f;
	attackMod = readThrMod("attack", defaultMod);
	baseThrBonus = qbaseBonus.isNumeric() ? qbaseBonus.asFloat() : 2.f;
	const Json::Value& qscaleMin = qthrMod.get("scale_min", 0.25f);
	if (!qscaleMin.isNumeric()) {
		circuit->LOG("CONFIG %s: quota.thr_mod.scale_min must be a number 0..1, using 0.25", cfgName.c_str());
	}
	thrScaleMin = utils::clamp(qscaleMin.isNumeric() ? qscaleMin.asFloat() : 0.25f, 0.f, 1.f);
	if (!qbaseBonus.isNumeric() || (baseThrBonus <= 0.f)) {
		// 0 would make nothing near the base centre engageable
		circuit->LOG("CONFIG %s: quota.thr_mod.base_bonus must be a number > 0, using 2.0", cfgName.c_str());
		baseThrBonus = 2.f;
	}
	thrDistCurves.assign(static_cast<IFighterTask::FT>(IFighterTask::FightType::_SIZE_), ThrDistCurve());
	const Json::Value& qthrDist = qthrMod["distance"];
	if (qthrDist.isObject()) {
		static const std::map<std::string, IFighterTask::FightType> distTasks = {
			{"scout",  IFighterTask::FightType::SCOUT},
			{"raid",   IFighterTask::FightType::RAID},
			{"raid_defend", IFighterTask::FightType::RAID_DEFEND},
			{"defend", IFighterTask::FightType::DEFEND},
			{"attack", IFighterTask::FightType::ATTACK},
			{"aa",     IFighterTask::FightType::AA},
			{"ah",     IFighterTask::FightType::AH},
			{"bomber", IFighterTask::FightType::BOMB},
			{"gunship", IFighterTask::FightType::GUNSHIP},
		};
		for (const std::string& taskName : qthrDist.getMemberNames()) {
			auto it = distTasks.find(taskName);
			if (it == distTasks.end()) {
				circuit->LOG("CONFIG %s: quota.thr_mod.distance has unknown task '%s' (scout, raid, raid_defend, defend, attack, aa, ah, bomber, gunship)", cfgName.c_str(), taskName.c_str());
				continue;
			}
			ThrDistCurve& curve = thrDistCurves[static_cast<IFighterTask::FT>(it->second)];
			const Json::Value& qcurve = qthrDist[taskName];
			if (!qcurve.isArray()) {
				circuit->LOG("CONFIG %s: quota.thr_mod.distance.%s must be a list of [<map fraction>, <multiplier>] points", cfgName.c_str(), taskName.c_str());
				continue;
			}
			for (const Json::Value& pt : qcurve) {
				if (!pt.isArray() || (pt.size() < 2) || !pt[0].isNumeric() || !pt[1].isNumeric() || (pt[1].asFloat() <= 0.f)) {
					circuit->LOG("CONFIG %s: quota.thr_mod.distance.%s points must be [<map fraction>, <multiplier > 0>]", cfgName.c_str(), taskName.c_str());
					continue;
				}
				curve.push_back(std::make_pair(pt[0].asFloat(), pt[1].asFloat()));
			}
			std::sort(curve.begin(), curve.end());
		}
	} else if (!qthrDist.isNull()) {
		circuit->LOG("CONFIG %s: quota.thr_mod.distance must be an object of task curves, e.g. {\"raid\": [[0.1, 0.5], [0.9, 2.0]]}", cfgName.c_str());
	}
	// quota.raid_defence: defence groups judge as raid groups unless they have a curve of their own
	ThrDistCurve& raidDefendCurve = thrDistCurves[static_cast<IFighterTask::FT>(IFighterTask::FightType::RAID_DEFEND)];
	if (raidDefendCurve.empty()) {
		raidDefendCurve = thrDistCurves[static_cast<IFighterTask::FT>(IFighterTask::FightType::RAID)];
	}
	// quota.cluster: a cluster attack is an attack group (its firing spots, its danger checks), so the attack curve
	thrDistCurves[static_cast<IFighterTask::FT>(IFighterTask::FightType::CLUSTER)] =
			thrDistCurves[static_cast<IFighterTask::FT>(IFighterTask::FightType::ATTACK)];
	// Gunship groups judge as attack groups unless they have a curve of their own
	ThrDistCurve& gunshipCurve = thrDistCurves[static_cast<IFighterTask::FT>(IFighterTask::FightType::GUNSHIP)];
	if (gunshipCurve.empty()) {
		gunshipCurve = thrDistCurves[static_cast<IFighterTask::FT>(IFighterTask::FightType::ATTACK)];
	}
	raidMod = readThrMod("raid", attackMod);
	scoutMod = readThrMod("scout", attackMod);
	{
		// quota.thr_mod.map / mex / army_ratio, as porcupine.budget's (missing or [] = x1)
		SThrCurves& tc = thrCurves;
		std::vector<std::pair<float, float>> mapCurve;
		ReadCurve(qthrMod["map"], "quota.thr_mod.map", "map area per player", mapCurve);
		ReadCurve(qthrMod["mex"], "quota.thr_mod.mex", "mex share", tc.mexCurve);
		ReadCurve(qthrMod["army_ratio"], "quota.thr_mod.army_ratio", "enemy army per team / ours", tc.ratioCurve);
		const float mapSize = (circuit->GetMap()->GetWidth() / 64) * (circuit->GetMap()->GetHeight() / 64);  // 512-elmo squares
		tc.mapX = mapSize / std::max<float>(circuit->GetAllyTeam()->GetSize(), 1.f);
		tc.mapMult = utils::eval_curve(mapCurve, tc.mapX);
		tc.mexMult = utils::eval_curve(tc.mexCurve, 0.f);
		tc.curveMult = std::max(tc.mapMult * tc.mexMult * tc.ratioMult, 1e-3f);
		if (!mapCurve.empty() || !tc.mexCurve.empty() || !tc.ratioCurve.empty()) {
			circuit->DLOG("THR_MOD curves config: map x%.2f (%.0f per player on our team), mex curve (%u points),"
					" army_ratio curve (%u points)", tc.mapMult, tc.mapX, (unsigned)tc.mexCurve.size(),
					(unsigned)tc.ratioCurve.size());
		}
	}
	defenceMod = readThrMod("defence", defaultMod);

	const Json::Value& formCfg = root["formation"];
	formation.isEnable = formCfg.get("enable", false).asBool();
	formation.minUnits = std::max(2, formCfg.get("min_units", 2).asInt());
	const Json::Value& formSpacing = formCfg["spacing"];
	formation.spacing = std::max(1.f, formSpacing.get((unsigned)0, 96.f).asFloat());
	formation.spacingUnits = std::max(1.f, formSpacing.get((unsigned)1, 4.f).asFloat());
	formation.spacingExp = std::max(0.f, formSpacing.get((unsigned)2, 0.35f).asFloat());
	formation.gap = std::max(0.f, formCfg.get("gap", 16.f).asFloat());
	formation.widthRange = std::max(0.f, formCfg.get("width_range", 1.5f).asFloat());
	formation.leadSec = std::max(0.1f, formCfg.get("lead_sec", 1.5f).asFloat());
	formation.faceRange = std::max(0.f, formCfg.get("face_range", 2.f).asFloat());
	formation.splashSpacing = std::max(0.f, formCfg.get("splash_spacing", 1.2f).asFloat());
	formation.formSec = utils::clamp(formCfg.get("form_sec", 5.f).asFloat(), 0.f, 30.f);
	formation.formShare = utils::clamp(formCfg.get("form_share", 0.75f).asFloat(), 0.f, 1.f);
	formation.sightPace = utils::clamp(formCfg.get("sight_pace", 0.5f).asFloat(), 0.f, 1.f);
	formation.rowOrder.clear();
	Json::Value rowOrder = formCfg["row_order"];
	if (rowOrder.isNull()) {
		for (const char* name : {"assault", "heavy", "raider", "skirmish", "riot", "anti_heavy", "anti_air", "artillery"}) {
			rowOrder.append(name);
		}
	}
	for (const Json::Value& ro : rowOrder) {
		auto it = roleNames.find(ro.asString());
		if (it == roleNames.end()) {
			circuit->LOG("CONFIG %s: formation.row_order has unknown role '%s'", cfgName.c_str(), ro.asCString());
			continue;
		}
		formation.rowOrder.push_back(it->second.type);
	}

	const Json::Value& guardCfg = root["guard"];
	guard.maxWorkers = std::max(0, guardCfg.get("max_workers", 3).asInt());
	const Json::Value& guardSafe = guardCfg["safe"];
	if (guardSafe.isArray()) {
		guard.safeAlly = guardSafe.get((unsigned)0, 20.f).asFloat();
		guard.safeEnemy = guardSafe.get((unsigned)1, INFL_EPS).asFloat();
	} else {
		if (!guardSafe.isNull()) {
			circuit->LOG("CONFIG %s: guard.safe must be [ally, enemy], using defaults", cfgName.c_str());
		}
		guard.safeAlly = 20.f;
		guard.safeEnemy = INFL_EPS;
	}
	guard.safeFrames = std::max(0.f, guardCfg.get("safe_time", 5.f).asFloat()) * FRAMES_PER_SEC;
	guard.pullRange = guardCfg.get("pull_range", 800.f).asFloat();
	const Json::Value& interpose = guardCfg["interpose"];
	guard.interposeDist = std::max(0.f, interpose.get((unsigned)0, 120.f).asFloat());
	guard.interposeRange = interpose.get((unsigned)1, 600.f).asFloat();
	const float threatCd = guardCfg.get("threat_cooldown", 10.f).asFloat();
	guard.threatCooldown = (threatCd < 0.f) ? -1 : int(threatCd * FRAMES_PER_SEC);
	guard.threatRatio = std::max(0.f, guardCfg.get("threat_ratio", 0.f).asFloat());
	guard.maxShare = std::max(0.f, guardCfg.get("max_share", 1.f).asFloat());
	const float guardedShare = guardCfg.get("guarded_max_share", -1.f).asFloat();
	guard.guardedMaxShare = (guardedShare < 0.f) ? guard.maxShare : guardedShare;
	guard.isDamageExit = guardCfg.get("damage_exit", true).asBool();
	guard.isDebug = guardCfg.get("debug", false).asBool();
	const Json::Value& summon = guardCfg["summon"];
	const Json::Value& summonCfg = summon.isObject() ? summon : Json::Value::nullSingleton();
	guard.isSummon = summon.isObject() || summon.isNull() || (summon.isBool() && summon.asBool());  // missing = on
	guard.minThreat = summonCfg.get("min_threat", 1.f).asFloat();
	guard.enemyFrames = std::max(summonCfg.get("enemy_sec", 30.f).asFloat(), 0.f) * FRAMES_PER_SEC;
	guard.enemyRadius = summonCfg.get("enemy_radius", 800.f).asFloat();
	guard.isFromGroups = summonCfg.get("from_groups", true).asBool();
	guard.openingShare = std::max(summonCfg.get("opening_share", 1.f).asFloat(), 0.f);
	guard.escortedAllyThreat = summonCfg.get("escorted_ally_threat", 0.f).asFloat();
	guard.roleMask = 0;
	const Json::Value& guardRoles = guardCfg["roles"];
	if (guardRoles.isNull()) {  // legacy behaviour
		guard.roleMask = CCircuitDef::RoleMask::RAIDER | CCircuitDef::RoleMask::RIOT;
	} else {
		for (const Json::Value& gr : guardRoles) {
			const std::string& roleName = gr.asString();
			auto it = roleNames.find(roleName);
			if (it == roleNames.end()) {
				circuit->LOG("CONFIG %s: guard.roles has unknown role '%s'", cfgName.c_str(), roleName.c_str());
				continue;
			}
			guard.roleMask |= CCircuitDef::GetMask(it->second.type);
		}
	}

	// quota.solo_hunt: {"roles": [...], "mex": 0.25}. Missing block, or no known roles and no "solo_hunt" attribute = off
	{
		const Json::Value& solo = root["quota"]["solo_hunt"];
		if (!solo.isNull() && !solo.isObject()) {
			circuit->LOG("CONFIG %s: quota.solo_hunt must be an object, off", cfgName.c_str());
		} else if (solo.isObject()) {
			for (const Json::Value& sr : solo["roles"]) {
				auto it = roleNames.find(sr.asString());
				if (it == roleNames.end()) {
					circuit->LOG("CONFIG %s: quota.solo_hunt.roles has unknown role '%s'", cfgName.c_str(), sr.asString().c_str());
					continue;
				}
				soloHunt.roleMask |= CCircuitDef::GetMask(it->second.type);
			}
			soloHunt.mexShare = solo.get("mex", 0.25f).asFloat();
			soloHunt.maxFrame = std::max(solo.get("max_sec", 0.f).asFloat(), 0.f) * FRAMES_PER_SEC;
			// "solo_hunt" attribute: hunters whatever their role (attributes are read by now)
			auto& allDefs = circuit->GetCircuitDefs();
			const bool isAttr = std::any_of(allDefs.begin(), allDefs.end(), [](const CCircuitDef& d) { return d.IsAttrSoloHunt(); });
			// min_density: off on a map more crowded than this (map player density, as density_curve's); 0: never
			const float minDensity = std::max(solo.get("min_density", 0.f).asFloat(), 0.f);
			soloHunt.isOver = ((soloHunt.roleMask == 0) && !isAttr) || (soloHunt.mexShare <= 0.f)
					|| (density < minDensity);
			if (density < minDensity) {
				circuit->DLOG("SOLO_HUNT: off: map player density %.2f under min_density %.2f", density, minDensity);
			}
		}
	}

	const Json::Value& aaCfg = root["antiair"];
	antiAir.leash = aaCfg.get("leash", -1.f).asFloat();
	antiAir.isOwnGround = aaCfg.get("own_ground", false).asBool();
	antiAir.fireSpot = aaCfg.get("fire_spot", -1.f).asFloat();
	antiAir.fleeMargin = aaCfg.get("flee_margin", -1.f).asFloat();
	// With the flee on and no cover key, cover defaults to 10: else AA flees even inside an army
	antiAir.fleeAllyThreat = aaCfg.get("flee_ally_threat", (antiAir.fleeMargin >= 0.f) ? 10.f : -1.f).asFloat();
	antiAir.fleeAllyRadius = std::max(0.f, aaCfg.get("flee_ally_radius", 500.f).asFloat());
	if (antiAir.fireSpot > 1.f) {
		circuit->LOG("CONFIG %s: antiair.fire_spot must be <= 1 (fraction of weapon range), using 1", cfgName.c_str());
		antiAir.fireSpot = 1.f;
	}

	const Json::Value& ahCfg = root["antiheavy"];
	antiHeavy.pathThreat = ahCfg.get("path_threat", -1.f).asFloat();
	antiHeavy.fleeMargin = ahCfg.get("flee_margin", -1.f).asFloat();
	antiHeavy.fleeAllyThreat = ahCfg.get("flee_ally_threat", (antiHeavy.fleeMargin >= 0.f) ? 10.f : -1.f).asFloat();
	antiHeavy.fleeAllyRadius = std::max(0.f, ahCfg.get("flee_ally_radius", 500.f).asFloat());
	const float keepSec = ahCfg.get("keep_sec", 30.f).asFloat();
	antiHeavy.keepFrames = (keepSec < 0.f) ? std::numeric_limits<int>::max() : std::max(1, int(keepSec * FRAMES_PER_SEC));
	antiHeavy.spacing = std::max(0.f, ahCfg.get("spacing", 150.f).asFloat());
	antiHeavy.groupSpacing = std::max(0.f, ahCfg.get("group_spacing", 300.f).asFloat());
	antiHeavy.maxGroup = std::max(0, ahCfg.get("max_group", 2).asInt());
	antiHeavy.isArtillery = ahCfg.get("as_artillery", false).asBool();
	antiHeavy.artyScoot = std::max(0.f, ahCfg.get("artillery_scoot", 0.f).asFloat());

	const Json::Value& resignCfg = root["resign"];
	const float resignTime = resignCfg.get("time", 480.f).asFloat();  // on by default, even with an older behaviour.json
	resign.frame = (resignTime < 0.f) ? -1 : int(resignTime * FRAMES_PER_SEC);
	resign.mexShare = resignCfg.get("mex", 0.1f).asFloat();
	resign.threatMult = resignCfg.get("threat", 4.f).asFloat();
	resign.holdFrames = int(std::max(0.f, resignCfg.get("hold", 30.f).asFloat()) * FRAMES_PER_SEC);

	const float drownedTime = root["drowned"].get("time", -1.f).asFloat();
	drownedFrames = (drownedTime < 0.f) ? -1 : int(drownedTime * FRAMES_PER_SEC);

	const Json::Value& plantJson = root["plant"];
	plantCfg.reach = std::min(std::max(plantJson.get("reach", 0.9f).asFloat(), 0.1f), 1.f);
	plantCfg.keepFrames = int(std::max(0.f, plantJson.get("keep_sec", 20.f).asFloat()) * FRAMES_PER_SEC);
	plantCfg.holdFrames = int(std::max(0.f, plantJson.get("hold_sec", 2.f).asFloat()) * FRAMES_PER_SEC);
	plantCfg.idleFrames = int(std::max(1.f, plantJson.get("idle_sec", 8.f).asFloat()) * FRAMES_PER_SEC);
	const Json::Value& lightPlantJson = root["light_plant"];
	plantCfg.lightDanger = std::max(lightPlantJson.get("danger", 1.f).asFloat(), 0.01f);
	plantCfg.lightReach = lightPlantJson.get("reach", 0.95f).asFloat();
	for (const Json::Value& name : plantJson["threats"]) {
		CCircuitDef* cdef = circuit->GetCircuitDef(name.asCString());
		if (cdef == nullptr) {
			circuit->LOG("CONFIG %s: plant.threats has unknown UnitDef '%s'", cfgName.c_str(), name.asCString());
		} else {
			plantCfg.threats.insert(cdef->GetId());
		}
	}

	const Json::Value& porc = root["porcupine"];
	const Json::Value& defs = porc["unit"];
	defenderDefs.reserve(defs.size());
	for (const Json::Value& def : defs) {
		CCircuitDef* cdef = circuit->GetCircuitDef(def.asCString());
		if (cdef == nullptr) {
			circuit->LOG("CONFIG %s: has unknown UnitDef '%s'", cfgName.c_str(), def.asCString());
		} else {
			defenderDefs.push_back(cdef);
		}
	}
	const Json::Value& land = porc["land"];
	landDefenders.reserve(land.size());
	for (const Json::Value& idx : land) {
		unsigned index = idx.asUInt();
		if (index < defenderDefs.size()) {
			landDefenders.push_back(defenderDefs[index]);
		}
	}
	const Json::Value& watr = porc["water"];
	waterDefenders.reserve(watr.size());
	for (const Json::Value& idx : watr) {
		unsigned index = idx.asUInt();
		if (index < defenderDefs.size()) {
			waterDefenders.push_back(defenderDefs[index]);
		}
	}

	const float mapSize = (circuit->GetMap()->GetWidth() / 64) * (circuit->GetMap()->GetHeight() / 64);  // in 512-elmo squares

	// Preventive defences per cluster (see SPrevent)
	{
		const Json::Value& prv = porc["prevent"];
		prevent.base = prv.isNumeric() ? std::max(prv.asFloat(), 0.f) : 1.f;
		const Json::Value& reroll = porc["prevent_reroll"];
		float rerollSec = 180.f, sightSec = 30.f;
		if (reroll.isNumeric()) {
			rerollSec = reroll.asFloat();
		} else if (reroll.isArray()) {
			rerollSec = reroll.get((unsigned)0, rerollSec).asFloat();
			sightSec = reroll.get((unsigned)1, sightSec).asFloat();
		}
		prevent.rerollFrames = int(std::max(rerollSec, 1.f) * FRAMES_PER_SEC);
		prevent.sightFrames = int(std::max(sightSec, 1.f) * FRAMES_PER_SEC);
		prevent.isGeo = porc.get("geo", false).asBool();
		prevent.isOwnOnly = porc.get("own_clusters", true).asBool();
		prevent.isAllyCover = porc.get("ally_cover", true).asBool();
		prevent.isPorcMode = porc.get("porc_mode", true).asBool();
		// Missing or [] = x1
		std::vector<std::pair<float, float>> mapCurve;
		ReadCurve(porc["prevent_map"], "porcupine.prevent_map", "map area per player", mapCurve);
		ReadCurve(porc["prevent_mex"], "porcupine.prevent_mex", "mex share", prevent.mexCurve);
		prevent.mapX = mapSize / std::max(teamSize, 1.f);
		// prevent_density: x = map player density (GetMapDensity), as response.<role>.density_curve; folds into mapMult
		prevent.densityMult = ReadDensityMult(circuit, porc["prevent_density"], "porcupine.prevent_density");
		prevent.mapMult = utils::eval_curve(mapCurve, prevent.mapX) * prevent.densityMult;
		// porc_mode_min_density: porc mode off below this map player density; 0 = never
		const float porcMinDensity = std::max(porc.get("porc_mode_min_density", 0.f).asFloat(), 0.f);
		const float density = GetMapDensity(circuit);
		if (prevent.isPorcMode && (density < porcMinDensity)) {
			prevent.isPorcMode = false;
			circuit->DLOG("PREVENT porc_mode off: map player density %.2f under porc_mode_min_density %.2f", density,
					porcMinDensity);
		}
		const Json::Value& air = porc["prevent_air"];
		const std::string airName = air.isString() ? air.asString() : "";
		prevent.airDef = airName.empty() ? nullptr : circuit->GetCircuitDef(airName.c_str());
		if (!airName.empty() && (prevent.airDef == nullptr)) {
			circuit->LOG("CONFIG %s: porcupine.prevent_air has unknown UnitDef '%s'", cfgName.c_str(), airName.c_str());
		}
		circuit->DLOG("PREVENT config: %.2f per cluster x map %.2f (%.0f per player on our team, density x%.2f), porc mode %s, reroll %.0f s, sighting %.0f s, air %s, own clusters %s, ally cover %s",
				prevent.base, prevent.mapMult, prevent.mapX, prevent.densityMult, prevent.isPorcMode ? "on" : "off",
				rerollSec, sightSec,
				(prevent.airDef != nullptr) ? prevent.airDef->GetDef()->GetName() : "off",
				prevent.isOwnOnly ? "on" : "off", prevent.isAllyCover ? "on" : "off");
	}
	const Json::Value& amount = porc["amount"];
	const Json::Value& amOff = amount["offset"];
	const Json::Value& amFac = amount["factor"];
	const Json::Value& amMap = amount["map"];
	const float minOffset = amOff.get((unsigned)0, -0.2f).asFloat();
	const float maxOffset = amOff.get((unsigned)1, 0.2f).asFloat();
	const float offset = (float)rand() / RAND_MAX * (maxOffset - minOffset) + minOffset;
	const float minFactor = amFac.get((unsigned)0, 2.0f).asFloat();
	const float maxFactor = amFac.get((unsigned)1, 1.0f).asFloat();
	const float minMap = amMap.get((unsigned)0, 8.0f).asFloat();
	const float maxMap = amMap.get((unsigned)1, 24.0f).asFloat();
	amountFactor = (maxFactor - minFactor) / (SQUARE(maxMap) - SQUARE(minMap)) * (mapSize - SQUARE(minMap)) + minFactor + offset;
//	amountFactor = std::max(amountFactor, 0.f);

	// porcupine.budget, the turret account (a missing key: STurretBudget's default)
	const Json::Value& budget = porc["budget"];
	STurretBudget& tb = turretBudget;
	tb.share = std::max(budget.get("share", tb.share).asFloat(), 0.f);
	tb.bankSec = std::max(budget.get("bank_sec", tb.bankSec).asFloat(), 1.f);
	tb.lossRefund = std::max(budget.get("loss_refund", tb.lossRefund).asFloat(), 0.f);
	tb.mexLoss = std::max(budget.get("mex_loss", tb.mexLoss).asFloat(), 0.f);
	tb.balance = std::max(budget.get("start", tb.balance).asFloat(), 0.f);
	tb.waitFrames = int(std::max(budget.get("wait_sec", tb.waitFrames / FRAMES_PER_SEC).asFloat(), 0.f) * FRAMES_PER_SEC);
	tb.sinceFrame = int(std::max(ReadDensityNum(circuit, budget["since"], "porcupine.budget.since",
			tb.sinceFrame / FRAMES_PER_SEC), 0.f) * FRAMES_PER_SEC);
	// Missing or [] = x1
	std::vector<std::pair<float, float>> budgetMap;
	ReadCurve(budget["map"], "porcupine.budget.map", "map area per player", budgetMap);
	ReadCurve(budget["mex"], "porcupine.budget.mex", "mex share", tb.mexCurve);
	ReadCurve(budget["army"], "porcupine.budget.army", "turrets / army", tb.armyCurve);
	tb.armySince = int(std::max(budget.get("army_since", 0.f).asFloat(), 0.f) * FRAMES_PER_SEC);
	ReadCurve(budget["army_ratio"], "porcupine.budget.army_ratio", "enemy army per team / ours", tb.ratioCurve);
	tb.ratioSince = int(std::max(budget.get("army_ratio_since", 0.f).asFloat(), 0.f) * FRAMES_PER_SEC);
	tb.mapX = mapSize / std::max(teamSize, 1.f);
	// density_curve: x = map player density (GetMapDensity), as response.<role>.density_curve; folds into mapMult
	tb.densityMult = ReadDensityMult(circuit, budget["density_curve"], "porcupine.budget.density_curve");
	tb.mapMult = utils::eval_curve(budgetMap, tb.mapX) * tb.densityMult;
	tb.mexMult = utils::eval_curve(tb.mexCurve, 0.f);
	circuit->DLOG("TURRET BUDGET config: share %.2f x income x min(ms_pull, 1) x map %.2f (%.0f per player on our team,"
			" density_curve x%.2f)"
			" x mex curve (%u points) x army curve (%u points, from %i s) x army_ratio curve (%u points, from %i s),"
			" bank %.0f s, loss refund x%.1f, mex loss %.0f, planned towers from %i s",
			tb.share, tb.mapMult, tb.mapX, tb.densityMult, (unsigned)tb.mexCurve.size(), (unsigned)tb.armyCurve.size(),
			tb.armySince / FRAMES_PER_SEC, (unsigned)tb.ratioCurve.size(), tb.ratioSince / FRAMES_PER_SEC,
			tb.bankSec, tb.lossRefund, tb.mexLoss, tb.sinceFrame / FRAMES_PER_SEC);

	const Json::Value& base = porc["base"];
	baseDefence.reserve(base.size());
	for (const Json::Value& pair : base) {
		unsigned index = pair.get((unsigned)0, -1).asUInt();
		if (index >= defenderDefs.size()) {
			continue;
		}
		int frame = pair.get((unsigned)1, 0).asInt() * FRAMES_PER_SEC;
		baseDefence.push_back(std::make_pair(defenderDefs[index], frame));
	}
	auto compare = [](const std::pair<CCircuitDef*, int>& d1, const std::pair<CCircuitDef*, int>& d2) {
		return d1.second > d2.second;
	};
	std::sort(baseDefence.begin(), baseDefence.end(), compare);

	const Json::Value& super = porc["superweapon"];
	const Json::Value& items = super["unit"];
	const Json::Value& probs = super["weight"];
	superInfos.reserve(items.size());
	for (unsigned i = 0; i < items.size(); ++i) {
		SSuperInfo si;
		si.cdef = circuit->GetCircuitDef(items[i].asCString());
		if (si.cdef == nullptr) {
			circuit->LOG("CONFIG %s: has unknown UnitDef '%s'", cfgName.c_str(), items[i].asCString());
			continue;
		}
		si.cdef->SetMainRole(ROLE_TYPE(SUPER));  // override mainRole
		si.cdef->AddEnemyRole(ROLE_TYPE(SUPER));
		si.cdef->AddRole(ROLE_TYPE(SUPER));
		si.weight = probs.get(i, 1.f).asFloat();
		superInfos.push_back(si);
	}
	const Json::Value& gunSpot = super["spot"];
	gunSpotConfig.radius = std::max(gunSpot.get("radius", gunSpotConfig.radius).asFloat(), 0.f);
	gunSpotConfig.height = std::max(gunSpot.get("height", gunSpotConfig.height).asFloat(), 0.f);
	DiceBigGun();

	const Json::Value& esc = root["escalation"];
	escalation.isEnabled = esc.get("enable", false).asBool();
	const Json::Value& escRatio = esc["army_ratio"];  // [<on>, <off>], or one number for both
	if (escRatio.isArray()) {
		escalation.armyOn = escRatio.get((unsigned)0, 2.f).asFloat();
		escalation.armyOff = std::min(escRatio.get((unsigned)1, 1.5f).asFloat(), escalation.armyOn);
	} else if (escRatio.isNumeric()) {
		escalation.armyOn = escalation.armyOff = escRatio.asFloat();
	}
	escalation.minOnFrames = std::max(esc.get("min_on", 60.f).asFloat(), 0.f) * FRAMES_PER_SEC;
	escalation.sinceFrame = std::max(esc.get("since", 0.f).asFloat(), 0.f) * FRAMES_PER_SEC;
	escalation.maxBuildSec = esc.get("max_build_sec", 420.f).asFloat();
	escalation.builderShare = utils::clamp(esc.get("builder_share", 0.7f).asFloat(), 0.f, 1.f);
	escalation.isComm = esc.get("comm", false).asBool();
	escalation.singuShare = utils::clamp(esc.get("singu_share", 0.34f).asFloat(), 0.f, 1.f);
	escalation.staleFrames = std::max(esc.get("stale", 60.f).asFloat(), 1.f) * FRAMES_PER_SEC;
	escalation.isNeedTerra = esc.get("terraform", true).asBool();
	for (const Json::Value& name : esc["enemy"]) {
		CCircuitDef* cdef = circuit->GetCircuitDef(name.asCString());
		if (cdef == nullptr) {
			circuit->LOG("CONFIG %s: escalation.enemy has unknown UnitDef '%s'", cfgName.c_str(), name.asCString());
			continue;
		}
		escalation.enemyDefs.insert(cdef->GetId());
	}
	const Json::Value& escSuper = esc["super"];
	const Json::Value& escWeights = escSuper["weight"];
	for (unsigned i = 0; i < escSuper["unit"].size(); ++i) {
		const char* name = escSuper["unit"][i].asCString();
		SSuperInfo si;
		si.cdef = circuit->GetCircuitDef(name);
		if (si.cdef == nullptr) {
			circuit->LOG("CONFIG %s: escalation.super has unknown UnitDef '%s'", cfgName.c_str(), name);
			continue;
		}
		si.weight = escWeights.get(i, 1.f).asFloat();
		escalation.supers.push_back(si);
	}
	for (const Json::Value& name : esc["front"]) {
		CCircuitDef* cdef = circuit->GetCircuitDef(name.asCString());
		if (cdef == nullptr) {
			circuit->LOG("CONFIG %s: escalation.front has unknown UnitDef '%s'", cfgName.c_str(), name.asCString());
			continue;
		}
		escalation.frontDefs.insert(cdef->GetId());
	}
	const Json::Value& escCounter = esc["counter"];  // {<super>: [<enemy counter>, ...]}
	for (const std::string& superName : escCounter.getMemberNames()) {
		CCircuitDef* sdef = circuit->GetCircuitDef(superName.c_str());
		if (sdef == nullptr) {
			circuit->LOG("CONFIG %s: escalation.counter has unknown UnitDef '%s'", cfgName.c_str(), superName.c_str());
			continue;
		}
		for (const Json::Value& name : escCounter[superName]) {
			CCircuitDef* cdef = circuit->GetCircuitDef(name.asCString());
			if (cdef == nullptr) {
				circuit->LOG("CONFIG %s: escalation.counter has unknown UnitDef '%s'", cfgName.c_str(), name.asCString());
				continue;
			}
			escalation.counters[cdef->GetId()].push_back(sdef->GetId());
		}
	}
	escalation.singuDef = circuit->GetCircuitDef(esc.get("singu", "").asCString());
	const Json::Value& escDelay = esc["delay"];
	escalation.delayMin = std::max(escDelay.get((unsigned)0, 1.f).asFloat(), 0.f) * FRAMES_PER_SEC;
	escalation.delayMax = std::max(escDelay.get((unsigned)1, 20.f).asFloat() * FRAMES_PER_SEC, (float)escalation.delayMin);
	escalation.interval = std::max(esc.get("interval", 2.f).asFloat(), 0.5f) * FRAMES_PER_SEC;

	defaultPorc = circuit->GetCircuitDef(porc.get("default", "").asCString());
	if (defaultPorc == nullptr) {
		defaultPorc = circuit->GetEconomyManager()->GetDefaultDef();
	}
}

void CMilitaryManager::Init()
{
	CMetalManager* metalMgr = circuit->GetMetalManager();
	const CMetalData::Metals& spots = metalMgr->GetSpots();
	const CMetalData::Clusters& clusters = metalMgr->GetClusters();

	scoutPath.reserve(spots.size());
	for (unsigned i = 0; i < spots.size(); ++i) {
		scoutPath.push_back(i);
	}

	raidPath.reserve(clusters.size());
	for (unsigned i = 0; i < clusters.size(); ++i) {
		raidPath.push_back({i, -1, 1.f});
	}

	preventRolls.resize(clusters.size());

	CSetupManager::StartFunc subinit = [this, &spots](const AIFloat3& pos) {
		auto compare = [&pos, &spots](int a, int b) {
			return pos.SqDistance2D(spots[a].position) > pos.SqDistance2D(spots[b].position);
		};
		std::sort(scoutPath.begin(), scoutPath.end(), compare);

		CScheduler* scheduler = circuit->GetScheduler().get();
		const int interval = 4;
		const int offset = circuit->GetSkirmishAIId() % interval;
		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateIdle, this), interval, offset + 0);
		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateFight, this), 1/*interval / 2*/, offset + 1);
		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateFleeReach, this), 1, offset + 1);
		if (clusterPlanner->IsEnabled()) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateClusters, this), 1, offset + 1);
		}
		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateDefenceTasks, this), FRAMES_PER_SEC * 5, offset + 2);
		// Chokepoint features: each returns at once while its flag is off (CChokeMap::SConfig)
		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CChokeDefence::Update, chokeDefence.get()), FRAMES_PER_SEC * 2, offset + 1);
		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CFrontline::Update, frontline.get()), FRAMES_PER_SEC * 10, offset + 2);
		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CSensorPlanner::Update, sensorPlanner.get()), FRAMES_PER_SEC * 15, offset + 3);
		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CCreepPlanner::Update, creepPlanner.get()), FRAMES_PER_SEC, offset + 1);
		if (aaPicker->IsEnabled()) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CAATurretPicker::Update, aaPicker.get()),
					aaPicker->GetIntervalFrames(), offset + 2);
		}
		if ((scoutSpot.zone > 0.f) || (raiderSpot.zone > 0.f)) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateScoutSeen, this),
					FRAMES_PER_SEC, offset + 1);
		}
		if ((scoutQuota.perMex > 0.f) || (raiderQuota.perMex > 0.f)) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateScoutQuota, this), FRAMES_PER_SEC * 15, offset + 3);
		}

		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateCaptureHide, this), FRAMES_PER_SEC, offset + 3);
		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateAhPull, this), FRAMES_PER_SEC * 2, offset + 1);
		if (!thrCurves.mexCurve.empty() || !thrCurves.ratioCurve.empty()) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateThrCurves, this), FRAMES_PER_SEC * 10, offset + 2);
		}
		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateAhStats, this), FRAMES_PER_SEC, offset + 2);
		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::LogAhStats, this), FRAMES_PER_SEC * 60, offset + 3);
		// quota.raid_defence: its orders before the protect and set piece read them (same frame, registered first)
		if (raidDefence->IsEnabled()) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateRaidDefence, this), FRAMES_PER_SEC, offset + 2);
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CRaidDefence::Log, raidDefence.get()), FRAMES_PER_SEC * 60, offset + 3);
		}
		// Before the rallies, which leave its committed groups out (same frame as the attack rally, registered first)
		if (protect->IsEnabled()) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateProtect, this), FRAMES_PER_SEC, offset + 2);
		}
		// Half a second off the busy frames (every module's updates sit at its offset + 0..7; offset + 2 is the busiest),
		// after the protect, whose takes it reverts; the rallies leave its groups out from their next update
		if (setPiece->IsEnabled()) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateSetPiece, this), FRAMES_PER_SEC, offset + 15);
			scheduler->RunOnRelease(std::make_shared<CGameTask>(&CSetPiece::ClearLabel, setPiece.get()));
		}
		if (attackRally.cfg.IsOn()) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateAttackRally, this), FRAMES_PER_SEC, offset + 2);
		}
		if (raidRally.cfg.IsOn()) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateRaidRally, this), FRAMES_PER_SEC, offset + 3);
		}
		if (attackThreatFloor.on > 0.f) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateAttackThreatFloor, this), FRAMES_PER_SEC, offset + 3);
		}

		if (resign.frame >= 0) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateResign, this), FRAMES_PER_SEC * 10, offset + 1);
		}
		if (drownedFrames >= 0) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateDrowned, this), FRAMES_PER_SEC, offset + 2);
		}
		// "plant", "light_plant": only with a type that has the attribute (attributes are read by now)
		auto& allDefs = circuit->GetCircuitDefs();
		isPlantThreats = !plantCfg.threats.empty()
			&& std::any_of(allDefs.begin(), allDefs.end(), [](const CCircuitDef& d) { return d.IsAttrPlant(); });
		if (std::any_of(allDefs.begin(), allDefs.end(), [](const CCircuitDef& d) {
			return d.IsAttrPlant() || d.IsAttrLightPlant();
		})) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdatePlant, this), 8, offset + 1);
		}
		if (isResponseGates) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateResponseGates, this), FRAMES_PER_SEC * 2, offset + 3);
		}
		if (!soloHunt.isOver) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateSoloHunt, this), FRAMES_PER_SEC * 2, offset + 4);
		}
		if (circuit->GetAllyTeam()->GetSize() > 1) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateAllyResponse, this), FRAMES_PER_SEC * 2, offset + 4);
		}
		if (escalation.isEnabled) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateEscalation, this), escalation.interval, offset + 2);
		}
		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::LogRaidStats, this), FRAMES_PER_SEC * 60, offset + 2);
		if (allyCover->IsOn()) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CAllyCover::Log, allyCover.get()), FRAMES_PER_SEC * 60, offset + 3);
		}
		if (circuit->IsDebugLog()) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::LogFireBand, this), FRAMES_PER_SEC * 60, offset + 4);
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CLossLog::Sample, lossLog.get()), CLossLog::SAMPLE_FRAMES, offset + 6);
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CLossLog::Log, lossLog.get()), FRAMES_PER_SEC * 60, offset + 5);
		}
		if (attackBalance->IsOn()) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CAttackBalance::Log, attackBalance.get()), FRAMES_PER_SEC * 60, offset + 4);
		}
		// quota.strategy: off the busy frames, after the protect and set piece took their groups this second
		if (strategy->IsEnabled()) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::UpdateStrategy, this),
					strategy->GetInterval(), offset + 19);
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CStrategy::Log, strategy.get()), FRAMES_PER_SEC * 60, offset + 5);
			scheduler->RunOnRelease(std::make_shared<CGameTask>(&CStrategy::ClearLabels, strategy.get()));
		}

		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CMilitaryManager::Watchdog, this),
								FRAMES_PER_SEC * 60,
								circuit->GetSkirmishAIId() * WATCHDOG_COUNT + 12);
	};

	circuit->GetSetupManager()->ExecOnFindStart(subinit);
}

void CMilitaryManager::Release()
{
	// NOTE: Release expected to be called on CCircuit::Release.
	//       It doesn't stop scheduled GameTasks for that reason.
	attackRally.startFrame = -1;  // no new rally host while every task ends
	raidRally.startFrame = -1;
	for (IUnitTask* task : fightUpdates) {
		// Not a task already stopped: it waits here for the update pass to delete it, and stopping it again reads what it
		// pointed to, which can be gone by now (a repair job's target unit, deleted once it died)
		if (!task->IsDead()) {
			AbortTask(task);
		}
		// NOTE: Do not delete task as other AbortTask may ask for it
	}
	for (IUnitTask* task : fightUpdates) {
		// Every task is stopped by now. A unit can still point at one that was already stopped above (it joined after the
		// stop); it is moved to the idle task before the delete, so a later manager's Release that reads its task (a
		// repair job's Cancel reads its target's) finds a live one
		ReleaseDeadTask(task);
	}
	fightUpdates.clear();
}

int CMilitaryManager::UnitCreated(CCircuitUnit* unit, CCircuitUnit* builder)
{
	auto search = createdHandler.find(unit->GetCircuitDef()->GetId());
	if (search != createdHandler.end()) {
		search->second(unit, builder);
	}

	return 0; //signaling: OK
}

int CMilitaryManager::UnitFinished(CCircuitUnit* unit)
{
	auto search = finishedHandler.find(unit->GetCircuitDef()->GetId());
	if (search != finishedHandler.end()) {
		search->second(unit);
	}

	return 0; //signaling: OK
}

int CMilitaryManager::UnitIdle(CCircuitUnit* unit)
{
	auto search = idleHandler.find(unit->GetCircuitDef()->GetId());
	if (search != idleHandler.end()) {
		search->second(unit);
	}

	return 0; //signaling: OK
}

int CMilitaryManager::UnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker)
{
	raidDefence->OnUnitDamaged(unit, attacker);  // any of our units: its assets are economy and builder units
	// quota.cluster's hits come from CCircuitAI::UnitDamaged: before the modules, and never friendly fire
	auto search = damagedHandler.find(unit->GetCircuitDef()->GetId());
	if (search != damagedHandler.end()) {
		search->second(unit, attacker);
	}

	return 0; //signaling: OK
}

// porcupine.budget.loss_refund: could a turret of tdef fight back the kdef that killed it? Not when kdef outranges it
// against its kind (artillery, skirmishers, a flier over a ground-only turret), nor when kdef is a static: it stays,
// and a tower rebuilt in its reach dies again. CircuitDef gives a torpedo no LAND range, so a ship, hover or amphibian
// (on the surface: either kind of weapon may reach it) takes the turret's longer of LAND and WATER, and the killer
// its longest range of any kind (a sub's torpedo)
static bool CanFightBack(const CCircuitDef* tdef, const CCircuitDef* kdef)
{
	using RT = CCircuitDef::RangeType;
	const float range = kdef->IsAbleToFly() ? tdef->GetMaxRange(RT::AIR)
			: kdef->IsSubmarine() ? tdef->GetMaxRange(RT::WATER)
			: kdef->IsLander() ? tdef->GetMaxRange(RT::LAND)
			: std::max(tdef->GetMaxRange(RT::LAND), tdef->GetMaxRange(RT::WATER));
	return kdef->IsMobile() && (range > 0.f) && (kdef->GetMaxRange() <= range);
}

int CMilitaryManager::UnitDestroyed(CCircuitUnit* unit, CEnemyInfo* attacker)
{
	capturedUnits.erase(unit->GetId());  // also called when a unit is taken back from us
	lossLog->OnUnitDestroyed(unit, attacker);  // first: the rest may change its task
	raidDefence->OnUnitDestroyed(unit, attacker);
	setPiece->OnUnitDestroyed(unit, attacker);  // quota.set_piece: a building its target killed (the log)
	clusterPlanner->OnUnitDestroyed(unit);  // quota.cluster: its loan ends
	scoutStints.erase(unit->GetId());  // ids get reused
	// quota.attack_balance outcome log: counted for the fight the unit was in, also after it left its group to retreat
	attackBalance->NoteUnitLost(unit->GetId(), unit->GetCircuitDef()->GetCostM());
	// porcupine.budget.loss_refund: a finished turret of ours killed by a known enemy it could fight back pays back
	// loss_refund x what the account charged for it, so a lost position can be rebuilt. Free (preventive) towers
	// were never charged and pay nothing: they used to pay 2x their cost into the account, past its cap.
	// Captures and the garbage path have no attacker
	float charged = 0.f;
	auto chargedIt = chargedTowers.find(unit->GetId());
	if (chargedIt != chargedTowers.end()) {
		charged = chargedIt->second;
		chargedTowers.erase(chargedIt);
	}
	const CCircuitDef* tdef = unit->GetCircuitDef();
	if (turretPicker->IsDefence(tdef) && !unit->GetUnit()->IsBeingBuilt()) {
		turretBudget.lost += tdef->GetCostM();
		if (tdef->HasAntiLand()) {
			creepPlanner->OnGunLost(unit->GetPos(circuit->GetLastFrame()));  // turret.creep_losses
		}
		const CCircuitDef* kdef = (attacker != nullptr) ? attacker->GetCircuitDef() : nullptr;
		if ((charged > 0.f) && (kdef != nullptr) && CanFightBack(tdef, kdef)) {
			turretBudget.balance += turretBudget.lossRefund * charged;
			turretBudget.lossPaid += turretBudget.lossRefund * charged;
		}
	}
	// porcupine.budget.mex_loss: a finished mex of ours that dies, to anything (an unseen killer too), pays mex_loss
	// in, past the cap if need be. A capture isn't a death (UnitCaptured)
	if (tdef->IsMex() && !unit->GetUnit()->IsBeingBuilt()) {
		turretBudget.balance += turretBudget.mexLoss;
		++turretBudget.mexesLost;
	}

	auto search = destroyedHandler.find(unit->GetCircuitDef()->GetId());
	if (search != destroyedHandler.end()) {
		search->second(unit, attacker);
	}
	// defenceDestroyedHandler (defenderDefs only) has already taken a defender's id out. A picker or cornered tower
	// of another def is taken out here, so its id, once reused for a point-counted tower, doesn't skip that one's death
	offPointsTowers.erase(unit->GetId());

	return 0; //signaling: OK
}

int CMilitaryManager::UnitGiven(CCircuitUnit* unit, int oldTeamId, int newTeamId)
{
	// Zero-K's unit_capture gadget sets "capture_controller" before it hands a captured unit over
	const int controllerId = (int)unit->GetUnit()->GetRulesParamFloat("capture_controller", -1.f);
	if (controllerId >= 0) {
		capturedUnits[unit->GetId()] = {controllerId, unit->GetCircuitDef()->GetCostM()};
	}
	return IModule::UnitGiven(unit, oldTeamId, newTeamId);
}

IFighterTask* CMilitaryManager::EnqueueTask(IFighterTask::FightType type)
{
	IFighterTask* task;
	switch (type) {
		default:
		case IFighterTask::FightType::RALLY: {
//			CEconomyManager* economyMgr = circuit->GetEconomyManager();
//			float power = economyMgr->GetAvgMetalIncome() * economyMgr->GetEcoFactor() * 32.0f;
			task = new CRallyTask(this, /*power*/1);  // TODO: pass enemy's threat
			break;
		}
		case IFighterTask::FightType::SCOUT: {
			const float mod = (float)rand() / RAND_MAX * scoutMod.len + scoutMod.min;
			task = new CScoutTask(this, 0.75f / mod);
			break;
		}
		case IFighterTask::FightType::RAID: {
			task = new CRaidTask(this, raid.avg, NewRaidPowerMod());
			break;
		}
		case IFighterTask::FightType::RAID_DEFEND: {  // quota.raid_defence: a raid group's strength measure
			const float mod = (float)rand() / RAND_MAX * raidMod.len + raidMod.min;
			task = new CRaidDefendTask(this, 0.75f / mod);
			break;
		}
		case IFighterTask::FightType::ATTACK: {
			task = new CAttackTask(this, minAttackers, NewAttackPowerMod());
			break;
		}
		case IFighterTask::FightType::GUNSHIP: {
			task = new CGunshipTask(this, minAttackers, NewAttackPowerMod());  // as ATTACK
			break;
		}
		case IFighterTask::FightType::BOMB: {
			const float mod = (float)rand() / RAND_MAX * attackMod.len + attackMod.min;
			task = new CBombTask(this, 2.0f / mod);
			break;
		}
		case IFighterTask::FightType::ARTY: {
			task = new CArtilleryTask(this);
			break;
		}
		case IFighterTask::FightType::AA: {
			const float mod = (float)rand() / RAND_MAX * attackMod.len + attackMod.min;
			task = new CAntiAirTask(this, 1.0f / mod);
			break;
		}
		case IFighterTask::FightType::AH: {
			const float mod = (float)rand() / RAND_MAX * attackMod.len + attackMod.min;
			task = new CAntiHeavyTask(this, 2.0f / mod);
			break;
		}
		case IFighterTask::FightType::SUPPORT: {
			task = new CSupportTask(this);
			break;
		}
		case IFighterTask::FightType::SUPER: {
			task = new CSuperTask(this);
			break;
		}
	}

	return AddFightTask(type, task);
}

CAttackTask* CMilitaryManager::EnqueueCommAttack(CCircuitUnit* comm)
{
	CAttackTask* task = new CAttackTask(this, minAttackers, NewAttackPowerMod());
	task->SetComm(comm);
	commAttacks.insert(task);
	fightUpdates.push_back(task);
	return task;
}

void CMilitaryManager::PromoteCommAttack(CAttackTask* task)
{
	if ((commAttacks.erase(task) > 0) && !task->IsDead()) {
		fightTasks[static_cast<IFighterTask::FT>(IFighterTask::FightType::ATTACK)].insert(task);
	}
}

IFighterTask* CMilitaryManager::EnqueueAhArty()
{
	return AddFightTask(IFighterTask::FightType::ARTY, new CArtilleryTask(this, true));
}

IFighterTask* CMilitaryManager::AddFightTask(IFighterTask::FightType type, IFighterTask* task)
{
	fightTasks[static_cast<IFighterTask::FT>(type)].insert(task);
	fightUpdates.push_back(task);
	return task;
}

void CMilitaryManager::CountJointSolve(int units, int moved)
{
	++jointSolves;
	jointUnits += units;
	jointMoved += moved;
	if (jointSolves >= 50) {
		circuit->DLOG("JOINT_SPOTS f=%i: %i solves of 3+ units, %i units, %i not on their own cheapest spot",
				circuit->GetLastFrame(), jointSolves, jointUnits, jointMoved);
		jointSolves = jointUnits = jointMoved = 0;
	}
}

void CMilitaryManager::LogFireBand()
{
	// Unit-seconds within firing distance by case, and the share of them in the target's range: the band works when that
	// share falls where we outrange it (clear, narrow)
	SFireBandStats& st = fireBandStats;
	static const char* const names[] = {"usual", "clear", "narrow", "closer"};
	std::string text;
	int64_t total = 0;
	for (int i = 0; i < fireband::CASE_COUNT; ++i) {
		const SFireBandStats::STime& t = st.cases[i];
		total += t.frames;
		text += utils::string_format("%s%s %.0f s (%.0f%% in its range, %.0f%% in ours)", (i > 0) ? ", " : "", names[i],
				static_cast<float>(t.frames) / FRAMES_PER_SEC, (t.frames > 0) ? 100.f * t.inside / t.frames : 0.f,
				(t.nearFrames > 0) ? 100.f * t.frames / t.nearFrames : 0.f);
	}
	if (total > 0) {
		std::vector<std::pair<const CCircuitDef*, SFireBandStats::STime>> types(st.types.begin(), st.types.end());
		std::sort(types.begin(), types.end(), [](const auto& a, const auto& b) { return a.second.frames > b.second.frames; });
		std::string top;
		for (size_t i = 0; (i < types.size()) && (i < 6); ++i) {
			const SFireBandStats::STime& t = types[i].second;
			top += utils::string_format("%s%s %.0f s (%.0f%%)", (i > 0) ? ", " : "", types[i].first->GetDef()->GetName(),
					static_cast<float>(t.frames) / FRAMES_PER_SEC, 100.f * t.inside / t.frames);
		}
		circuit->DLOG("FIRE_BAND%s last 60 s: %s; %i re-spots | outranging, by unit: %s", fireBandCfg.isOn ? "" : " (off)",
				text.c_str(), st.respots, top.empty() ? "none" : top.c_str());
	}
	st = SFireBandStats();
}

void CMilitaryManager::SetDormant(IFighterTask* task)
{
	if (task->IsDead() || !dormantTasks.insert(task).second) {
		return;
	}
	// Off the group lists, and out of whatever held it (its own spot, raid spot or post stays its own). Its target too:
	// a leaderless task bound to an enemy would count as one more group on it (target picks skip crowded enemies)
	fightTasks[static_cast<IFighterTask::FT>(task->GetFightType())].erase(task);
	task->ReleaseTarget();
	frontline->ReleaseHold(task, 0);
	OnRallyTaskEnd(attackRally, task);
	OnRallyTaskEnd(raidRally, task);
	protect->OnTaskEnd(task);
	setPiece->OnTaskEnd(task);
	strategy->OnTaskEnd(task);
}

void CMilitaryManager::WakeDormant(IFighterTask* task)
{
	if (dormantTasks.erase(task) > 0) {
		fightTasks[static_cast<IFighterTask::FT>(task->GetFightType())].insert(task);
	}
}

IFighterTask* CMilitaryManager::EnqueuePriorityArty()
{
	IFighterTask* task = new CPriorityArtyTask(this);
	fightTasks[static_cast<IFighterTask::FT>(IFighterTask::FightType::SUPER)].insert(task);
	fightUpdates.push_back(task);
	priorityArtyTasks.insert(task);
	return task;
}

void CMilitaryManager::OnEnemyDamaged(CEnemyInfo* enemy, int attackerId, float damage)
{
	// quota.flee_reach's episodes are for the log only
	const bool isFleeLog = (fleeReach->GetConfig().mode != CFleeReach::Mode::OFF) && circuit->IsDebugLog();
	if ((priorityArtyTasks.empty() && !fightStall.isOn && !isFleeLog) || (attackerId < 0)) {
		return;
	}
	CCircuitUnit* unit = circuit->GetTeamUnit(attackerId);
	if ((unit == nullptr) || (unit->GetTask() == nullptr)) {
		return;
	}
	IUnitTask* task = unit->GetTask();
	if (isFleeLog && (task->GetType() == IUnitTask::Type::FIGHTER)) {
		SFleeState* fleeState = static_cast<IFighterTask*>(task)->GetFleeState();
		if (fleeState != nullptr) {
			fleeReach->OnEnemyDamaged(*fleeState, enemy, damage);
		}
	}
	if (priorityArtyTasks.find(task) != priorityArtyTasks.end()) {
		static_cast<CPriorityArtyTask*>(task)->OnEnemyDamaged(enemy);
	} else if (fightStall.isOn && (task->GetType() == IUnitTask::Type::FIGHTER)) {
		static_cast<IFighterTask*>(task)->OnEnemyHit(unit, enemy, circuit->GetLastFrame());  // the stall check's hit
	}
}

IFighterTask* CMilitaryManager::EnqueueDefend(IFighterTask::FightType promote, float power)
{
	const float mod = (float)rand() / RAND_MAX * defenceMod.len + defenceMod.min;
	IFighterTask* task = new CDefendTask(this, circuit->GetSetupManager()->GetBasePos(),
										 promote, promote, power, 1.0f / mod);
	fightTasks[static_cast<IFighterTask::FT>(IFighterTask::FightType::DEFEND)].insert(task);
	fightUpdates.push_back(task);
	return task;
}

IFighterTask* CMilitaryManager::EnqueueDefend(IFighterTask::FightType check, IFighterTask::FightType promote, float power)
{
	IFighterTask* task = new CDefendTask(this, circuit->GetSetupManager()->GetBasePos(),
										 check, promote, power, 1.0f);
	fightTasks[static_cast<IFighterTask::FT>(IFighterTask::FightType::DEFEND)].insert(task);
	fightUpdates.push_back(task);
	return task;
}

float CMilitaryManager::GetAttackGatherMetal() const
{
	return circuit->GetEnemyManager()->GetMobileCostNoCommFaded(circuit->GetLastFrame(), enemyHalfLife)
			/ std::max(circuit->GetAllyTeam()->GetAliveSize(), 1);
}

bool CMilitaryManager::IsRankedAbove(float power, const CCircuitUnit* leader, float otherPower,
		const CCircuitUnit* otherLeader)
{
	return (power > otherPower) || ((power == otherPower) && (leader->GetId() < otherLeader->GetId()));
}

bool CMilitaryManager::CanReinforce(const CAttackTask* squad, CCircuitUnit* unit) const
{
	// Not a set piece's group (quota.set_piece): nothing merges into it, the walk there would end beside it
	return squad->IsCompatible(unit) && !squad->IsInSetPiece() && circuit->GetTerrainManager()->CanMoveToPos(
			unit->GetArea(), squad->GetLeader()->GetPos(circuit->GetLastFrame()));
}

CAttackTask* CMilitaryManager::FindReinforceSquad(CCircuitUnit* unit, float power, const IFighterTask* self,
		bool isRally) const
{
	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = unit->GetPos(frame);
	// Rally: everything compatible reinforces the host, whatever its size
	CAttackTask* host = isRally ? GetRallyHostFor(unit, self) : nullptr;
	if (host != nullptr) {
		return host;
	}
	// Support units always attach, whatever the speeds (CAttackTask::IsCompatible). A group of only support units (or
	// a new one) prefers the nearest group whose core it keeps up with (quota.escort.speed_min), else the nearest one
	const ISquadTask::SSpeedMix mix = ISquadTask::GetSpeedMix(unit);
	const bool isSupportOnly = !mix.HasCore();
	CAttackTask* best = nullptr;
	bool isBestKeptUp = false;
	float minSqDist = std::numeric_limits<float>::max();
	for (IFighterTask* t : GetTasks(IFighterTask::FightType::ATTACK)) {
		CAttackTask* squad = static_cast<CAttackTask*>(t);
		CCircuitUnit* squadLeader = squad->GetLeader();
		if ((squad == self) || squad->IsDead() || (squadLeader == nullptr)
			|| !IsRankedAbove(squad->GetAttackPower(), squadLeader, power, unit))
		{
			continue;
		}
		const float sqDist = pos.SqDistance2D(squadLeader->GetPos(frame));
		const bool isKeptUp = !isSupportOnly || squad->IsKeptUpBy(mix, escortCfg.speedMin);
		const bool isBetter = (isKeptUp == isBestKeptUp) ? (sqDist < minSqDist) : isKeptUp;
		if (isBetter && CanReinforce(squad, unit)) {
			minSqDist = sqDist;
			isBestKeptUp = isKeptUp;
			best = squad;
		}
	}
	return best;
}

IFighterTask* CMilitaryManager::EnqueueReinforce(CCircuitUnit* unit, float power)
{
	CAttackTask* squad = FindReinforceSquad(unit, power);
	if (squad == nullptr) {
		return nullptr;
	}
	CAttackTask* task = static_cast<CAttackTask*>(EnqueueTask(IFighterTask::FightType::ATTACK));
	task->SetReinforce(squad);
	return task;
}

/*
 * Rallies: quota.attack_merge.rally, quota.raid_rally
 */

CMilitaryManager::SRally::SRally(IFighterTask::FightType type, bool isRaiders, const char* tag)
		: type(type)
		, isRaiders(isRaiders)
		, tag(tag)
		, blobPos(-RgtVector)
{
}

ISquadTask* CMilitaryManager::GetValidHost(const SRally& rally) const
{
	// The host is cleared in DequeueTask when its task ends
	ISquadTask* host = rally.host;
	return ((host != nullptr) && !host->IsDead() && (host->GetLeader() != nullptr)) ? host : nullptr;
}

CAttackTask* CMilitaryManager::GetRallyHost() const
{
	return static_cast<CAttackTask*>(GetValidHost(attackRally));
}

CAttackTask* CMilitaryManager::GetRallyHostFor(CCircuitUnit* unit, const IFighterTask* self) const
{
	// Compatible with the host and able to reach it (another terrain area would hold for the whole rally)
	CAttackTask* host = GetRallyHost();
	return ((host != nullptr) && (host != self) && CanReinforce(host, unit)) ? host : nullptr;
}

bool CMilitaryManager::IsRallyJoiner(const CAttackTask* task) const
{
	return (task->GetLeader() != nullptr) && (GetRallyHostFor(task->GetLeader(), task) != nullptr);
}

CRaidTask* CMilitaryManager::GetRaidRallyHost() const
{
	return static_cast<CRaidTask*>(GetValidHost(raidRally));
}

bool CMilitaryManager::IsRaidRallyJoiner(const CRaidTask* task) const
{
	CRaidTask* host = GetRaidRallyHost();
	CCircuitUnit* leader = task->GetLeader();
	return (host != nullptr) && (host != task) && (leader != nullptr) && host->IsRallyCompatible(leader)
			&& circuit->GetTerrainManager()->CanMoveToPos(leader->GetArea(), host->GetLeader()->GetPos(circuit->GetLastFrame()));
}

float CMilitaryManager::GetRaidRallyGoal() const
{
	return raidRally.IsActive() ? raidRally.cfg.match * raidRally.blobThreat * (1.f + raidRally.cfg.margin) : 0.f;
}

void CMilitaryManager::CollectRallyGroups(const SRally& rally, std::vector<ISquadTask*>& outGroups) const
{
	outGroups.clear();
	for (IFighterTask* t : GetTasks(rally.type)) {
		ISquadTask* g = static_cast<ISquadTask*>(t);  // attack and raid tasks are squads
		// Not a group committed to the commander protect (CProtect) or a set piece: it answers that fight, not the blob
		if (!g->IsDead() && (g->GetLeader() != nullptr) && !g->GetLeader()->GetCircuitDef()->IsAbleToFly()
			&& !g->IsCommitted())
		{
			outGroups.push_back(g);
		}
	}
}

ISquadTask* CMilitaryManager::PickRallyHost(const std::vector<ISquadTask*>& groups, ISquadTask* prefer) const
{
	// The movement class with the most total strength: for each group, the strength of all groups that may join it
	ISquadTask* best = nullptr;
	float bestTotal = -1.f;
	float bestStrength = -1.f;
	for (ISquadTask* g : groups) {
		float total = 0.f;
		for (ISquadTask* h : groups) {
			if ((h == g) || g->IsRallyCompatible(h->GetLeader())) {
				total += h->GetRallyStrength();
			}
		}
		const float strength = g->GetRallyStrength();
		if ((total > bestTotal * 1.001f) || ((total >= bestTotal * 0.999f) && (strength > bestStrength))) {
			best = g;
			bestTotal = total;
			bestStrength = strength;
		}
	}
	// Restart: keep the previous host while it is within 20% of the best (no new host for a near tie)
	if ((best != nullptr) && (prefer != nullptr) && (prefer != best)
		&& (std::find(groups.begin(), groups.end(), prefer) != groups.end())
		&& (prefer->GetRallyStrength() >= 0.8f * bestStrength) && prefer->IsRallyCompatible(best->GetLeader()))
	{
		return prefer;
	}
	return best;
}

void CMilitaryManager::EndRally(SRally& rally, const char* reason, int frame)
{
	ISquadTask* host = GetValidHost(rally);
	circuit->DLOG("%s end (%s): host %.1f, blob %.1f at (%.0f, %.0f)", rally.tag, reason,
			(host != nullptr) ? host->GetRallyStrength() * host->GetCountPowerMod() : 0.f, rally.blobThreat,
			rally.blobPos.x, rally.blobPos.z);
	rally.prevHost = host;
	rally.host = nullptr;
	rally.startFrame = -1;
	rally.endFrame = frame;
}

void CMilitaryManager::ReplaceRallyHost(SRally& rally, const IFighterTask* gone)
{
	// The host died or merged away: the strongest group takes over at once, so joiners don't hunt for a decision
	// meanwhile (UpdateRally ends the rally if no group is left)
	static std::vector<ISquadTask*> groups;  // NOTE: micro-opt
	CollectRallyGroups(rally, groups);
	groups.erase(std::remove(groups.begin(), groups.end(), gone), groups.end());
	rally.host = groups.empty() ? nullptr : PickRallyHost(groups, nullptr);
	if (rally.host != nullptr) {
		circuit->DLOG("%s new host %.1f", rally.tag, rally.host->GetRallyStrength());
	}
}

void CMilitaryManager::OnRallyTaskEnd(SRally& rally, const IFighterTask* task)
{
	if (task == rally.host) {
		rally.host = nullptr;
		if (rally.IsActive()) {
			ReplaceRallyHost(rally, task);
		}
	}
	if (task == rally.prevHost) {
		rally.prevHost = nullptr;
	}
}

void CMilitaryManager::UpdateProtect()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	protect->Update();
}

void CMilitaryManager::UpdateStrategy()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	strategy->Update();
}

void CMilitaryManager::UpdateSetPiece()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	setPiece->Update();
}

float CMilitaryManager::GetCommitBoost(const IFighterTask* task, const AIFloat3& pos) const
{
	const float plan = (task->GetFightType() == IFighterTask::FightType::RAID_DEFEND)
			? static_cast<const CRaidDefendTask*>(task)->GetPlanBoost(pos) : 1.f;
	return std::max({protect->GetBoost(task, pos), setPiece->GetBoost(task, pos), plan});
}

void CMilitaryManager::UpdateRaidDefence()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	raidDefence->Update();
}

void CMilitaryManager::UpdateAttackRally()
{
	UpdateRally(attackRally);
}

void CMilitaryManager::UpdateRaidRally()
{
	UpdateRally(raidRally);
}

void CMilitaryManager::UpdateRally(SRally& rally)
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	constexpr int RALLY_MIN_FRAMES = FRAMES_PER_SEC * 10;  // a rally lasts at least this long
	constexpr int RALLY_GAP_FRAMES = FRAMES_PER_SEC * 15;  // and the next can't start sooner than this after it
	const SRallyCfg& cfg = rally.cfg;
	const int frame = circuit->GetLastFrame();
	const bool isRally = rally.IsActive();
	if (!isRally && (frame < rally.endFrame + RALLY_GAP_FRAMES)) {
		return;
	}

	static std::vector<ISquadTask*> groups;  // NOTE: micro-opt
	CollectRallyGroups(rally, groups);
	if (groups.empty()) {
		if (isRally) {
			EndRally(rally, "no groups", frame);
		}
		return;
	}

	// Blobs near our groups (range 0: anywhere), hottest first: within range to start, 1.5x range to keep going. None
	// starts near a running set piece's target (quota.set_piece): its planned attack answers it
	const bool isAnywhere = (cfg.range <= 0.f);
	const float sqRange = SQUARE(isRally ? cfg.range * 1.5f : cfg.range);
	static std::vector<const CEnemyManager::SEnemyBlob*> nearBlobs;  // NOTE: micro-opt
	nearBlobs.clear();
	for (const CEnemyManager::SEnemyBlob& b : circuit->GetEnemyManager()->GetBlobs(frame, cfg.seenFrames, rally.isRaiders)) {
		if (!isRally && setPiece->IsNearTarget(b.pos)) {
			continue;
		}
		if (isAnywhere || std::any_of(groups.begin(), groups.end(), [&](ISquadTask* g) {
			return g->GetLeader()->GetPos(frame).SqDistance2D(b.pos) < sqRange;
		})) {
			nearBlobs.push_back(&b);
		}
	}
	if (!isRally && nearBlobs.empty()) {
		return;  // nothing to rally against: no host to pick
	}

	ISquadTask* host = isRally ? GetValidHost(rally) : PickRallyHost(groups, rally.prevHost);
	if (host == nullptr) {  // fallback: DequeueTask normally replaces a host that ends
		ReplaceRallyHost(rally, nullptr);
		host = rally.host;
	} else if (isRally && rally.isRaiders) {
		// Raid rally: another group grew past the host (joiners merge into the nearest bigger group, not only the
		// host): it takes over once it is 25% stronger (PickRallyHost keeps the host within 20%), so the end check
		// reads the group that is actually growing. Only a group of the host's movement class: class totals have no
		// hysteresis, so close ones would swap the host and its joiners each second.
		// Not the attack rally: its joiners all go to the host, and a bigger army arriving there must still walk to
		// the host's fight instead of taking over and judging the blob alone
		ISquadTask* best = PickRallyHost(groups, host);
		if ((best != host) && best->IsRallyCompatible(host->GetLeader())) {
			rally.host = host = best;
			circuit->DLOG("%s new host %.1f (grew past the old one)", rally.tag, host->GetRallyStrength());
		}
	}
	// The hottest near blob the host can reach
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	STerrainMapArea* hostArea = host->GetLeader()->GetArea();
	auto it = std::find_if(nearBlobs.begin(), nearBlobs.end(), [&](const CEnemyManager::SEnemyBlob* b) {
		return terrainMgr->CanMoveToPos(hostArea, b->pos);
	});
	const CEnemyManager::SEnemyBlob* blob = (it != nearBlobs.end()) ? *it : nullptr;
	// Both with their group size bonus, as squads compare themselves with squad threat (a host of mostly area
	// damage doesn't count the enemies: IFighterTask::IsSquadThreat)
	const float strength = host->GetRallyStrength() * host->GetCountPowerMod();
	const float blobCount = ((blob != nullptr) && host->IsSquadThreat()) ? blob->count : 0.f;
	const float blobThreat = (blob != nullptr) ? blob->threat * circuit->GetThreatMap()->GetCountMod(blobCount) : 0.f;
	if (blob != nullptr) {
		rally.blobFrame = frame;
		rally.blobPos = blob->pos;
		rally.blobThreat = blobThreat;
	}

	if (!isRally) {
		if ((blob != nullptr) && (strength < cfg.match * blobThreat)) {
			rally.host = host;
			rally.startFrame = frame;
			circuit->DLOG("%s start: host %.1f < %.2f x blob %.1f (%.1f enemies) at (%.0f, %.0f)", rally.tag, strength,
					cfg.match, blobThreat, blob->count, blob->pos.x, blob->pos.z);
		}
		return;
	}
	if (frame < rally.startFrame + RALLY_MIN_FRAMES) {
		return;
	}
	if (blob == nullptr) {
		if (frame - rally.blobFrame > cfg.seenFrames) {
			EndRally(rally, "blob lost", frame);
		}
	} else if (strength >= cfg.match * blobThreat * (1.f + cfg.margin)) {
		EndRally(rally, "host big enough", frame);
	}
}

IFighterTask* CMilitaryManager::EnqueueAttackBound(CCircuitUnit* unit)
{
	if (unit->GetCircuitDef()->IsAbleToFly()) {
		return EnqueueGunshipBound(unit);
	}
	if (attackBaseGather) {
		// Gathers until it has quota.attack power and the metal value of the known enemy army per ally
		CDefendTask* task = static_cast<CDefendTask*>(EnqueueDefend(IFighterTask::FightType::ATTACK, minAttackers));
		task->SetMaxCost(GetAttackGatherMetal());
		return task;
	}
	// No gathering at base: reinforce the rally host, else the nearest compatible group, else start a group
	IFighterTask* task = EnqueueReinforce(unit, 0.f);
	return (task != nullptr) ? task : EnqueueTask(IFighterTask::FightType::ATTACK);
}

bool CMilitaryManager::CanReinforceGunship(const CGunshipTask* squad, CCircuitUnit* unit) const
{
	return squad->IsCompatible(unit) && !squad->IsInSetPiece() && circuit->GetTerrainManager()->CanMoveToPos(
			unit->GetArea(), squad->GetLeader()->GetPos(circuit->GetLastFrame()));
}

CGunshipTask* CMilitaryManager::FindGunshipReinforceSquad(CCircuitUnit* unit, float power, const IFighterTask* self,
		bool /*isRally*/) const
{
	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = unit->GetPos(frame);
	const ISquadTask::SSpeedMix mix = ISquadTask::GetSpeedMix(unit);
	const bool isSupportOnly = !mix.HasCore();
	CGunshipTask* best = nullptr;
	bool isBestKeptUp = false;
	float minSqDist = std::numeric_limits<float>::max();
	for (IFighterTask* t : GetTasks(IFighterTask::FightType::GUNSHIP)) {
		CGunshipTask* squad = static_cast<CGunshipTask*>(t);
		CCircuitUnit* squadLeader = squad->GetLeader();
		if ((squad == self) || squad->IsDead() || (squadLeader == nullptr)
			|| !IsRankedAbove(squad->GetAttackPower(), squadLeader, power, unit))
		{
			continue;
		}
		const float sqDist = pos.SqDistance2D(squadLeader->GetPos(frame));
		const bool isKeptUp = !isSupportOnly || squad->IsKeptUpBy(mix, escortCfg.speedMin);
		const bool isBetter = (isKeptUp == isBestKeptUp) ? (sqDist < minSqDist) : isKeptUp;
		if (isBetter && CanReinforceGunship(squad, unit)) {
			minSqDist = sqDist;
			isBestKeptUp = isKeptUp;
			best = squad;
		}
	}
	return best;
}

IFighterTask* CMilitaryManager::EnqueueGunshipReinforce(CCircuitUnit* unit, float power)
{
	CGunshipTask* squad = FindGunshipReinforceSquad(unit, power);
	if (squad == nullptr) {
		return nullptr;
	}
	CGunshipTask* task = static_cast<CGunshipTask*>(EnqueueTask(IFighterTask::FightType::GUNSHIP));
	task->SetReinforce(squad);
	return task;
}

IFighterTask* CMilitaryManager::EnqueueGunshipBound(CCircuitUnit* unit)
{
	if (attackBaseGather) {
		CDefendTask* task = static_cast<CDefendTask*>(EnqueueDefend(IFighterTask::FightType::GUNSHIP, minAttackers));
		task->SetMaxCost(GetAttackGatherMetal());
		return task;
	}
	IFighterTask* task = EnqueueGunshipReinforce(unit, 0.f);
	return (task != nullptr) ? task : EnqueueTask(IFighterTask::FightType::GUNSHIP);
}

IFighterTask* CMilitaryManager::EnqueueSoloHunt()
{
	CDefendTask* task = static_cast<CDefendTask*>(EnqueueDefend(IFighterTask::FightType::DEFEND, 0.f));
	task->SetSolo();
	return task;
}

bool CMilitaryManager::IsSoloHuntRole(const CCircuitDef* cdef) const
{
	// Main role by its own name or by the role it acts as, as IsGuardRole
	const CCircuitDef::RoleT mainRole = cdef->GetMainRole();
	const CCircuitDef::RoleM mask = CCircuitDef::GetMask(mainRole)
			| CCircuitDef::GetMask(circuit->GetBindedRole(mainRole));
	return !soloHunt.isOver && (((soloHunt.roleMask & mask) != 0) || cdef->IsAttrSoloHunt());
}

void CMilitaryManager::NoteSoloCommit(CCircuitUnit* unit)
{
	soloCommitIds.insert(unit->GetId());
}

void CMilitaryManager::UpdateSoloHunt()
{
	// One-off: once the ally team's finished mexes reach mex x the map's spots (or at max_sec), and raid defence is off,
	// solo hunters turn attack-bound for good (CDefendTask::Update hands each one over); losing mexes later doesn't
	// switch it back. While raid defence is on it keeps them as its riots (anchors)
	if (soloHunt.isOver) {
		return;
	}
	// Hunters that went to a quota.protect fight or a set piece: back to hunting alone once their attack group (or the
	// one it merged into) is no longer committed. Anything else they went to (retreat, a guard slot, ...) brings them
	// back by MakeTask
	for (auto it = soloCommitIds.begin(); it != soloCommitIds.end();) {
		CCircuitUnit* unit = circuit->GetTeamUnit(*it);
		const bool isAttack = (unit != nullptr) && IFighterTask::IsOnFightTask(unit, IFighterTask::FightType::ATTACK);
		if (isAttack && static_cast<ISquadTask*>(unit->GetTask())->IsCommitted()) {
			++it;
			continue;
		}
		if (isAttack && IsSoloHuntRole(unit->GetCircuitDef())) {  // the role check: a unit id can be reused
			AssignTask(unit, EnqueueSoloHunt());
		}
		it = soloCommitIds.erase(it);
	}

	CMetalManager* metalMgr = circuit->GetMetalManager();
	metalMgr->MarkAllyMexes();
	const int spotCount = metalMgr->GetSpots().size();
	const float share = (spotCount > 0) ? (float)metalMgr->GetMexCount() / spotCount : 1.f;  // no spots: over at once
	const int frame = circuit->GetLastFrame();
	const bool isTimeUp = (soloHunt.maxFrame > 0) && (frame >= soloHunt.maxFrame);  // max_sec: e.g. FFA, big maps
	if (((share >= soloHunt.mexShare) && !raidDefence->IsOn()) || isTimeUp) {  // raid defence keeps its riots till max_sec
		soloHunt.isOver = true;
		soloCommitIds.clear();  // the ones still in a committed fight stay in the army
		circuit->DLOG("SOLO_HUNT: over at frame %i by %s (ally mexes %i / %i = %.2f, mex %.2f)", frame,
				isTimeUp ? "max_sec" : "mex", metalMgr->GetMexCount(), spotCount, share, soloHunt.mexShare);
	}
}

IFighterTask* CMilitaryManager::EnqueueGuard(CCircuitUnit* vip)
{
	IFighterTask* task = new CFGuardTask(this, vip, 1.0f);
	fightTasks[static_cast<IFighterTask::FT>(IFighterTask::FightType::GUARD)].insert(task);
	fightUpdates.push_back(task);
	return task;
}

CRetreatTask* CMilitaryManager::EnqueueRetreat()
{
	CRetreatTask* task = new CRetreatTask(this);
	fightUpdates.push_back(task);
	return task;
}

void CMilitaryManager::DequeueTask(IUnitTask* task, bool done)
{
	switch (task->GetType()) {
		case IUnitTask::Type::FIGHTER: {
			IFighterTask* taskF = static_cast<IFighterTask*>(task);
			fightTasks[static_cast<IFighterTask::FT>(taskF->GetFightType())].erase(taskF);
			dormantTasks.erase(taskF);
			clusterPlanner->OnTaskEnd(taskF);  // quota.cluster: its loans, its cluster
			commAttacks.erase(taskF);
			priorityArtyTasks.erase(taskF);
			frontline->ReleaseHold(taskF, 0);
			OnRallyTaskEnd(attackRally, taskF);
			OnRallyTaskEnd(raidRally, taskF);
			protect->OnTaskEnd(taskF);  // its address may be reused by a new task before the next update
			setPiece->OnTaskEnd(taskF);
			strategy->OnTaskEnd(taskF);
			if (taskF->GetFightType() == IFighterTask::FightType::GUARD) {
				// A guard slot can abort itself (builder gone): drop its builder entry so nothing points at a dead task
				for (auto it = guardTasks.begin(); it != guardTasks.end();) {
					it = (it->second == taskF) ? guardTasks.erase(it) : std::next(it);
				}
			}
		} break;
		default: break;
	}
	task->Dead();
	task->Stop(done);
	if (task->GetType() == IUnitTask::Type::FIGHTER) {
		// A dead task waits in fightUpdates to be deleted: it lets go of its target now, so nothing that reads an
		// enemy's tasks (IsClaimedByNearer, GetAhReadyDamage) finds it and its units, which may die in the meantime
		static_cast<IFighterTask*>(task)->ReleaseTarget();
	}
}

IUnitTask* CMilitaryManager::MakeTask(CCircuitUnit* unit)
{
	if (unit->IsCaptureHide()) {
		return EnqueueRetreat();  // hide at base until enough captured units are gone
	}
	return DefaultMakeTask(unit);
}

void CMilitaryManager::AbortTask(IUnitTask* task)
{
	DequeueTask(task, false);
}

void CMilitaryManager::DoneTask(IUnitTask* task)
{
	DequeueTask(task, true);
}

void CMilitaryManager::FallbackTask(CCircuitUnit* unit)
{
}

void CMilitaryManager::MakeDefence(const AIFloat3& pos)
{
	int index = circuit->GetMetalManager()->FindNearestCluster(pos);
	if (index >= 0) {
		MakeDefence(index, pos);
	}
}

void CMilitaryManager::MakeDefence(int cluster)
{
	MakeDefence(cluster, circuit->GetMetalManager()->GetClusters()[cluster].position);
}

void CMilitaryManager::MakeDefence(int cluster, const AIFloat3& pos, CCircuitDef* sightDef, bool isFirstMex)
{
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	if (terrainMgr->IsZoneAlly(pos)) {
		return;
	}

	CMetalManager* mm = circuit->GetMetalManager();
	CEconomyManager* em = circuit->GetEconomyManager();
	const float maxCost = GetDefenceCap();
	CDefenceMatrix::SDefPoint* closestPoint = nullptr;
	CDefenceMatrix::SDefPoint* geoPoint = nullptr;
	float minDist = std::numeric_limits<float>::max();
	std::vector<CDefenceMatrix::SDefPoint>& points = defence->GetDefPoints(cluster);
	for (CDefenceMatrix::SDefPoint& defPoint : points) {
		// A vent's point serves only that vent (our geo, its job, a sighting there): not the cluster's sweep,
		// and a vent's towers never spill over to the mex points
		if (defPoint.isGeo) {
			if (defPoint.position.SqDistance2D(pos) < SQUARE(SQUARE_SIZE * 16)) {
				geoPoint = &defPoint;
			}
			continue;
		}
		if (defPoint.cost < maxCost) {
			float dist = defPoint.position.SqDistance2D(pos);
			if ((closestPoint == nullptr) || (dist < minDist)) {
				closestPoint = &defPoint;
				minDist = dist;
			}
		}
	}
	if (geoPoint != nullptr) {
		closestPoint = (geoPoint->cost < maxCost) ? geoPoint : nullptr;
	}
	if (closestPoint == nullptr) {
		return;
	}
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	// NOTE: circuit->GetTerrainManager()->IsWaterSector(pos) checks whole sector
	//       but water recognized as height < 0
	bool isWater = circuit->GetTerrainManager()->IsDeepWaterAt(pos);
	std::vector<CCircuitDef*>& defenders = isWater ? waterDefenders : landDefenders;

	// porcupine.own_clusters (the sweeps skip the rest already). A vent's point is asked only for our geo there,
	// or a sighting at it: never someone else's. A first mex job's cluster may have no owner yet
	if (!closestPoint->isGeo && !IsOurCluster(cluster, isFirstMex)) {
		return;
	}

	// Front-line porc. A first mex job books only the preventive roll: porc mode waits for the mex (its chain).
	// porcupine.porc_mode false: never, every cluster gets its preventive roll only
	bool isPorc = prevent.isPorcMode && !isFirstMex && (mm->GetMaxIncome() > mm->GetAvgIncome() + 1.f);
	if (isPorc) {
		const float income = (mm->GetAvgIncome() + mm->GetMaxIncome()) * 0.5f;
		int spotId = mm->FindNearestSpot(pos);
		isPorc = mm->GetSpots()[spotId].income > income;
	}
	if (prevent.isPorcMode && !isPorc && !isFirstMex) {
		unsigned threatCount = 0;
		CThreatMap* threatMap = circuit->GetThreatMap();
		const CMetalData::Clusters& clusters = mm->GetClusters();
		const CMetalData::Metals& spots = mm->GetSpots();
		const CMetalData::ClusterGraph& clusterGraph = mm->GetClusterGraph();
		CMetalData::ClusterGraph::Node node = clusterGraph.nodeFromId(cluster);
		CMetalData::ClusterGraph::IncEdgeIt edgeIt(clusterGraph, node);
		for (; edgeIt != lemon::INVALID; ++edgeIt) {
			int idx0 = clusterGraph.id(clusterGraph.oppositeNode(node, edgeIt));
			if (mm->IsClusterFinished(idx0)) {
				continue;
			}
			// check if there is enemy neighbor
			for (int idx : clusters[idx0].idxSpots) {
				if (threatMap->GetAllThreatAt(spots[idx].position) > THREAT_MIN * 2) {
					threatCount++;
					break;
				}
			}
			if (threatCount >= 2) {  // if 2 nearby clusters are a threat
				isPorc = true;
				break;
			}
		}
	}
	// A sighting on a half-taken cluster stays preventive below 10 m/s, as the mex chain only porcs those above it
	if (isPorc && (sightDef != nullptr) && !mm->IsClusterQueued(cluster) && !mm->IsClusterFinished(cluster)
		&& (std::min(em->GetAvgMetalIncome(), em->GetAvgEnergyIncome()) * em->GetEcoFactor() <= 10.f))
	{
		isPorc = false;
	}
	if (!isPorc) {
		for (IBuilderTask* t : builderMgr->GetTasks(IBuilderTask::BuildType::DEFENCE)) {
			if ((t->GetTarget() == nullptr) && (t->GetNextTask() != nullptr) && IsPointTask(*closestPoint, t->GetTaskPos())) {
				CallOffDefence(t);
				break;
			}
		}
	}
	bool isAirSlot = false;  // a flying enemy was sighted: the first slot is prevent.airDef
	unsigned num = std::min<unsigned>(isPorc ? defenders.size() : GetPreventCount(cluster, sightDef, isAirSlot), defenders.size());

	const AIFloat3 backPos = GetBackPos(closestPoint->position);

	// The towers it gets today, in order. choke.enable may send some of them to a choke of its pocket instead
	CEnemyManager* enemyMgr = circuit->GetEnemyManager();
	const int frame = circuit->GetLastFrame();
	std::vector<CCircuitDef*> picked;
	const CCircuitDef* plannedDef = sensorPlanner->GetPlannedDef();
	for (unsigned i = 0; i < num; ++i) {
		CCircuitDef* defDef = (isAirSlot && (i == 0) && prevent.airDef->IsAvailable(frame)) ? prevent.airDef : defenders[i];
		// aa_turret on: its picker places every AA turret, so the list's AA slots are skipped
		if (!defDef->IsAvailable(frame) || (defDef == plannedDef)
			|| (defDef->IsRoleAA() && (IsAAPickerOn() || (enemyMgr->GetEnemyCost(ROLE_TYPE(AIR)) < 1.f))))
		{
			continue;
		}
		picked.push_back(defDef);
	}
	const CChokeDefence::SPlan plan = chokeDefence->Plan(cluster, closestPoint, picked, maxCost, sightDef != nullptr);
	const CChokeMap* chokeMap = circuit->GetChokeMap();
	const bool isSpot = chokeMap->GetConfig().isSpot && chokeMap->IsReady() && !closestPoint->isGeo;
	CSpotScorer::SGoal clusterGoal;
	clusterGoal.asset = closestPoint->position;
	// Preventive towers: the roll is the cluster's total over its mex points (towers of porc mode count too), not
	// each point's. Asked once per finished mex, sighting and sweep visit, every point of a cluster got the count
	float clusterCap = maxCost;
	if (!isPorc && !closestPoint->isGeo) {
		float clusterCost = 0.f;
		for (const CDefenceMatrix::SDefPoint& p : points) {
			if (!p.isGeo) {
				clusterCost += p.cost;
			}
		}
		float preventCost = 0.f;
		for (const CCircuitDef* d : picked) {
			preventCost += d->GetCostM();
		}
		// porcupine.ally_cover: the larger of what the shared matrix booked (queued and built on points, by every
		// Wires ally) and every tower near the cluster (off-point ones and other allies' too): never both. Only
		// looked up when the booked towers fall short of the roll
		if (preventCost > clusterCost) {
			clusterCost = std::max(clusterCost, GetBuiltCoverCost(cluster, isWater));
		}
		// QueueTowers stops at a tower that brings the point's list total to the cap: + 1 lets one that just fills it go
		clusterCap = std::min(maxCost, closestPoint->cost + std::max(preventCost - clusterCost, 0.f) + 1.f);
	}
	QueueTowers(closestPoint, plan.clusterList, clusterCap, isPorc, isSpot ? &clusterGoal : nullptr);
	// NOTE: The chain abort above leaves a choke's chain: other points of the pocket may still be in porc mode
	if (plan.chokePoint != nullptr) {
		CSpotScorer::SGoal chokeGoal;
		chokeGoal.type = CSpotScorer::GoalType::CHOKE;
		chokeGoal.choke = plan.choke;
		chokeGoal.innerRegion = plan.innerRegion;
		QueueTowers(plan.chokePoint, plan.chokeList, plan.chokeCap, isPorc, isSpot ? &chokeGoal : nullptr);
	}

	if (isFirstMex) {
		return;  // sensors wait for the mex
	}

	// Build sensors
	auto checkSensor = [this, &backPos, builderMgr](IBuilderTask::BuildType type, CCircuitDef* cdef, float range) {
		// One of its type within range, or a static one of any type whose view holds all of cdef's (an Advanced Radar)
		auto radiusOf = [type](CCircuitDef* d) {
			return (type == IBuilderTask::BuildType::RADAR) ? d->GetDef()->GetRadarRadius() : d->GetDef()->GetSonarRadius();
		};
		const float radius = radiusOf(cdef);
		const int frame = circuit->GetLastFrame();
		bool isBuilt = false;
		for (const auto& kv : circuit->GetFriendlyUnits()) {
			CCircuitDef* udef = kv.second->GetCircuitDef();
			const float sqDist = kv.second->GetPos(frame).SqDistance2D(backPos);
			if (((udef == cdef) && (sqDist < SQUARE(range)))
				|| (!udef->IsMobile() && (radiusOf(udef) > radius) && (sqDist < SQUARE(radiusOf(udef) - radius))))
			{
				isBuilt = true;
				break;
			}
		}
		if (!isBuilt) {
			const IBuilderTask* task = nullptr;
			const float qdist = SQUARE(range);
			for (const IBuilderTask* t : builderMgr->GetTasks(type)) {
				if (backPos.SqDistance2D(t->GetTaskPos()) < qdist) {
					task = t;
					break;
				}
			}
			if (task == nullptr) {
				builderMgr->EnqueueTask(IBuilderTask::Priority::NORMAL, cdef, backPos, type);
			}
		}
	};
	// radar (choke.radar.enable: the radar planner places them all)
	if (!chokeMap->GetConfig().isRadar && (radarDef != nullptr) && radarDef->IsAvailable(frame)
		&& (radarDef->GetCostM() < maxCost))
	{
		const float range = radarDef->GetDef()->GetRadarRadius() / (isPorc ? 4.f : SQRT_2);
		checkSensor(IBuilderTask::BuildType::RADAR, radarDef, range);
	}
	// sonar
	if (isWater && (sonarDef != nullptr) && sonarDef->IsAvailable(frame) && (sonarDef->GetCostM() < maxCost)) {
		checkSensor(IBuilderTask::BuildType::SONAR, sonarDef, sonarDef->GetDef()->GetSonarRadius());
	}
}

float CMilitaryManager::GetDefenceCap() const
{
	CEconomyManager* em = circuit->GetEconomyManager();
	const float metalIncome = std::min(em->GetAvgMetalIncome(), em->GetAvgEnergyIncome()) * em->GetEcoFactor();
	return MIN_BUILD_SEC * amountFactor * metalIncome;
}

void CMilitaryManager::UpdateTurretBudget()
{
	STurretBudget& b = turretBudget;
	const int frame = circuit->GetLastFrame();
	CEconomyManager* em = circuit->GetEconomyManager();
	const float pull = std::min(em->GetPullMtoS(), 1.f);
	if (frame >= b.curveFrame) {
		b.curveFrame = frame + FRAMES_PER_SEC * 10;
		// budget.mex: ally-team finished mexes over all metal spots, as prevent_mex (MarkAllyMexes walks every spot)
		if (!b.mexCurve.empty()) {
			CMetalManager* mm = circuit->GetMetalManager();
			mm->MarkAllyMexes();
			const size_t spotCount = mm->GetSpots().size();
			b.mexX = (spotCount > 0) ? float(mm->GetMexCount()) / spotCount : 0.f;
			b.mexMult = utils::eval_curve(b.mexCurve, b.mexX);
		}
		// budget.army: our finished account turrets' metal over our army's (no army: over 1 metal, so a turret with
		// no army behind it already takes the curve's end); x1 before budget.army_since
		if (!b.armyCurve.empty()) {
			float turrets = 0.f;
			for (const auto& kv : circuit->GetTeamUnits()) {
				const CCircuitDef* cdef = kv.second->GetCircuitDef();
				if (IsAccountTurret(cdef) && !kv.second->GetUnit()->IsBeingBuilt()) {
					turrets += cdef->GetCostM();
				}
			}
			b.armyX = turrets / std::max(armyCost, 1.f);
			b.armyMult = (frame >= b.armySince) ? utils::eval_curve(b.armyCurve, b.armyX) : 1.f;
		}
		// budget.army_ratio: known enemy army metal per enemy team over ours, the x of economy.ms_pull_army (no army
		// of ours: the curve's last point); x1 before budget.army_ratio_since and while no enemy army is known
		if (!b.ratioCurve.empty()) {
			float enemyPerTeam = 0.f, ours = 0.f;
			b.ratioX = (frame >= b.ratioSince) ? GetEnemyArmyRatio(enemyPerTeam, ours) : -1.f;
			b.ratioMult = (b.ratioX >= 0.f) ? utils::eval_curve(b.ratioCurve, b.ratioX) : 1.f;
		}
	}
	const float rate = b.share * em->GetAvgMetalIncome() * pull * b.mapMult * b.mexMult * b.armyMult
			* b.ratioMult;  // metal/s
	b.rate = rate;
	if ((b.askFrame >= 0) && (frame - b.askFrame > FRAMES_PER_SEC * 120)) {
		b.askCost = 0.f;  // nobody waiting asked lately
		b.askFrame = -1;
	}
	if (b.frame >= 0) {
		const float cap = std::max(rate * b.bankSec, b.askCost);
		if (b.balance < cap) {
			b.balance = std::min(b.balance + rate * float(frame - b.frame) / FRAMES_PER_SEC, cap);
		}
	}
	b.frame = frame;
	if (b.logFrame < 0) {
		b.logFrame = frame + FRAMES_PER_SEC * 60;
	} else if (frame >= b.logFrame) {
		b.logFrame = frame + FRAMES_PER_SEC * 60;
		std::string spent;
		float total = 0.f;
		for (int i = 0; i < static_cast<int>(TurretSpend::_SIZE_); ++i) {
			if (b.spent[i] > 0.f) {
				spent += std::string(spent.empty() ? "" : ", ") + GetSpendName(i) + " " + utils::int_to_string(int(b.spent[i]));
				total += (i == static_cast<int>(TurretSpend::PREVENT)) ? 0.f : b.spent[i];
			}
			b.spent[i] = 0.f;
		}
		circuit->DLOG("TURRET BUDGET %.0f m (%.2f m/s = %.2f x %.1f income x ms_pull %.2f x map %.2f x mex %.2f (%.0f%%)"
				" x army %.2f (turrets %.2f x army) x army_ratio %.2f (enemy/ours %.2f)), last minute charged %.0f,"
				" refunded %.0f, lost %.0f (paid back %.0f), mexes lost %i (paid %.0f), crowd credit %.0f: %s", b.balance,
				rate, b.share, em->GetAvgMetalIncome(), pull, b.mapMult, b.mexMult, b.mexX * 100.f, b.armyMult, b.armyX,
				b.ratioMult, std::min(b.ratioX, 99.f), total, b.refunded, b.lost, b.lossPaid, b.mexesLost,
				b.mexesLost * b.mexLoss, b.crowdCredit, spent.empty() ? "nothing" : spent.c_str());
		b.refunded = b.lost = b.lossPaid = b.crowdCredit = 0.f;
		b.mexesLost = 0;
	}
}

bool CMilitaryManager::CanAffordTurret(float cost)
{
	UpdateTurretBudget();
	STurretBudget& b = turretBudget;
	if (b.balance >= cost) {
		return true;
	}
	b.askCost = std::max(b.askCost, cost);
	b.askFrame = circuit->GetLastFrame();
	return false;
}

void CMilitaryManager::ChargeTurret(CBDefenceTask* task)
{
	task->SetCharge(0.f, static_cast<int>(turretSpend));  // who asked, for every tower (TURRET dropped, cornered)
	CCircuitDef* def = task->GetBuildDef();
	if (!IsAccountTurret(def)) {
		return;  // a shield, storage, caretaker, radar, Claw mine, missile, turret.not_defence or anti-air only
	}
	UpdateTurretBudget();
	STurretBudget& b = turretBudget;
	// turret.enemy_line_budget: an order on the enemy line is charged that share of its cost (a TurretScope's mod)
	const float cost = def->GetCostM() * turretChargeMod;
	b.spent[static_cast<int>(turretSpend)] += cost;
	if (turretSpend == TurretSpend::PREVENT) {
		return;  // free
	}
	b.balance -= cost;
	task->SetCharge(cost, static_cast<int>(turretSpend));
	if ((turretSpend != TurretSpend::OTHER) && (turretSpend != TurretSpend::CORNERED)
		&& (turretSpend != TurretSpend::RAID) && (turretSpend != TurretSpend::GUARD))
	{
		b.askCost = 0.f;  // a waiting spender got its tower (the others never wait)
		b.askFrame = -1;
	}
}

const char* CMilitaryManager::GetSpendName(int spend)
{
	static const char* names[] = {"other", "porc", "prevent (free)", "picker", "cornered", "base", "guard", "escort", "hub",
			"creep", "raid", "heavy", "arty", "silo"};
	return ((spend >= 0) && (spend < static_cast<int>(TurretSpend::_SIZE_))) ? names[spend] : "?";
}

void CMilitaryManager::RefundTurret(CBDefenceTask* task)
{
	const float charged = task->GetCharged();
	if (charged <= 0.f) {
		return;
	}
	STurretBudget& b = turretBudget;
	b.balance += charged;
	b.refunded += charged;
	task->SetCharge(0.f, task->GetSpend());
}

std::optional<CTurretPicker::STurretNear> CMilitaryManager::RefuseSameTurret(const CCircuitDef* def, const AIFloat3& pos,
		const char* caller)
{
	const auto same = turretPicker->FindSameTurret(def, pos);
	if (same) {
		circuit->DLOG("TURRET %s: no %s at (%.0f, %.0f), %s within %.0f at (%.0f, %.0f)", caller, def->GetDef()->GetName(),
				pos.x, pos.z, same->whose, turretPicker->GetConfig().sameRadius, same->pos.x, same->pos.z);
	}
	return same;
}

bool CMilitaryManager::RefuseTurret(const CCircuitDef* def, const AIFloat3& pos, const char* caller)
{
	return RefuseSameTurret(def, pos, caller) || turretPicker->RefuseCrowdedLight(def, pos, caller);
}

float CMilitaryManager::CreditTurret(float metal)
{
	UpdateTurretBudget();
	STurretBudget& b = turretBudget;
	const float cap = std::max(b.rate * b.bankSec, b.askCost);  // as UpdateTurretBudget fills it
	const float credit = std::max(std::min(metal, cap - b.balance), 0.f);
	b.balance += credit;
	b.crowdCredit += credit;
	return credit;
}

AIFloat3 CMilitaryManager::GetBackPos(const AIFloat3& pos) const
{
	AIFloat3 backPos = pos + (circuit->GetSetupManager()->GetBasePos() - pos).Normalize2D() * SQUARE_SIZE * 16;
	CTerrainManager::CorrectPosition(backPos);
	return backPos;
}

void CMilitaryManager::QueueTowers(CDefenceMatrix::SDefPoint* point, const std::vector<CCircuitDef*>& towers, float cap,
		bool isPorc, const CSpotScorer::SGoal* goal)
{
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	CEconomyManager* em = circuit->GetEconomyManager();
	AIFloat3 backPos = GetBackPos(point->position);  // support towers
	float totalCost = .0f;
	IBuilderTask* parentTask = nullptr;
	std::set<int> usedSpots;  // this call's (a chained task isn't in the task lists yet)
	bool isCrowded = false;  // turret.crowd_count: refused once, every light tower of this call is (the crowd can't shrink)
	// A choke point's list (its share of its pocket's towers) is walked again while its cap has room; there a tower
	// that brings the total exactly to the cap still goes, so the one-tower floor of a choke's share is met
	const bool isPooled = (point->chokeId >= 0);
	const int copies = isPooled ? POOL_COPIES : 1;
	// porcupine.budget: porc-mode towers wait for the turret account (the sweep comes back for the rest); preventive
	// ones are free
	TurretScope scope(this, isPorc ? TurretSpend::PORC : TurretSpend::PREVENT);
	// turret.crowd_count: the metal booked for towers refused for their crowd goes back once that crowd is gone
	// (light turrets lost), or it would keep the point short of its budget for the rest of the game
	if ((point->crowdCost > 0.f) && !turretPicker->IsLightCrowded(point->position)) {
		point->cost = std::max(point->cost - point->crowdCost, 0.f);
		point->crowdCost = 0.f;
	}
	// turret.same_radius: and the metal of a tower refused for one of its type once that one is gone. Only by the AI
	// that booked it: another can't see its jobs not started yet
	auto& skips = point->sameSkips;
	const int teamId = circuit->GetTeamId();
	skips.erase(std::remove_if(skips.begin(), skips.end(), [&](const CDefenceMatrix::SDefPoint::SSameSkip& k) {
		if ((k.teamId != teamId) || turretPicker->FindSameTurret(circuit->GetCircuitDef(k.defId), k.pos)) {
			return false;
		}
		point->cost = std::max(point->cost - k.cost, 0.f);
		return true;
	}), skips.end());
	for (int copy = 0; copy < copies; ++copy) {
		const float copyStart = totalCost;
		for (CCircuitDef* defDef : towers) {
			// A grid consumer (Cerberus, Desolator, ...) only where a grid with enough energy is in pylon reach
			if (!em->IsGridReachable(defDef, point->position)) {
				continue;
			}
			float defCost = defDef->GetCostM();
			totalCost += defCost;
			if (totalCost <= point->cost) {
				continue;
			}
			if (isPooled ? (totalCost > cap) : (totalCost >= cap)) {
				// TODO: Auto-sort defenders by cost OR remove break?
				return;
			}
			AIFloat3 buildPos = defDef->IsAttacker() ? point->position : backPos;
			float shake = SQUARE_SIZE * 32;
			// An attacker that shoots the ground gets a scored spot (frozen there, so one waiting for the account below
			// gets the same spot next time)
			const AIFloat3 spot = ((goal != nullptr) && defDef->IsAttacker() && !defDef->IsRoleAA())
					? GetTowerSpot(point, defDef, *goal, usedSpots) : -RgtVector;
			if (utils::is_valid(spot)) {
				buildPos = spot;
				shake = 0.f;  // built where it was scored: a shake slides a ledge's tower down its slope
				backPos = GetBackPos(spot);  // the support towers after it cover it
			}
			// turret.same_radius: none by a tower of its type, and no wait for the account for it. Booked on the point
			// while that one stands, as a crowd's is, so a later visit doesn't queue the towers after it again;
			// sameSkips gives it back after
			if (RefuseSameTurret(defDef, buildPos, isPorc ? "porc" : "prevent")) {
				point->cost += defCost;
				skips.push_back({defDef->GetId(), circuit->GetTeamId(), buildPos, defCost});
				continue;
			}
			if (isPorc && IsAccountTurret(defDef) && (IsTurretEarly() || !CanAffordTurret(defCost))) {
				return;
			}
			point->cost += defCost;
			// turret.crowd_count: a preventive or porc light tower among enough light turrets isn't placed (the account
			// gets turret.crowd_credit instead). Asked once a call, though a pooled list is walked up to POOL_COPIES
			// times. It stays booked on the point while the crowd stands: the crowd paid for its slot, so a later visit
			// doesn't fill that metal with a second copy of the towers after it. point->crowdCost gives it back after
			if (turretPicker->IsLight(defDef) && (isCrowded
				|| (isCrowded = turretPicker->RefuseCrowdedLight(defDef, buildPos, isPorc ? "porc" : "prevent"))))
			{
				point->crowdCost += defCost;
				continue;
			}
			// Porc towers go in a chain, one after another. Preventive ones are queued each on its own, because the
			// chain abort in MakeDefence cancels any unstarted chain outside porc mode, and would re-queue them on
			// every call
			const bool isFirst = !isPorc || (parentTask == nullptr);
			IBuilderTask* task = builderMgr->EnqueueTask(IBuilderTask::Priority::HIGH, defDef, buildPos,
					IBuilderTask::BuildType::DEFENCE, defCost, shake, isFirst);
			if (isPorc) {
				if (parentTask != nullptr) {
					parentTask->SetNextTask(task);
				}
				parentTask = task;
			}
		}
		if (totalCost == copyStart) {
			return;  // nothing on the list is in reach of a grid
		}
	}
}

bool CMilitaryManager::IsSpotTaken(const AIFloat3& pos) const
{
	bool isQueued = false;
	circuit->GetBuilderManager()->ForEachQueuedTower([&isQueued, &pos](IBuilderTask* t) {
		isQueued = isQueued || (t->GetTaskPos().SqDistance2D(pos) < SQUARE(SQUARE_SIZE));
	});
	if (isQueued) {
		return true;
	}
	COOAICallback* clb = circuit->GetCallback();
	for (int id : clb->GetFriendlyUnitIdsIn(pos, SQUARE_SIZE * 8)) {  // the spot's shake
		CCircuitDef* cdef = (id != -1) ? circuit->GetCircuitDef(clb->Unit_GetDefId(id)) : nullptr;
		if ((cdef != nullptr) && !cdef->IsMobile() && cdef->IsAttacker()) {
			return true;
		}
	}
	return false;
}

AIFloat3 CMilitaryManager::GetTowerSpot(CDefenceMatrix::SDefPoint* point, CCircuitDef* defDef,
		const CSpotScorer::SGoal& goal, std::set<int>& used)
{
	std::vector<CDefenceMatrix::SSpot>& spots = point->spots;
	const int frame = circuit->GetLastFrame();
	int index = -1;  // a spot that failed, scored again
	bool isGivenUp = false;
	for (int i = 0; i < (int)spots.size(); ++i) {
		const CDefenceMatrix::SSpot& spot = spots[i];
		if ((spot.def != defDef) || (used.count(i) > 0)) {
			continue;
		}
		if (spot.isFrozen) {
			if (!IsSpotTaken(spot.pos)) {
				used.insert(i);
				return spot.pos;
			}
		} else if ((spot.failures >= 2) && (frame < spot.failFrame + SPOT_GIVE_UP)) {
			isGivenUp = true;
		} else {
			index = i;
		}
	}
	if (isGivenUp) {
		return -RgtVector;
	}
	const AIFloat3 pos = spotScorer->FindSpot(defDef, goal, circuit->GetChokeMap()->GetConfig().spotRadius);
	if (utils::is_valid(pos)) {
		if (index < 0) {
			index = spots.size();
			spots.push_back({defDef, pos});
		}
		spots[index].pos = pos;
		spots[index].isFrozen = true;
		used.insert(index);
	}
	return pos;
}

void CMilitaryManager::CallOffDefence(IBuilderTask* task)
{
	isCallingOff = true;
	circuit->GetBuilderManager()->AbortTask(task);
	isCallingOff = false;
}

bool CMilitaryManager::IsPointTask(const CDefenceMatrix::SDefPoint& point, const AIFloat3& taskPos) const
{
	return std::min(point.position.SqDistance2D(taskPos), point.GetSpotSqDist(taskPos)) < SQUARE(SQUARE_SIZE);
}

void CMilitaryManager::SweepByTraffic()
{
	CMetalManager* mm = circuit->GetMetalManager();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	const float maxCost = GetDefenceCap();
	auto isWanted = [&](int cluster, const CDefenceMatrix::SDefPoint& point) {
		return mm->IsClusterHeld(cluster) && !point.isGeo && (point.cost < maxCost)
				&& !terrainMgr->IsZoneAlly(point.position) && IsOurCluster(cluster);
	};
	for (int round = 0; round < 2; ++round) {
		while (sweepIdx < sweepOrder.size()) {
			const std::pair<int, unsigned> next = sweepOrder[sweepIdx++];
			const CDefenceMatrix::SDefPoint& point = defence->GetDefPoints(next.first)[next.second];
			if (isWanted(next.first, point)) {
				MakeDefence(next.first, point.position);
				return;
			}
		}
		// Every point visited: a new round, scored once as it starts
		const CChokeMap* chokeMap = circuit->GetChokeMap();
		const CMetalData::Clusters& clusters = mm->GetClusters();
		std::vector<std::pair<int, unsigned>> wanted;
		std::vector<AIFloat3> positions;
		for (unsigned cluster = 0; cluster < clusters.size(); ++cluster) {
			const std::vector<CDefenceMatrix::SDefPoint>& points = defence->GetDefPoints(cluster);
			for (unsigned i = 0; i < points.size(); ++i) {
				if (isWanted(cluster, points[i])) {
					wanted.push_back({(int)cluster, i});
					positions.push_back(points[i].position);
				}
			}
		}
		const std::vector<float> uncovered = spotScorer->GetUncovered(chokeMap->GetMainDef(), positions,
				chokeMap->GetConfig().spotRadius);
		std::vector<std::pair<float, std::pair<int, unsigned>>> scored;
		for (size_t k = 0; k < wanted.size(); ++k) {
			const CChokeMap::SPointInfo* info = chokeMap->GetPointInfo(wanted[k].first, wanted[k].second);
			const float income = (info != nullptr) ? info->income : clusters[wanted[k].first].income;
			scored.push_back({uncovered[k] * income, wanted[k]});
		}
		std::stable_sort(scored.begin(), scored.end(), [](const std::pair<float, std::pair<int, unsigned>>& a,
				const std::pair<float, std::pair<int, unsigned>>& b) {
			return a.first > b.first;
		});
		sweepOrder.clear();
		for (const auto& kv : scored) {
			sweepOrder.push_back(kv.second);
		}
		sweepIdx = 0;
		if (sweepOrder.empty()) {
			return;
		}
	}
}

bool CMilitaryManager::IsOurCluster(int cluster, bool isFreeOurs) const
{
	if (!prevent.isOwnOnly || (circuit->GetAllyTeam()->GetSize() <= 1)) {
		return true;
	}
	CMetalManager* mm = circuit->GetMetalManager();
	mm->MarkAllyMexes();  // the owner is as of the last mark
	const int owner = mm->GetClusterOwner(cluster);
	return (owner == circuit->GetTeamId()) || (isFreeOurs && (owner < 0));
}

float CMilitaryManager::GetBuiltCoverCost(int cluster, bool isWater) const
{
	if (!prevent.isAllyCover || (circuit->GetAllyTeam()->GetSize() <= 1)) {
		return 0.f;
	}
	const std::vector<CDefenceMatrix::SDefPoint>& points = defence->GetDefPoints(cluster);
	const CCircuitDef::RangeType rangeType = isWater ? CCircuitDef::RangeType::WATER : CCircuitDef::RangeType::LAND;
	const int frame = circuit->GetLastFrame();
	float cost = 0.f;
	circuit->UpdateFriendlyUnits();
	for (const auto& kv : circuit->GetFriendlyUnits()) {
		CAllyUnit* ally = kv.second;
		const CCircuitDef* adef = ally->GetCircuitDef();
		// Its weapon's real reach, halved for a long-ranged static, as the threat map's cover layer
		// (CThreatMap::PrepareCover); turret.not_defence statics aren't turrets. Unlike that layer, nanoframes and
		// stunned towers count: the matrix books a tower once queued, and a stun mid-raid mustn't leave a spare one
		if ((adef == nullptr) || !turretPicker->IsDefence(adef) || !(isWater ? adef->HasAntiWater() : adef->HasAntiLand())) {
			continue;
		}
		float range = adef->GetMaxRange(rangeType);
		if (range <= 0.f) {
			continue;
		}
		if (adef->GetMaxRange() > 1000.f) {
			range /= 2;
		}
		const AIFloat3& pos = ally->GetPos(frame);
		for (const CDefenceMatrix::SDefPoint& p : points) {
			if (!p.isGeo && (p.position.SqDistance2D(pos) < SQUARE(range))) {
				cost += adef->GetCostM();
				break;
			}
		}
	}
	return cost;
}

float CMilitaryManager::GetPreventBase() const
{
	// quota.raid_defence outnumbered by raiders on our ground, and a minute after: more free towers on new rolls
	return raidDefence->IsPreventCut(circuit->GetLastFrame()) ? raidDefence->GetConfig().siegePrevent : prevent.base;
}

unsigned CMilitaryManager::GetPreventCount(int cluster, CCircuitDef* sightDef, bool& outIsAir)
{
	// Preventive towers for a cluster outside porc mode (see SPrevent)
	if ((cluster < 0) || (cluster >= (int)preventRolls.size())) {  // before Init
		outIsAir = false;
		return (unsigned)GetPreventBase();
	}
	SPreventRoll& roll = preventRolls[cluster];
	const int frame = circuit->GetLastFrame();
	const bool isFirst = (roll.count < 0);
	const bool isTimer = !isFirst && (frame >= roll.rollFrame + prevent.rerollFrames);
	// aa_turret on: no prevent_air tower, a flier sighting raises the count with ordinary towers only
	outIsAir = (sightDef != nullptr) && sightDef->IsAbleToFly() && (prevent.airDef != nullptr) && !IsAAPickerOn();
	if (!isFirst && !isTimer && (sightDef == nullptr)) {
		return roll.count;
	}

	CMetalManager* mm = circuit->GetMetalManager();
	mm->MarkAllyMexes();  // GetMexCount is as of the last mark
	const size_t spotCount = mm->GetSpots().size();
	const float mexX = (spotCount > 0) ? float(mm->GetMexCount()) / spotCount : 0.f;
	const float mexMult = utils::eval_curve(prevent.mexCurve, mexX);
	UpdateTurretBudget();  // porcupine.budget.army: free towers slow with the account's own
	const float armyMult = turretBudget.armyMult;
	const float base = GetPreventBase();
	const float chance = base * prevent.mapMult * mexMult * armyMult;
	const float whole = std::floor(chance);
	// One throw per cluster: fresh dice on every re-roll and sighting, with towers never called off, gave nearly
	// every cluster the best of many throws. Shared by the ally team, so a new owner rolls the same count
	const float dice = mm->GetClusterDice(cluster);
	int count = std::min(int(whole) + ((dice < chance - whole) ? 1 : 0), 64);
	const int prevCount = roll.count;
	if ((sightDef != nullptr) && !isFirst) {
		count = std::max(count, prevCount);  // a sighting only raises it: being raided must not lower the defence
	}
	roll.count = count;
	roll.rollFrame = frame;

	const char* why = (sightDef != nullptr) ? "sight" : isFirst ? "first" : "timer";
	circuit->DLOG("PREVENT cluster %i (%s%s%s): %.2f x map %.2f (%.0f) x mex %.2f (%.0f%%) x army %.2f = %.2f, dice %.2f"
			" -> %i (was %i)%s",
			cluster, why, (sightDef != nullptr) ? " " : "", (sightDef != nullptr) ? sightDef->GetDef()->GetName() : "",
			base, prevent.mapMult, prevent.mapX, mexMult, mexX * 100.f, armyMult, chance, dice, count, prevCount,
			outIsAir ? ", air: first slot is prevent_air" : "");
	return count;
}

void CMilitaryManager::UpdatePreventSight()
{
	// Sightings: an enemy in LOS that can hit ground (air included, no cost floor: even a Flea kills a mex), within
	// mex LOS of a finished mex of ours, makes that mex's cluster roll (raise only) and defend at that mex, at most
	// once per prevent_reroll[1] s since its last roll or sighting. Half-taken clusters count. Polled, not on
	// EnemyEnterLOS: that fires once on entering the ally team's LOS, so a raider seen at the front that walks on to
	// a rear mex inside our LOS would never fire again. porcupine.own_clusters, team games: the mexes are every ally's
	// in the clusters we own (no one else answers for those), and none of ours elsewhere (the owner answers)
	struct SSighted {
		AIFloat3 pos;
		CCircuitDef* cdef;
	};
	static std::vector<SSighted> sighted;  // NOTE: micro-opt
	sighted.clear();
	for (const auto& kv : circuit->GetEnemyManager()->GetEnemyUnits()) {
		const CEnemyUnit* enemy = kv.second;
		CCircuitDef* edef = enemy->GetCircuitDef();
		if (!enemy->IsInLOS() || enemy->IsFake() || (edef == nullptr) || !edef->IsMobile()
			|| ((edef->GetThreatRange(CCircuitDef::ThreatType::LAND) <= 0)
				&& (edef->GetThreatRange(CCircuitDef::ThreatType::WATER) <= 0)))
		{
			continue;
		}
		sighted.push_back({enemy->GetPos(), edef});
	}
	if (sighted.empty()) {
		return;
	}

	CMetalManager* mm = circuit->GetMetalManager();
	CEconomyManager* em = circuit->GetEconomyManager();
	CCircuitDef* mexDef = em->GetMexDef();
	const float sqLos = SQUARE((mexDef != nullptr) ? mexDef->GetLosRadius() : 0.f);
	const int frame = circuit->GetLastFrame();
	const int teamId = circuit->GetTeamId();
	const bool isAllyMexes = prevent.isOwnOnly && (circuit->GetAllyTeam()->GetSize() > 1);
	circuit->UpdateFriendlyUnits();
	for (const auto& kv : circuit->GetFriendlyUnits()) {
		CAllyUnit* unit = kv.second;
		CCircuitDef* udef = unit->GetCircuitDef();
		if (udef == nullptr) {
			continue;
		}
		// Geothermals too (porcupine.geo), ours only, by the nearest cluster as their vent's point is
		// (CDefenceMatrix::AddGeoPoints)
		const bool isGeo = prevent.isGeo && em->IsGeoDef(udef);
		if (!udef->IsMex() && !isGeo) {
			continue;
		}
		const bool isOurs = (unit->GetUnit()->GetTeam() == teamId);
		if (!isOurs && (isGeo || !isAllyMexes)) {
			continue;
		}
		const AIFloat3& mexPos = unit->GetPos(frame);
		int cluster = -1;
		if (isGeo) {
			cluster = mm->FindNearestCluster(mexPos);
		} else {
			const int spotId = mm->FindNearestSpot(mexPos);
			cluster = (spotId >= 0) ? mm->GetCluster(spotId) : -1;
		}
		if ((cluster < 0) || (cluster >= (int)preventRolls.size())) {
			continue;
		}
		SPreventRoll& roll = preventRolls[cluster];
		const int lastFrame = std::max(roll.sightFrame, (roll.count >= 0) ? roll.rollFrame : -1);
		if ((lastFrame >= 0) && (frame < lastFrame + prevent.sightFrames)) {
			continue;
		}
		for (const SSighted& s : sighted) {
			if (mexPos.SqDistance2D(s.pos) <= sqLos) {
				// A vent's point is ours whoever owns its cluster (MakeDefence)
				if (!unit->GetUnit()->IsBeingBuilt() && (isGeo || IsOurCluster(cluster))) {
					roll.sightFrame = frame;  // also when MakeDefence returns before rolling (ally zone, income cap)
					MakeDefence(cluster, mexPos, s.cdef);
				}
				break;
			}
		}
	}
}

void CMilitaryManager::AbortDefence(const CBDefenceTask* task)
{
	float defCost = task->GetBuildDef()->GetCostM();
	CDefenceMatrix::SDefPoint* point = defence->GetDefPoint(task->GetPosition(), defCost);
	if (point != nullptr) {
		if ((task->GetTarget() == nullptr) && (point->cost >= defCost)) {
			point->cost -= defCost;
		}
		// choke.spot.enable: a tower that failed before it started unfreezes its spot, and the scorer skips that ground
		// for a while. One the AI called off itself keeps its spot for when it is queued again. Builders lost or
		// chased off on the way fail a spot too, so the count starts again once 10 minutes pass without a failure
		const int frame = circuit->GetLastFrame();
		const bool isFailed = !isCallingOff && (task->GetTarget() == nullptr);
		for (CDefenceMatrix::SSpot& spot : point->spots) {
			if (isFailed && spot.isFrozen && (spot.pos.SqDistance2D(task->GetTaskPos()) < SQUARE(SQUARE_SIZE))) {
				spot.isFrozen = false;
				spot.failures = (frame < spot.failFrame + SPOT_GIVE_UP) ? spot.failures + 1 : 1;
				spot.failFrame = frame;
				spotScorer->MaskFailed(spot.pos);
				circuit->DLOG("CHOKE spot (%.0f, %.0f) for %s failed (%i)", spot.pos.x, spot.pos.z,
						task->GetBuildDef()->GetDef()->GetName(), spot.failures);
			}
		}
		IBuilderTask* next = task->GetNextTask();
		while (next != nullptr) {
			if (next->GetBuildDef() != nullptr) {
				defCost = next->GetBuildDef()->GetCostM();
			} else{
				defCost = next->GetCost();
			}
			if (point->cost >= defCost) {
				point->cost -= defCost;
			}
			next = next->GetNextTask();
		}
	}
}

bool CMilitaryManager::HasDefence(int cluster)
{
	const std::vector<CDefenceMatrix::SDefPoint>& points = defence->GetDefPoints(cluster);
	for (const CDefenceMatrix::SDefPoint& defPoint : points) {
		if ((defPoint.cost > .5f) && !defPoint.isGeo) {  // a vent's towers don't guard the mexes
			return true;
		}
	}
	return chokeDefence->IsDefendedAtChokes(cluster);  // choke.enable: the towers may be at its pocket's entrances
}

AIFloat3 CMilitaryManager::GetScoutPosition(CCircuitUnit* unit)
{
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	CMetalManager* metalMgr = circuit->GetMetalManager();
	STerrainMapArea* area = unit->GetArea();
//	const AIFloat3& pos = unit->GetPos(circuit->GetLastFrame());
//	const float minSqRange = SQUARE(unit->GetCircuitDef()->GetLosRadius());
	const CMetalData::Metals& spots = metalMgr->GetSpots();
	decltype(scoutIdx) prevIdx = scoutIdx;
	while (scoutIdx < scoutPath.size()) {
		int index = scoutPath[scoutIdx++];
		if (!metalMgr->IsMexInFinished(index)
			&& terrainMgr->CanMoveToPos(area, spots[index].position)
			/*&& (pos.SqDistance2D(spots[index].position) > minSqRange)*/)
		{
			return spots[index].position;
		}
	}
	scoutIdx = 0;
	while (scoutIdx < prevIdx) {
		int index = scoutPath[scoutIdx++];
		if (!metalMgr->IsMexInFinished(index)
			&& terrainMgr->CanMoveToPos(area, spots[index].position)
			/*&& (pos.SqDistance2D(spots[index].position) > minSqRange)*/)
		{
			return spots[index].position;
		}
	}
//	++scoutIdx %= scoutPath.size();
	return -RgtVector;
}

void CMilitaryManager::UpdateScoutSpots()
{
	const CMetalData::Metals& metals = circuit->GetMetalManager()->GetSpots();
	const std::vector<AIFloat3>& geos = circuit->GetEconomyManager()->GetGeoSpots();
	if ((scoutMetalCount == metals.size()) && (scoutSpots.size() == metals.size() + geos.size())) {
		return;
	}
	if (scoutMetalCount != metals.size()) {  // metal spots changed (not expected mid-game): start over
		scoutSpots.clear();
		scoutSeen.clear();
		scoutClaims.Clear();
		raidClaims.Clear();
		for (const CMetalData::SMetal& m : metals) {
			scoutSpots.push_back(m.position);
		}
		scoutMetalCount = metals.size();
	}
	// New vents only ever get appended, so the per-spot history of earlier spots is kept
	for (size_t i = scoutSpots.size() - scoutMetalCount; i < geos.size(); ++i) {
		scoutSpots.push_back(geos[i]);
	}
	scoutSeen.resize(scoutSpots.size(), -1);
	scoutClaims.Resize(scoutSpots.size());
	raidClaims.Resize(scoutSpots.size());
}

void CMilitaryManager::UpdateScoutSeen()
{
	UpdateScoutSpots();
	CMapManager* mapMgr = circuit->GetMapManager();
	const int frame = circuit->GetLastFrame();
	for (unsigned i = 0; i < scoutMetalCount; ++i) {
		if (mapMgr->IsInLOS(scoutSpots[i])) {
			scoutSeen[i] = frame;
		}
	}
}

bool CMilitaryManager::IsInEnemyZone(const AIFloat3& spot, float zone) const
{
	const AIFloat3& start = circuit->GetSetupManager()->GetStartPos();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	const AIFloat3 home = utils::is_valid(enemyHome) ? enemyHome
			: AIFloat3(terrainMgr->GetTerrainWidth() - start.x, start.y, terrainMgr->GetTerrainHeight() - start.z);
	return spot.distance2D(home) <= zone * spot.distance2D(start);
}

bool CMilitaryManager::IsScoutSpotOurs(unsigned idx) const
{
	if (idx < scoutMetalCount) {
		return circuit->GetMetalManager()->IsMexInFinished(idx);
	}
	bool isOurs = false;
	auto units = circuit->GetCallback()->GetFriendlyUnitsIn(scoutSpots[idx], SQUARE_SIZE * 4);
	for (springai::Unit* u : units) {
		if (u == nullptr) {
			continue;
		}
		CAllyUnit* ally = circuit->GetFriendlyUnit(u);
		if ((ally != nullptr) && circuit->GetEconomyManager()->IsGeoDef(ally->GetCircuitDef()) && !u->IsBeingBuilt()) {
			isOurs = true;
			break;
		}
	}
	utils::free_clear(units);
	return isOurs;
}

AIFloat3 CMilitaryManager::PickSpot(CCircuitUnit* unit, float safeThreat, const SSpotCfg& cfg, IFighterTask::FightType type,
		SSpotClaims& claims, SArrivalCount& count)
{
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	CMapManager* mapMgr = circuit->GetMapManager();
	CThreatMap* threatMap = circuit->GetThreatMap();
	CCircuitDef* cdef = unit->GetCircuitDef();
	STerrainMapArea* area = unit->GetArea();
	UpdateScoutSpots();
	const std::vector<AIFloat3>& spots = scoutSpots;
	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = unit->GetPos(frame);
	// A picker holds one claim: release its previous spot so re-picks don't reserve spots for nobody
	const ICoreUnit::Id unitId = unit->GetId();
	ReleaseSpot(claims, unitId);
	const AIFloat3& basePos = circuit->GetSetupManager()->GetBasePos();
	const float mapDiag = std::max(sqrtf(SQUARE(terrainMgr->GetTerrainWidth()) + SQUARE(terrainMgr->GetTerrainHeight())), 1.f);

	// Danger at a destination comes from known static defences only: mobile units will have moved by the
	// time the picker arrives, and the route/own-spot checks of its task handle them on the way.
	const bool isAir = cdef->IsAbleToFly();
	const bool isAmph = !isAir && cdef->IsAmphibious();
	// The raid view, as its task's reads and routes (CThreatMap::IsRaidView; air has none): raid_thr_mod and the
	// raid count weight
	const bool isRaidView = !isAir && CThreatMap::IsRaidView(unit);
	struct SDefence { AIFloat3 pos; float sqRange; float range; float threat; float count; };
	std::vector<SDefence> defences;
	// Points that mark where the enemy is: known enemy buildings and enemy groups
	std::vector<AIFloat3> anchors;
	// quota.<kind>_spot.mex: metal spots a known enemy mex stands on (finished or not); empty = no mex bonus. Only for a
	// picker that can shoot it: to a weaponless or anti-air-only scout a known mex is no better than any other spot
	CMetalManager* metalMgr = circuit->GetMetalManager();
	const bool isMexBonus = (cfg.mex > 0.f) && cdef->HasAntiLand();
	std::vector<bool> isEnemyMex(isMexBonus ? scoutMetalCount : 0, false);
	for (auto& kv : circuit->GetEnemyInfos()) {
		CEnemyInfo* enemy = kv.second;
		CCircuitDef* edef = enemy->GetCircuitDef();
		if (enemy->IsHidden() || (edef == nullptr) || edef->IsMobile()) {
			continue;
		}
		anchors.push_back(enemy->GetPos());
		if (!utils::is_valid(enemyHome) && edef->IsBuilder()) {
			enemyHome = enemy->GetPos();  // scout_spot.enemy_zone: its first factory
		}
		if (isMexBonus && edef->IsMex()) {
			const int idx = metalMgr->FindNearestSpot(enemy->GetPos());  // as MarkAllyMexes: idx < scoutMetalCount
			if (idx >= 0) {
				isEnemyMex[idx] = true;
			}
		}
		const float threat = enemy->GetThreat();
		const CEnemyUnit* data = enemy->GetData();
		const int rangeSq = isAir ? data->GetRange(CCircuitDef::ThreatType::AIR)
				: isAmph ? std::max(data->GetRange(CCircuitDef::ThreatType::LAND), data->GetRange(CCircuitDef::ThreatType::WATER))
				: data->GetRange(CCircuitDef::ThreatType::LAND);
		const float range = rangeSq * threatMap->GetSquareSize() * cfg.rangeMult;
		if ((threat > 0.f) && (range > 0.f) && !enemy->IsBeingBuilt()) {
			const float raidMod = isRaidView ? edef->GetRaidThrMod() : 1.f;  // x 1.f: the plain value exactly
			defences.push_back({enemy->GetPos(), SQUARE(range), range, threat * raidMod,
					isRaidView ? data->GetRaidCountWeight() : data->GetCountWeight()});
		}
	}
	for (const CEnemyManager::SEnemyGroup& group : circuit->GetEnemyManager()->GetEnemyGroups()) {
		if (!group.units.empty()) {
			anchors.push_back(group.pos);
		}
	}
	if (anchors.empty()) {
		// Nothing known yet: guess the enemy start is our start mirrored through the map centre
		const AIFloat3& start = circuit->GetSetupManager()->GetStartPos();
		anchors.push_back(AIFloat3(terrainMgr->GetTerrainWidth() - start.x, start.y, terrainMgr->GetTerrainHeight() - start.z));
	}
	// A raid group's safeThreat has its group size bonus: the defences get theirs too, as squad threat counts them
	const bool isSquad = IFighterTask::IsSquadThreat(unit);
	// Known static danger at the spot: 0 = no enemy defence covers it
	auto getDanger = [&](const AIFloat3& spot) {
		float danger = 0.f;
		float count = 0.f;
		for (const SDefence& d : defences) {
			const float sqDist = d.pos.SqDistance2D(spot);
			if (sqDist < d.sqRange) {
				danger += d.threat * (1.f - 0.5f * sqrtf(sqDist) / d.range);  // same falloff as the threat map
				count += d.count;
			}
		}
		if (isSquad) {
			danger *= threatMap->GetCountMod(count);
		}
		return danger;
	};
	auto isClaimed = [&](unsigned i) {
		return (claims.frame[i] >= 0) && (frame < claims.frame[i] + cfg.claimTime);
	};
	// Metal clusters another picker of this kind is heading to (ours was released above): no mex bonus there, so
	// pickers spread over the enemy's mexes instead of all going for the best one (a scout and a raid group may share)
	std::vector<bool> isClusterTaken(isMexBonus ? metalMgr->GetClusters().size() : 0, false);
	for (unsigned i = 0; i < isEnemyMex.size(); ++i) {
		const int cluster = metalMgr->GetCluster(i);  // -1 until clusterized
		if ((cluster >= 0) && isClaimed(i)) {
			isClusterTaken[cluster] = true;
		}
	}
	// A known enemy mex in a cluster nobody else is heading to, and not given up on for danger lately (blocked, plus
	// claim_time after the block ends): no bonus pulls pickers straight back to a mex mobile enemies guard
	auto isMexFree = [&](unsigned i) {
		if ((i >= isEnemyMex.size()) || !isEnemyMex[i] || (frame < claims.blocked[i] + cfg.claimTime)) {
			return false;
		}
		const int cluster = metalMgr->GetCluster(i);
		return (cluster < 0) || !isClusterTaken[cluster];
	};

	// <kind>_spot.enemy_zone: a first pass among the metal spots of the enemy's zone never seen, while there are any
	bool isZoneOnly = false;
	for (unsigned i = 0; (cfg.zone > 0.f) && !isZoneOnly && (i < scoutMetalCount); ++i) {
		isZoneOnly = (scoutSeen[i] < 0) && IsInEnemyZone(spots[i], cfg.zone);
	}
	// <kind>_spot.arrival: none of it where the picker is there look_sec before a matching enemy, all of it where it comes
	// that long after, and in between by the lead (half: level, or no route known)
	const IFighterTask* task = IFighterTask::IsOnFightTask(unit, type) ? static_cast<const IFighterTask*>(unit->GetTask())
			: nullptr;
	const CArrivalMap* map = ((cfg.arrival > 0.f) && (task != nullptr)) ? strategy->GetRunnerMap(task) : nullptr;
	// Best unclaimed spot, else the best claimed one (every safe spot is taken: share it)
	int bestIdx[2] = {-1, -1};  // [isClaimed]
	float bestScore[2] = {-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};
	int plainIdx[2] = {-1, -1};  // without the arrival term, for the log
	float plainScore[2] = {bestScore[0], bestScore[1]};
	// The zone's pass first; if no unclaimed spot of it passes, all spots
	for (int pass = isZoneOnly ? 0 : 1; (pass < 2) && (bestIdx[0] < 0) && (bestIdx[1] < 0); ++pass) {
		const bool isZonePass = (pass == 0);
		for (unsigned i = 0; i < spots.size(); ++i) {
			const AIFloat3& spot = spots[i];
			if (mapMgr->IsInLOS(spot)) {
				scoutSeen[i] = frame;
				continue;  // already watched
			}
			if ((frame < claims.blocked[i]) || !terrainMgr->CanMoveToPos(area, spot)) {
				continue;
			}
			// The zone's pass takes no claimed spot: two pickers don't share the last unseen one while others are free
			if (isZonePass && ((i >= scoutMetalCount) || (scoutSeen[i] >= 0) || isClaimed(i)
				|| !IsInEnemyZone(spot, cfg.zone)))
			{
				continue;
			}

			float minSqAnchor = std::numeric_limits<float>::max();
			for (const AIFloat3& a : anchors) {
				minSqAnchor = std::min(minSqAnchor, a.SqDistance2D(spot));
			}
			const float anchorDist = sqrtf(minSqAnchor);
			if (basePos.distance2D(spot) < cfg.homeRatio * anchorDist) {
				continue;  // our side of the map: much nearer our base than any sign of the enemy
			}
			const float enemyTerm = 1.f - std::min(anchorDist / mapDiag, 1.f);
			const float staleTerm = (scoutSeen[i] < 0) ? 1.f
					: std::min(float(frame - scoutSeen[i]) / std::max(cfg.staleTime, 1), 1.f);
			const float travelTerm = pos.distance2D(spot) / mapDiag;
			float score = cfg.enemy * enemyTerm + cfg.stale * staleTerm - cfg.travel * travelTerm;
			// A free enemy mex: a bonus that grows as the spot goes stale, as the stale term does. Just seen = no
			// bonus, so a scout doesn't bounce between two known mexes instead of looking around
			const float mexBonus = isMexFree(i) ? cfg.mex * staleTerm : 0.f;

			const int c = isClaimed(i) ? 1 : 0;
			// The costlier checks only for a spot that would become the best: same pick, far fewer checks
			if ((score + mexBonus <= bestScore[c]) || IsScoutSpotOurs(i)) {
				continue;  // not better (even with the bonus), or our territory
			}
			const float danger = getDanger(spot);
			if (danger >= safeThreat / GetThrDistMod(type, spot)) {  // thr_mod.distance.<scout|raid> at the spot
				continue;  // defended
			}
			if (danger <= 0.f) {
				score += mexBonus;  // no bonus for a mex any known enemy defence covers
			}
			if (score > plainScore[c]) {
				plainScore[c] = score;
				plainIdx[c] = i;
			}
			if ((map != nullptr) && (score > bestScore[c])) {
				score -= cfg.arrival * map->GetLateness(task, spot);
			}
			if (score <= bestScore[c]) {
				continue;
			}
			bestScore[c] = score;
			bestIdx[c] = i;
		}
	}
	const int idx = (bestIdx[0] >= 0) ? bestIdx[0] : bestIdx[1];
	if (idx < 0) {
		return -RgtVector;
	}
	if (map != nullptr) {
		++count.picks;
		count.changes += (idx != ((plainIdx[0] >= 0) ? plainIdx[0] : plainIdx[1])) ? 1 : 0;
	}
	claims.frame[idx] = frame;
	claims.unitId[idx] = unitId;
	return spots[idx];
}

void CMilitaryManager::ReleaseSpot(SSpotClaims& claims, int unitId)
{
	for (unsigned i = 0; i < claims.unitId.size(); ++i) {
		if (claims.unitId[i] == unitId) {
			claims.frame[i] = -1;
			claims.unitId[i] = -1;
		}
	}
}

void CMilitaryManager::HoldScoutSpot(const CCircuitUnit* unit)
{
	HoldSpot(scoutClaims, unit->GetId());
}

void CMilitaryManager::ReleaseScoutSpot(const CCircuitUnit* unit)
{
	ReleaseSpot(scoutClaims, unit->GetId());
}

void CMilitaryManager::HoldRaidSpot(const CCircuitUnit* leader, const AIFloat3& spot)
{
	// Whoever works the spot holds its claim: a new leader takes it over at once, so its next pick releases it. Two
	// groups sharing a spot (every safe one taken) just keep it live between them
	const int i = FindSpot(raidClaims, spot);
	if (i >= 0) {
		raidClaims.frame[i] = circuit->GetLastFrame();
		raidClaims.unitId[i] = leader->GetId();
	}
}

void CMilitaryManager::ReleaseRaidSpot(const CCircuitUnit* leader)
{
	ReleaseSpot(raidClaims, leader->GetId());
}

int CMilitaryManager::FindSpot(const SSpotClaims& claims, const AIFloat3& spot) const
{
	if (claims.blocked.size() != scoutSpots.size()) {
		return -1;
	}
	for (unsigned i = 0; i < scoutSpots.size(); ++i) {
		if ((scoutSpots[i].x == spot.x) && (scoutSpots[i].z == spot.z)) {
			return i;
		}
	}
	return -1;
}

void CMilitaryManager::BlockSpot(SSpotClaims& claims, const AIFloat3& spot, int frames)
{
	const int i = FindSpot(claims, spot);
	if (i >= 0) {
		claims.blocked[i] = circuit->GetLastFrame() + frames;
	}
}

void CMilitaryManager::HoldSpot(SSpotClaims& claims, int unitId)
{
	for (unsigned i = 0; i < claims.unitId.size(); ++i) {
		if (claims.unitId[i] == unitId) {
			claims.frame[i] = circuit->GetLastFrame();  // a picker holds one claim (PickSpot)
			return;
		}
	}
}

bool CMilitaryManager::IsRaider(const CCircuitDef* cdef) const
{
	// Same test DefaultMakeTask uses to send a unit raiding: its main role, or the base role it is bound to
	return circuit->GetBindedRole(cdef->GetMainRole()) == ROLE_TYPE(RAIDER);
}

bool CMilitaryManager::IsScout(const CCircuitDef* cdef) const
{
	return circuit->GetBindedRole(cdef->GetMainRole()) == ROLE_TYPE(SCOUT);
}

bool CMilitaryManager::IsScouting(const CCircuitUnit* unit) const
{
	// On a scout task, or on a raid stint (CScoutTask: no safe route to its spot), which comes back to scouting
	// A scout on loan to a cluster attack (quota.cluster) still counts
	return IFighterTask::IsOnFightTask(unit, IFighterTask::FightType::SCOUT) || IsScoutStint(unit)
		|| clusterPlanner->IsLentFrom(unit, IFighterTask::FightType::SCOUT);
}

void CMilitaryManager::SetScoutStint(const CCircuitUnit* unit, int endFrame)
{
	scoutStints[unit->GetId()] = endFrame;
}

void CMilitaryManager::EndScoutStint(const CCircuitUnit* unit)
{
	scoutStints.erase(unit->GetId());
}

int CMilitaryManager::GetScoutStintEnd(const CCircuitUnit* unit) const
{
	auto it = scoutStints.find(unit->GetId());
	return (it != scoutStints.end()) ? it->second : -1;
}

unsigned int CMilitaryManager::GetRaiderCount() const
{
	unsigned int count = 0;
	for (CCircuitUnit* unit : army) {
		if (!IsRaider(unit->GetCircuitDef())) {
			continue;
		}
		// Raiders taken as scouts (quota.scout) don't raid, so they don't fill the floor
		if (IsScouting(unit)) {
			continue;
		}
		++count;
	}
	return count;
}

bool CMilitaryManager::IsQuotaScout(const CCircuitDef* cdef) const
{
	// Same main role -> fight type mapping as DefaultMakeTask: scout and mine roles scout on their own
	return cdef->IsRoleScout() && !IsScout(cdef) && (circuit->GetBindedRole(cdef->GetMainRole()) != ROLE_TYPE(MINE));
}

bool CMilitaryManager::IsScoutSlotFree(const CCircuitDef* cdef) const
{
	// Slots are per movement type, as the quota and its mex bonus are, and only scouts through the attribute take
	// one: comparing against every scout task let Ticks, Fleas, Darts, Swifts or another type's scouts fill them.
	// One pass over the army: those already scouting, and all of them for quota.scout_share (scouting or not,
	// the deciding unit included, player-controlled ones left out)
	const int mobileId = cdef->GetMobileId();
	unsigned int scouting = 0;
	unsigned int units = 0;
	for (const CCircuitUnit* unit : army) {
		const CCircuitDef* udef = unit->GetCircuitDef();
		if ((udef->GetMobileId() != mobileId) || !IsQuotaScout(udef)) {
			continue;
		}
		if (unit->GetTask()->GetType() == IUnitTask::Type::PLAYER) {
			continue;
		}
		++units;
		if (IsScouting(unit)) {
			++scouting;
		}
	}
	// quota.scout + bonus (capped by scout_max), or quota.scout_share of the units rounded down (also capped by
	// scout_max, which keeps a high share from sending every new raider scouting while the raider floor keeps
	// building more). The epsilon keeps e.g. 0.7 x 10 at 7: 0.7f is a hair under 0.7
	unsigned int share = static_cast<unsigned int>(scoutShare * units + 1e-3f);
	if (scoutQuota.max > 0) {
		share = std::min(share, scoutQuota.max);
	}
	return scouting < std::max(scoutQuota.Get(mobileId), share);
}

void CMilitaryManager::UpdateScoutQuota()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	// Same count twice: for scouts (scout-capable units, one scout's courage) and for raiders (raider units,
	// a starting raid group's courage, quota.raid[0]); each only when its *_per_mex is on
	UpdateMexBonus(scoutQuota, false);
	UpdateMexBonus(raiderQuota, true);
}

void CMilitaryManager::UpdateMexBonus(SUnitQuota& quota, bool isRaider)
{
	std::map<int, unsigned int>& mexBonus = quota.mexBonus;
	if (quota.perMex <= 0.f) {
		mexBonus.clear();
		return;
	}
	const IFighterTask::FightType fightType = isRaider ? IFighterTask::FightType::RAID : IFighterTask::FightType::SCOUT;
	auto isCapable = [this, isRaider](const CCircuitDef* cdef) {
		return isRaider ? IsRaider(cdef) : cdef->IsRoleScout();
	};
	// One capable unit per movement type stands in for that type (its move map and threat layer;
	// the bottleneck query never uses the cloak layer, which is on a different scale).
	std::map<int, CCircuitUnit*> refUnits;
	for (CCircuitUnit* unit : army) {
		CCircuitDef* cdef = unit->GetCircuitDef();
		if (!isCapable(cdef) || (unit->GetTask()->GetType() == IUnitTask::Type::PLAYER)) {
			continue;
		}
		auto it = refUnits.find(cdef->GetMobileId());
		if (it == refUnits.end()) {
			refUnits[cdef->GetMobileId()] = unit;
		} else if (IFighterTask::IsOnFightTask(unit, fightType)
			&& !IFighterTask::IsOnFightTask(it->second, fightType))
		{
			it->second = unit;  // a unit already on that task is the best stand-in
		}
	}
	// Only movement types we actually have a capable unit of get a bonus
	for (auto it = mexBonus.begin(); it != mexBonus.end();) {
		it = (refUnits.find(it->first) == refUnits.end()) ? mexBonus.erase(it) : std::next(it);
	}

	// All players: enemy teams (engine count, minus Gaia) plus our ally team's players that haven't resigned
	const int enemyPlayers = std::max(circuit->GetEnemyTeamSize(), 1);
	const int players = std::max(circuit->GetEnemyTeamSize(), 0) + std::max(circuit->GetAllyTeam()->GetAliveSize(), 1);
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	CPathFinder* pathfinder = circuit->GetPathfinder();
	CThreatMap* threatMap = circuit->GetThreatMap();
	const int frame = circuit->GetLastFrame();
	const AIFloat3& basePos = circuit->GetSetupManager()->GetBasePos();
	// Average of the random powerMod the task gets (0.75 / thr_mod.scout or thr_mod.raid)
	const SThreatQuota& thrMod = isRaider ? raidMod : scoutMod;
	const float powerMod = 0.75f / std::max(thrMod.min + 0.5f * thrMod.len, 1e-3f);
	// Second multiplier: map size curve / all players. Size = side of a square map with the same area,
	// in Spring map units (512 elmos), so 8x8 -> 8 and a 10x16 map -> ~12.6
	const float mapSize = sqrtf(float(terrainMgr->GetTerrainWidth()) * terrainMgr->GetTerrainHeight()) / 512.f;
	const float mapCurve = utils::eval_curve(quota.mapCurve, mapSize);
	const float mapMult = mapCurve / players;
	const float perMex = quota.perMex;

	for (auto& kv : refUnits) {
		const int mobileId = kv.first;
		CCircuitUnit* unit = kv.second;
		CCircuitDef* cdef = unit->GetCircuitDef();
		// Fresh unit of this type (scouts, same scale as ScoutTask::GetSafeThreat), or a starting raid group
		// of quota.raid[0] power (raiders, as CRaidTask::GetSafeThreat)
		// with the group size bonus for about that many units of the type (scouts are judged alone, without it)
		const float power = isRaider ? std::max(cdef->GetPower(), raid.min) : cdef->GetPower();
		const float count = isRaider ? std::ceil(power / std::max(cdef->GetPower(), 1e-3f)) : 0.f;
		const float safeThreat = std::max(power, THREAT_MIN) * powerMod * threatMap->GetCountMod(count);
		AIFloat3 startPos = basePos;
		if ((unit->GetArea() != nullptr) && !terrainMgr->CanMoveToPos(unit->GetArea(), startPos)) {
			startPos = unit->GetPos(frame);  // our base is not in its area (e.g. ships): flood from where it is
		}
		CTerrainManager::CorrectPosition(startPos);

		// A group of this type judges on squad threat unless it is area damage (IFighterTask::IsSquadThreat), and
		// raid and scout tasks on the raid view (CThreatMap::IsRaidView), whatever task the stand-in is on now
		std::shared_ptr<IPathQuery> query = pathfinder->CreateCostMapQuery(unit, threatMap, frame, startPos, true,
				isRaider && !IsAreaDamage(cdef), true);
		// The quota is a member: it outlives the query (a pointer, so that is plain to see)
		std::map<int, unsigned int>* bonus = &mexBonus;
		pathfinder->RunQuery(query, [this, bonus, fightType, perMex, mobileId, safeThreat, enemyPlayers, mapMult, mapCurve, mapSize, players, isRaider](const IPathQuery* query) {
			const CQueryCostMap* q = static_cast<const CQueryCostMap*>(query);
			const int sqSize = circuit->GetPathfinder()->GetSquareSize();
			unsigned int count = 0;
			for (auto& kv : circuit->GetEnemyInfos()) {
				CEnemyInfo* enemy = kv.second;
				CCircuitDef* edef = enemy->GetCircuitDef();
				if ((edef == nullptr) || !edef->IsMex() || enemy->IsHidden()) {
					continue;
				}
				AIFloat3 pos = enemy->GetPos();
				CTerrainManager::CorrectPosition(pos);
				// Least possible "highest threat crossed" from our base to the mex; -1 = no route for this movement type
				float bottleneck = q->GetCostAtSquare(pos);  // the mex's own square
				if (bottleneck < 0.f) {
					bottleneck = q->GetCostAt(pos, sqSize);  // blocked by the mex itself: the squares around it
				}
				if ((bottleneck >= 0.f)
					&& (bottleneck - THREAT_BASE < safeThreat / GetThrDistMod(fightType, pos)))
				{
					++count;
				}
			}
			// (reachable mexes / enemy players) x (map size curve / all players) x *_per_mex, rounded down
			const unsigned int value = (unsigned int)(perMex * mapMult * count / enemyPlayers);
			auto it = bonus->find(mobileId);
			if ((it == bonus->end()) || (it->second != value)) {
				// On change only (at most every 15 s per movement type): to check the quota and its curve in infolog
				const char* name = isRaider ? "raider" : "scout";
				circuit->DLOG("QUOTA %s bonus %u (movement type %i) = %u reachable enemy mexes / %i enemy players"
						" x %s_map_size %.2f (map size %.1f) / %i players x %s_per_mex %.2f",
						name, value, mobileId, count, enemyPlayers, name, mapCurve, mapSize, players, name, perMex);
			}
			(*bonus)[mobileId] = value;
		});
	}
}

void CMilitaryManager::AddRaidDamage(CCircuitUnit* unit, CCircuitDef::Id attackerDefId, float damage)
{
	// Ground units only: raid and scout tasks in the air read the air layer, which has no raid view
	if ((damage <= 0.f) || unit->GetCircuitDef()->IsAbleToFly() || !CThreatMap::IsRaidView(unit)) {
		return;
	}
	raidDamage[attackerDefId] += damage;
}

void CMilitaryManager::LogRaidStats()
{
	fleeReach->Log();  // FLEE_REACH beside it (debug log only)
	if (raidSpotCount.picks + scoutSpotCount.picks + refugeCount.picks > 0) {
		circuit->DLOG("RUNNERS last 60 s: arrival changed %i of %i raid spots, %i of %i scout spots, %i of %i looks for a"
				" raid group's refuge", raidSpotCount.changes, raidSpotCount.picks, scoutSpotCount.changes,
				scoutSpotCount.picks, refugeCount.changes, refugeCount.picks);
		raidSpotCount = scoutSpotCount = refugeCount = SArrivalCount();
	}
	if (fireSpotCount[0].picks + fireSpotCount[1].picks + rearEscapeCount[0].picks + rearEscapeCount[1].picks > 0) {
		circuit->DLOG("REAR last 60 s: arrival changed %i of %i firing spots and %i of %i escapes of artillery, %i of %i and"
				" %i of %i of anti-heavies", fireSpotCount[0].changes, fireSpotCount[0].picks, rearEscapeCount[0].changes,
				rearEscapeCount[0].picks, fireSpotCount[1].changes, fireSpotCount[1].picks, rearEscapeCount[1].changes,
				rearEscapeCount[1].picks);
		for (int i = 0; i < 2; ++i) {
			fireSpotCount[i] = rearEscapeCount[i] = SArrivalCount();
		}
	}
	if (commEscapeCount.picks + commMeetCount.picks + commJobCount.picks > 0) {
		circuit->DLOG("COMMANDER last 60 s: arrival changed %i of %i flee spots, %i of %i of the protect's meeting points"
				" and %i of %i jobs", commEscapeCount.changes, commEscapeCount.picks, commMeetCount.changes,
				commMeetCount.picks, commJobCount.changes, commJobCount.picks);
		commEscapeCount = commMeetCount = commJobCount = SArrivalCount();
	}

	// For tuning raid_thr_mod: who hurts our raiders and scouts, next to the multiplier their type has on the raid
	// view, and how often raid groups run (the multipliers put more fights near the engage/escape line)
	if (!circuit->IsDebugLog()
		|| (raidDamage.empty() && (raidEscapes == 0) && (raidHomeSkips == 0) && (raidWayPasses == 0)
			&& (raidTurretPicks == 0) && (raidRouteCuts == 0) && (raidUnsafePasses == 0)))
	{
		raidDamage.clear();  // debug off (no line to build, CLAUDE.md) or nothing to report: start the next minute clean
		raidEscapes = raidHomeSkips = raidWayPasses = raidTurretPicks = raidRouteCuts = raidUnsafePasses = 0;
		return;
	}
	std::vector<std::pair<float, CCircuitDef::Id>> byDamage;
	float total = 0.f;
	for (const auto& kv : raidDamage) {
		byDamage.push_back({kv.second, kv.first});
		total += kv.second;
	}
	std::sort(byDamage.begin(), byDamage.end(), std::greater<std::pair<float, CCircuitDef::Id>>());
	std::string list;
	constexpr size_t MAX_TYPES = 8;
	for (size_t i = 0; (i < byDamage.size()) && (i < MAX_TYPES); ++i) {
		const CCircuitDef* edef = (byDamage[i].second >= 0) ? circuit->GetCircuitDef(byDamage[i].second) : nullptr;
		char entry[128];
		if (edef != nullptr) {
			snprintf(entry, sizeof(entry), "%s%s %.0f (x%.2f)", list.empty() ? "" : ", ", edef->GetDef()->GetName(),
					byDamage[i].first, edef->GetRaidThrMod());
		} else {
			snprintf(entry, sizeof(entry), "%sunknown %.0f", list.empty() ? "" : ", ", byDamage[i].first);
		}
		list += entry;
	}
	if (byDamage.size() > MAX_TYPES) {
		list += utils::int_to_string(byDamage.size() - MAX_TYPES, ", %i more types");
	}
	circuit->DLOG("RAID last 60 s: %i raid group escapes, %i picks passed on raiders or scouts out of contact, %i let"
			" one in their way past the raider rules, %i took a turret firing on them, %i roamed for want of an enemy in"
			" route range, %i passed on a target with no safe spot for raid_flee_share of them, %i raid groups now;"
			" damage to raid and scout units %.0f: %s", raidEscapes, raidHomeSkips, raidWayPasses, raidTurretPicks,
			raidRouteCuts, raidUnsafePasses, (int)GetTasks(IFighterTask::FightType::RAID).size(), total,
			list.empty() ? "none" : list.c_str());
	raidDamage.clear();
	raidEscapes = 0;
	raidHomeSkips = 0;
	raidWayPasses = 0;
	raidTurretPicks = 0;
	raidRouteCuts = 0;
	raidUnsafePasses = 0;
}

float CMilitaryManager::GetBaseThrBonus(float sqDistToBase) const
{
	const float baseRange = GetBaseDefRange();
	if ((baseRange <= 0.f) || (sqDistToBase >= SQUARE(baseRange))) {
		return 1.f;
	}
	return 1.f + (baseThrBonus - 1.f) * (1.f - sqrtf(sqDistToBase) / baseRange);
}

float CMilitaryManager::GetThrDistMod(IFighterTask::FightType type, const AIFloat3& pos) const
{
	const ThrDistCurve& thrDistCurve = thrDistCurves[static_cast<IFighterTask::FT>(type)];
	if (thrDistCurve.empty()) {
		return thrCurves.curveMult;
	}
	const float frac = circuit->GetSetupManager()->GetBasePos().distance2D(pos) * invMapDiagonal;
	return utils::eval_curve(thrDistCurve, frac) * thrCurves.curveMult;
}

void CMilitaryManager::UpdateThrCurves()
{
	SThrCurves& tc = thrCurves;
	const int frame = circuit->GetLastFrame();
	// thr_mod.mex: ally-team finished mexes over all metal spots, as porcupine.budget.mex
	if (!tc.mexCurve.empty()) {
		CMetalManager* mm = circuit->GetMetalManager();
		mm->MarkAllyMexes();
		const size_t spotCount = mm->GetSpots().size();
		tc.mexX = (spotCount > 0) ? float(mm->GetMexCount()) / spotCount : 0.f;
		tc.mexMult = utils::eval_curve(tc.mexCurve, tc.mexX);
	}
	// thr_mod.army_ratio: known enemy army metal per enemy team over ours, as porcupine.budget.army_ratio (no army of
	// ours: the curve's last point; x1 while no enemy army is known)
	if (!tc.ratioCurve.empty()) {
		float enemyPerTeam = 0.f, ours = 0.f;
		tc.ratioX = GetEnemyArmyRatio(enemyPerTeam, ours);
		tc.ratioMult = (tc.ratioX >= 0.f) ? utils::eval_curve(tc.ratioCurve, tc.ratioX) : 1.f;
	}
	tc.curveMult = std::max(tc.mapMult * tc.mexMult * tc.ratioMult, 1e-3f);  // 0 would divide by 0 in the tasks
	if (tc.mexCurve.empty() && tc.ratioCurve.empty()) {
		return;
	}
	if (frame >= tc.logFrame) {
		tc.logFrame = frame + FRAMES_PER_SEC * 60;
		circuit->DLOG("THR_MOD curves x%.2f = map %.2f x mex %.2f (%.0f%%) x army_ratio %.2f (enemy/ours %.2f)",
				tc.curveMult, tc.mapMult, tc.mexMult, tc.mexX * 100.f, tc.ratioMult, std::min(tc.ratioX, 99.f));
	}
}

void CMilitaryManager::GetTakeableContested(CCircuitUnit* unit, float reach,
		const std::function<float (const AIFloat3&, float)>& allowedAt, std::vector<SContestedSpot>& outSpots)
{
	outSpots.clear();
	if (contested.bonus <= 1.f) {
		return;
	}
	CMetalManager* metalMgr = circuit->GetMetalManager();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	CThreatMap* threatMap = circuit->GetThreatMap();
	const CMetalData::Clusters& clusters = metalMgr->GetClusters();
	for (int index : metalMgr->GetContestedClusters(circuit->GetLastFrame(), contested.maxAge)) {
		const AIFloat3& cPos = clusters[index].position;
		// Live threat on this unit's layer: the mark is from the builders' walk, maybe seconds ago. Still contested:
		// above the builders' wall (plain threat, as CMetalManager judges it, also for a raid group on the raid view).
		// Takeable: below the group's allowance, on the threat the group judges with
		const float threat = threatMap->GetPlainThreatAt(unit, cPos);
		const float taskThreat = IFighterTask::IsSquadThreat(unit) ? threatMap->GetSquadThreatAt(unit, cPos)
				: threatMap->GetThreatAt(unit, cPos);
		if ((threat <= metalMgr->GetWallThreat()) || (taskThreat >= allowedAt(cPos, taskThreat))
			|| !terrainMgr->CanMobileReachAt(unit->GetArea(), cPos, reach))
		{
			continue;
		}
		outSpots.push_back({cPos, SQUARE(clusters[index].radius + contested.range)});
	}
}

AIFloat3 CMilitaryManager::GetRaidPosition(CCircuitUnit* unit)
{
	// FIXME: Resume. Not well thought, not finished.
	return GetScoutPosition(unit);
	// FIXME: Resume. Not well thought, not finished.

//	const CMetalData::Clusters& clusters = circuit->GetMetalManager()->GetClusters();
//	const AIFloat3& pos = unit->GetPos(circuit->GetLastFrame());
//	STerrainMapArea* area = unit->GetArea();
//	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
//	CThreatMap* threatMap = circuit->GetThreatMap();
//	threatMap->SetThreatType(unit);  // TODO: Check if required? Upper function may already call it
//	float bestWeight = -1.f;
//	float sqBestDist = std::numeric_limits<float>::max();
//	int bestIndex = -1;
//	for (size_t index = 0; index < raidPath.size(); ++index) {
//		if (!terrainMgr->CanMoveToPos(area, clusters[index].position)) {
//			continue;
//		}
//		const SRaidPoint& rp = raidPath[index];
//		float weight = rp.weight / (threatMap->GetThreatAt(clusters[index].position) + 1.f);
//		if (bestWeight < weight) {
//			bestWeight = weight;
//			bestIndex = index;
//			sqBestDist = pos.SqDistance2D(clusters[index].position);
//		} else if (rp.weight == bestWeight) {
//			float sqDist = pos.SqDistance2D(clusters[index].position);
//			if (sqBestDist > sqDist) {
//				sqBestDist = sqDist;
//				bestWeight = weight;
//				bestIndex = index;
//			}
//		}
//	}
//	return (bestIndex != -1) ? clusters[bestIndex].position : AIFloat3(-RgtVector);
}

AIFloat3 CMilitaryManager::GetFleeRefuge(CCircuitUnit* unit, float pursuit, const IFighterTask* self, const AIFloat3& run)
{
	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = unit->GetPos(frame);
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	// A friend no nearer than home is no refuge: home is
	const AIFloat3 haven = circuit->GetFactoryManager()->GetClosestHaven(unit);
	AIFloat3 best = utils::is_valid(haven) ? haven : circuit->GetSetupManager()->GetBasePos();
	const float sqHomeDist = pos.SqDistance2D(best);
	// quota.arrival_map.raid_escape: a raid group's (or a cluster's run as one) nearest of the friends it gets to before a
	// matching enemy, else of those with no route known, else of the rest. The one it runs to stays till the enemy is KEEP_SEC ahead
	constexpr float KEEP_SEC = 2.f;
	const CArrivalMap* map = self->IsRaidGroup() ? strategy->GetRunnerMap(self) : nullptr;
	if ((map != nullptr) && !map->GetConfig().isRaidEscape) {
		map = nullptr;
	}
	auto getRank = [&](const AIFloat3& p, float sqDist) {
		const bool isRun = utils::is_valid(run) && (p.SqDistance2D(run) < SQUARE(SQUARE_SIZE * 16));
		return std::make_pair((map == nullptr) ? CArrivalMap::Side::OURS : map->GetSide(self, p, isRun ? KEEP_SEC : 0.f), sqDist);
	};
	auto bestRank = std::make_pair(CArrivalMap::Side::THEIRS, sqHomeDist);
	float minSqDist = sqHomeDist;  // the nearest of all, for the log
	auto consider = [&](const AIFloat3& p, float strength) {
		const float sqDist = pos.SqDistance2D(p);
		if ((strength <= pursuit) || (sqDist >= sqHomeDist)) {
			return;
		}
		const auto rank = getRank(p, sqDist);
		if (((rank < bestRank) || (sqDist < minSqDist)) && terrainMgr->CanMoveToPos(unit->GetArea(), p)) {
			minSqDist = std::min(minSqDist, sqDist);
			if (rank < bestRank) {
				bestRank = rank;
				best = p;
			}
		}
	};
	using FT = IFighterTask::FightType;
	for (FT type : {FT::RAID, FT::RAID_DEFEND, FT::ATTACK, FT::GUNSHIP}) {
		for (IFighterTask* t : GetTasks(type)) {
			const ISquadTask* g = static_cast<ISquadTask*>(t);  // attack and raid tasks are squads
			if ((t != self) && (g->GetLeader() != nullptr) && !g->IsEscaping(frame)) {
				consider(g->GetLeaderPos(frame), g->GetSafeThreat());
			}
		}
	}
	for (auto& kv : circuit->GetTeamUnits()) {
		CCircuitUnit* u = kv.second;
		const CCircuitDef* cdef = u->GetCircuitDef();
		if (!cdef->IsMobile() && cdef->IsAttacker() && cdef->HasAntiLand() && !u->GetUnit()->IsBeingBuilt()) {
			// CThreatMap::GetUnitThreat at full health, by its type: a turret not yet handed to a manager has none
			consider(u->GetPos(frame), cdef->GetPwrDamage() * sqrtf(cdef->GetHealth()));
		}
	}
	if (map != nullptr) {
		++refugeCount.picks;
		refugeCount.changes += (bestRank.second > minSqDist) ? 1 : 0;
	}
	return best;
}

AIFloat3 CMilitaryManager::GetFleeMex(CCircuitUnit* unit, const CFleeChasers& chasers, const AIFloat3& run) const
{
	AIFloat3 best = -RgtVector;
	if (!isFleeToMex) {
		return best;
	}
	const AIFloat3& pos = unit->GetPos(circuit->GetLastFrame());
	CThreatMap* threatMap = circuit->GetThreatMap();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	float minSqDist = std::numeric_limits<float>::max();
	for (const auto& kv : circuit->GetEnemyInfos()) {
		const CEnemyInfo* enemy = kv.second;
		const CCircuitDef* edef = enemy->GetCircuitDef();
		if ((edef == nullptr) || !edef->IsMex() || enemy->IsHidden()) {
			continue;
		}
		const AIFloat3& ePos = enemy->GetPos();
		const float sqDist = pos.SqDistance2D(ePos);
		const bool isRun = utils::is_valid(run) && (ePos.SqDistance2D(run) < SQUARE(SQUARE_SIZE * 16));
		if ((sqDist < SQUARE(CFleeChasers::MIN_RUN * (isRun ? 0.5f : 1.f))) || (!isRun && (sqDist >= minSqDist))
			|| (threatMap->GetThreatAt(unit, ePos) > THREAT_MIN) || (chasers.GetLead(ePos) <= 0.f))
		{
			continue;
		}
		const AIFloat3 p = terrainMgr->GetMovePosition(unit->GetArea(), ePos);
		if (utils::is_valid(p) && terrainMgr->CanMoveToPos(unit->GetArea(), p)) {
			if (isRun) {
				return p;
			}
			minSqDist = sqDist;
			best = p;
		}
	}
	return best;
}

void CMilitaryManager::FillFrontPos(CCircuitUnit* unit, F3Vec& outPositions)
{
	outPositions.clear();

	// quota.hold_choke: the attack group holding a frontline choke goes to its spot
	const AIFloat3 holdSpot = frontline->GetHoldSpot(unit);
	if (utils::is_valid(holdSpot)) {
		outPositions.push_back(holdSpot);
		return;
	}

	CInfluenceMap* inflMap = circuit->GetInflMap();
	CMetalManager* metalMgr = circuit->GetMetalManager();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	STerrainMapArea* area = unit->GetArea();
	const CMetalData::Clusters& clusters = metalMgr->GetClusters();

	CMetalData::PointPredicate predicate = [inflMap, metalMgr, terrainMgr, area, &clusters](const int index) {
		return ((inflMap->GetInfluenceAt(clusters[index].position) > -INFL_EPS)
			&& (metalMgr->IsClusterQueued(index) || metalMgr->IsClusterFinished(index))
			&& terrainMgr->CanMoveToPos(area, clusters[index].position));
	};

	CSetupManager* setupMgr = circuit->GetSetupManager();
	int index = metalMgr->FindNearestCluster(setupMgr->GetLanePos(), predicate);

	if (index >= 0) {
		const std::vector<CDefenceMatrix::SDefPoint>& points = defence->GetDefPoints(index);
		for (const CDefenceMatrix::SDefPoint& defPoint : points) {
			if (!defPoint.isGeo) {  // the cluster's own front, not a vent off to its side
				outPositions.push_back(defPoint.position);
			}
		}
	}
}

void CMilitaryManager::FillFriendlyClusterPos(CCircuitUnit* unit, F3Vec& outPositions)
{
	outPositions.clear();

	CInfluenceMap* inflMap = circuit->GetInflMap();
	CMetalManager* metalMgr = circuit->GetMetalManager();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	STerrainMapArea* area = unit->GetArea();
	const CMetalData::Clusters& clusters = metalMgr->GetClusters();
	for (int index = 0; index < (int)clusters.size(); ++index) {
		// Same test as FillFrontPos
		if ((inflMap->GetInfluenceAt(clusters[index].position) > -INFL_EPS)
			&& (metalMgr->IsClusterQueued(index) || metalMgr->IsClusterFinished(index))
			&& terrainMgr->CanMoveToPos(area, clusters[index].position))
		{
			for (const CDefenceMatrix::SDefPoint& defPoint : defence->GetDefPoints(index)) {
				if (!defPoint.isGeo) {  // as FillFrontPos
					outPositions.push_back(defPoint.position);
				}
			}
		}
	}
}

void CMilitaryManager::FillAttackSafePos(CCircuitUnit* unit, F3Vec& outPositions)
{
	outPositions.clear();

	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	const int frame = circuit->GetLastFrame();

	STerrainMapArea* area = unit->GetArea();

	const std::array<IFighterTask::FightType, 3> types = {IFighterTask::FightType::ATTACK, IFighterTask::FightType::GUNSHIP,
			IFighterTask::FightType::DEFEND};
	for (IFighterTask::FightType type : types) {
		const std::set<IFighterTask*>& atkTasks = GetTasks(type);
		for (IFighterTask* task : atkTasks) {
			const AIFloat3& ourPos = static_cast<ISquadTask*>(task)->GetLeaderPos(frame);
			if (terrainMgr->CanMoveToPos(area, ourPos)) {
				outPositions.push_back(ourPos);
			}
		}
	}
}

void CMilitaryManager::FillStaticSafePos(CCircuitUnit* unit, F3Vec& outPositions)
{
	outPositions.clear();

	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	const int frame = circuit->GetLastFrame();

	const AIFloat3& startPos = unit->GetPos(frame);
	STerrainMapArea* area = unit->GetArea();

	CDefenceMatrix* defMat = defence;
	CMetalData::PointPredicate predicate = [defMat, terrainMgr, area](const int index) {
		const std::vector<CDefenceMatrix::SDefPoint>& points = defMat->GetDefPoints(index);
		for (const CDefenceMatrix::SDefPoint& defPoint : points) {
			if ((defPoint.cost > 100.0f) && terrainMgr->CanMoveToPos(area, defPoint.position)) {
				return true;
			}
		}
		return false;
	};

	CMetalManager* metalMgr = circuit->GetMetalManager();
	int index = metalMgr->FindNearestCluster(startPos, predicate);

	if (index >= 0) {
		const std::vector<CDefenceMatrix::SDefPoint>& points = defence->GetDefPoints(index);
		for (const CDefenceMatrix::SDefPoint& defPoint : points) {
			if (!defPoint.isGeo || (defPoint.cost > 100.0f)) {  // a vent only once defended, as the test above
				outPositions.push_back(defPoint.position);
			}
		}
	}
}

void CMilitaryManager::FillSafePos(CCircuitUnit* unit, F3Vec& outPositions)
{
	outPositions.clear();

	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	const int frame = circuit->GetLastFrame();

	const springai::AIFloat3& pos = unit->GetPos(frame);
	STerrainMapArea* area = unit->GetArea();

	const std::array<IFighterTask::FightType, 3> types = {IFighterTask::FightType::ATTACK, IFighterTask::FightType::GUNSHIP,
			IFighterTask::FightType::DEFEND};
	for (IFighterTask::FightType type : types) {
		const std::set<IFighterTask*>& atkTasks = GetTasks(type);
		for (IFighterTask* task : atkTasks) {
			const AIFloat3& ourPos = static_cast<ISquadTask*>(task)->GetLeaderPos(frame);
			if (terrainMgr->CanMoveToPos(area, ourPos)) {
				outPositions.push_back(ourPos);
			}
		}
		if (!outPositions.empty() && (type != IFighterTask::FightType::ATTACK)) {  // attack and gunship groups together
			return;
		}
	}

	CDefenceMatrix* defMat = defence;
	CMetalData::PointPredicate predicate = [defMat, terrainMgr, area](const int index) {
		const std::vector<CDefenceMatrix::SDefPoint>& points = defMat->GetDefPoints(index);
		for (const CDefenceMatrix::SDefPoint& defPoint : points) {
			if ((defPoint.cost > 100.0f) && terrainMgr->CanMoveToPos(area, defPoint.position)) {
				return true;
			}
		}
		return false;
	};
	CMetalManager* metalMgr = circuit->GetMetalManager();
	int index = metalMgr->FindNearestCluster(pos, predicate);
	if (index >= 0) {
		const std::vector<CDefenceMatrix::SDefPoint>& points = defence->GetDefPoints(index);
		for (const CDefenceMatrix::SDefPoint& defPoint : points) {
			if (!defPoint.isGeo || (defPoint.cost > 100.0f)) {  // a vent only once defended, as the test above
				outPositions.push_back(defPoint.position);
			}
		}
	}

	if (outPositions.empty()) {
		outPositions.push_back(circuit->GetSetupManager()->GetBasePos());
	}
}

IFighterTask* CMilitaryManager::AddGuardTask(CCircuitUnit* unit)
{
	auto it = guardTasks.find(unit);
	if (it != guardTasks.end()) {
		return it->second;
	}

	IFighterTask* task = EnqueueGuard(unit);
	guardTasks[unit] = task;
	return task;
}

bool CMilitaryManager::DelGuardTask(CCircuitUnit* unit)
{
	auto it = guardTasks.find(unit);
	if (it == guardTasks.end()) {
		return false;
	}

	IFighterTask* task = it->second;
	guardTasks.erase(it);  // erase first: DequeueTask also scrubs guardTasks
	AbortTask(task);
	return true;
}

IFighterTask* CMilitaryManager::GetGuardTask(CCircuitUnit* unit) const
{
	auto it = guardTasks.find(unit);
	return (it != guardTasks.end()) ? it->second : nullptr;
}

bool CMilitaryManager::IsFightNear(const CCircuitDef* cdef, const AIFloat3& pos) const
{
	return (raidDefence->IsRole(cdef) && raidDefence->IsRaidNear(pos)) || protect->IsWardNear(pos);
}

bool CMilitaryManager::IsGuardRole(CCircuitDef* cdef) const
{
	if (cdef->IsAttrGuarded()) {  // guarded units are protected, never protectors
		return false;
	}
	// Match the main role by its own name ("bullshit_raider") or by the role it acts as ("raider")
	const CCircuitDef::RoleT mainRole = cdef->GetMainRole();
	const CCircuitDef::RoleM mask = CCircuitDef::GetMask(mainRole)
			| CCircuitDef::GetMask(circuit->GetBindedRole(mainRole));
	return (guard.roleMask & mask) != 0;
}

bool CMilitaryManager::IsGuardCapReached(CCircuitDef* cdef, bool isGuardedPool) const
{
	// Two pools: builder slots and "guarded"-unit slots, so builders can't use up the whole share
	const float maxShare = isGuardedPool ? guard.guardedMaxShare
			: (guard.isSummon && circuit->GetEconomyManager()->IsOpening()) ? guard.openingShare : guard.maxShare;
	if (maxShare >= 1.f) {
		return false;
	}
	// Per role: e.g. 0.3 = at most 30% of raiders and 30% of riots guard at once (rounded up, so 1 raider may guard)
	const CCircuitDef::RoleT role = circuit->GetBindedRole(cdef->GetMainRole());
	unsigned int total = 0;
	for (CCircuitUnit* u : army) {
		if (u->GetCircuitDef()->IsAttrGuarded()) {  // can never guard, so not part of the share
			continue;
		}
		if (circuit->GetBindedRole(u->GetCircuitDef()->GetMainRole()) == role) {
			++total;
		}
	}
	unsigned int guarding = 0;
	for (IFighterTask* t : GetTasks(IFighterTask::FightType::GUARD)) {
		if (static_cast<CFGuardTask*>(t)->IsGuardedPool() != isGuardedPool) {
			continue;
		}
		for (CCircuitUnit* u : t->GetAssignees()) {
			if (circuit->GetBindedRole(u->GetCircuitDef()->GetMainRole()) == role) {
				++guarding;
			}
		}
	}
	// -1e-3: 0.3f * 10 is 3.0000001f in float, which would ceil to 4
	return guarding >= std::ceil(maxShare * total - 1e-3f);
}

bool CMilitaryManager::IsSafeGround(const AIFloat3& pos)
{
	const CChokeMap* chokeMap = circuit->GetChokeMap();
	const bool isRegions = chokeMap->IsReady();
	const int frame = circuit->GetLastFrame();
	if ((recentEnemyFrame < 0) || (frame - recentEnemyFrame >= FRAMES_PER_SEC)) {
		// Armed enemies we know the type of, under min_threat aside (a Flea scouting through)
		recentEnemyFrame = frame;
		recentEnemies.clear();
		for (auto& kv : circuit->GetEnemyInfos()) {
			const CEnemyInfo* enemy = kv.second;
			const CCircuitDef* edef = enemy->GetCircuitDef();
			if ((edef != nullptr) && edef->IsMobile() && edef->IsAttacker() && !enemy->IsHidden()
				&& (edef->GetRawThreat() >= guard.minThreat) && enemy->IsRecentlySeen(frame, guard.enemyFrames))
			{
				recentEnemies.push_back({enemy->GetPos(), isRegions ? chokeMap->GetRegionAt(enemy->GetPos()) : -1});
			}
		}
	}
	const int region = isRegions ? chokeMap->GetRegionAt(pos) : -1;
	for (const SRecentEnemy& e : recentEnemies) {
		if (((region >= 0) && (e.region == region)) || (pos.SqDistance2D(e.pos) < SQUARE(guard.enemyRadius))) {
			return false;
		}
	}
	if (!isRegions) {
		return chokeMap->IsOurHalf(pos) && (circuit->GetInflMap()->GetEnemyInflAt(pos) <= INFL_EPS);
	}
	if ((region < 0) || chokeMap->IsEnemySide(region) || chokeMap->IsEnemyGround(region)
		|| (chokeMap->GetSettledOwner(region) == CChokeMap::Side::CONTESTED))
	{
		return false;
	}
	return chokeMap->IsOurGround(region) || chokeMap->IsOurSide(region) || chokeMap->IsOurHalf(pos);
}

bool CMilitaryManager::IsEscorted(CCircuitUnit* unit) const
{
	auto it = guardTasks.find(unit);
	return (it != guardTasks.end()) && !it->second->GetAssignees().empty();
}

void CMilitaryManager::BanGuard(CCircuitUnit* unit, int frames)
{
	const int frame = circuit->GetLastFrame();
	// Drop expired entries (and dead units) so the map stays small
	for (auto it = guardBanUntil.begin(); it != guardBanUntil.end();) {
		it = (it->second <= frame) ? guardBanUntil.erase(it) : std::next(it);
	}
	guardBanUntil[unit->GetId()] = frame + frames;
}

bool CMilitaryManager::IsGuardBanned(CCircuitUnit* unit) const
{
	auto it = guardBanUntil.find(unit->GetId());
	return (it != guardBanUntil.end()) && (circuit->GetLastFrame() < it->second);
}

IFighterTask* CMilitaryManager::FindGuardTask(CCircuitUnit* unit) const
{
	// Nearest eligible slot, not the first one in the set (which is ordered by pointer)
	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = unit->GetPos(frame);
	IFighterTask* best = nullptr;
	float minSqDist = std::numeric_limits<float>::max();
	for (IFighterTask* t : GetTasks(IFighterTask::FightType::GUARD)) {
		if (!t->CanAssignTo(unit)) {
			continue;
		}
		CCircuitUnit* vip = circuit->GetTeamUnit(static_cast<CFGuardTask*>(t)->GetVipId());
		const float sqDist = (vip != nullptr) ? pos.SqDistance2D(vip->GetPos(frame)) : minSqDist;
		if ((best == nullptr) || (sqDist < minSqDist)) {
			minSqDist = sqDist;
			best = t;
		}
	}
	return best;
}

void CMilitaryManager::AddResponse(CCircuitUnit* unit)
{
	const CCircuitDef* cdef = unit->GetCircuitDef();
	const float cost = cdef->GetCostM();
	const CCircuitDef::RoleT roleSize = CCircuitDef::GetRoleNames().size();
	assert(roleInfos.size() == roleSize);
	for (CCircuitDef::RoleT type = 0; type < roleSize; ++type) {
		const CCircuitDef::RoleM mask = CCircuitDef::GetMask(type);
		if (cdef->IsRespRoleAny(mask)) {
			roleInfos[type].cost += cost;
			roleInfos[type].units.insert(unit);
		}
		if (cdef->IsRespRoleAny(mask) || cdef->IsEnemyRoleAny(mask)) {
			ownRoleCosts[type] += cost;
		}
	}
	ownDefCosts[cdef->GetId()] += cost;
}

void CMilitaryManager::DelResponse(CCircuitUnit* unit)
{
	const CCircuitDef* cdef = unit->GetCircuitDef();
	const float cost = cdef->GetCostM();
	const CCircuitDef::RoleT roleSize = CCircuitDef::GetRoleNames().size();
	assert(roleInfos.size() == roleSize);
	for (CCircuitDef::RoleT type = 0; type < roleSize; ++type) {
		const CCircuitDef::RoleM mask = CCircuitDef::GetMask(type);
		if (cdef->IsRespRoleAny(mask)) {
			float& metal = roleInfos[type].cost;
			metal = std::max(metal - cost, .0f);
			roleInfos[type].units.erase(unit);
		}
		if (cdef->IsRespRoleAny(mask) || cdef->IsEnemyRoleAny(mask)) {
			ownRoleCosts[type] = std::max(ownRoleCosts[type] - cost, .0f);
		}
	}
	float& defMetal = ownDefCosts[cdef->GetId()];
	defMetal = std::max(defMetal - cost, .0f);
}

bool CMilitaryManager::IsRoleAllowed(const CCircuitDef* cdef) const
{
	const SRoleInfo* defInfo = GetDefInfo(cdef);
	return roleInfos[cdef->GetMainRole()].isAllowed && ((defInfo == nullptr) || defInfo->isAllowed);
}

void CMilitaryManager::UpdateResponseGates()
{
	// Territory share: finished ally mexes over all map spots (no spots, e.g. a metal map: territory checks pass)
	CMetalManager* metalMgr = circuit->GetMetalManager();
	metalMgr->MarkAllyMexes();
	const int spotCount = metalMgr->GetSpots().size();
	const bool isTerritory = (spotCount > 0);
	const float share = isTerritory ? (float)metalMgr->GetMexCount() / spotCount : 0.f;
	// Income as factory income_tier reads it: economy eps_step (ecoFactor) included
	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	const float energyIncome = economyMgr->GetAvgEnergyIncome();
	const float income = std::min(economyMgr->GetAvgMetalIncome(), energyIncome) * economyMgr->GetEcoFactor();
	// unlock_after reads the same without reclaim (a wreck field must not unlock a role for good): our share of the
	// ally team's mex, overdrive and constructor metal, from ZK's overdrive gadget; total income without it
	const float ecoMetal = economyMgr->GetEcoMetalIncome();
	const float unlockIncome = std::min(ecoMetal, energyIncome) * economyMgr->GetEcoFactor();
	const int frame = circuit->GetLastFrame();

	auto updateGates = [&](SRoleInfo& info) {
		info.incomeMult = utils::eval_curve(info.incomeCurve, income);

		// unlock_after: one-off, both exceeded on RESPONSE_HOLD samples in a row (not a transfer spike)
		bool isJustUnlocked = false;
		if (!info.isUnlocked) {
			const bool isIncome = (info.unlockIncome <= 0.f) || (unlockIncome > info.unlockIncome);
			const bool isShare = !isTerritory || (info.unlockTerritory <= 0.f) || (share > info.unlockTerritory);
			info.unlockHold = (isIncome && isShare) ? info.unlockHold + 1 : 0;
			if (info.unlockHold >= RESPONSE_HOLD) {
				info.isUnlocked = isJustUnlocked = true;
				circuit->DLOG("RESPONSE: %s unlocked at frame %i (income %.1f > %.1f, territory %.2f > %.2f)",
						info.name.c_str(), frame, unlockIncome, info.unlockIncome, share, info.unlockTerritory);
			}
		}

		// Live gate, debounced: the wanted state must hold RESPONSE_HOLD samples in a row; an unlock (held already)
		// opens it straight away. Starting states (share 0) need no first sample: open unless locked
		const bool isWant = info.isUnlocked && (!isTerritory || (share <= info.territoryMax));
		if (isWant == info.isAllowed) {
			info.flipHold = 0;
		} else if (isJustUnlocked || (++info.flipHold >= RESPONSE_HOLD)) {
			info.isAllowed = isWant;
			info.flipHold = 0;
			if (!isJustUnlocked) {
				circuit->DLOG("RESPONSE: %s %s at frame %i (territory %.2f, max %.2f)", info.name.c_str(),
						isWant ? "reopened" : "closed", frame, share, info.territoryMax);
			}
		}
	};
	ForEachResponse(updateGates);

	// Once a minute, for tuning thresholds against real games
	if (responseSamples % 30 == 0) {
		std::string locked, closed;
		ForEachResponse([&](const SRoleInfo& info) {
			if (!info.isUnlocked) {
				locked += " " + info.name;
			} else if (!info.isAllowed) {
				closed += " " + info.name;
			}
		});
		circuit->DLOG("RESPONSE: frame %i share %.2f (%i / %i) income %.1f (no reclaim %.1f) locked [%s ] closed [%s ]",
				frame, share, metalMgr->GetMexCount(), spotCount, income, unlockIncome, locked.c_str(), closed.c_str());
	}
	++responseSamples;
}

void CMilitaryManager::UpdateAllyResponse()
{
	// Allies' response metal, so the response check weighs the enemy against the whole ally team's units of the role.
	// Counted as AddResponse counts ours (every response role of the def), finished mobile units only: our own
	// count has no turrets or nanoframes either
	ForEachResponse([](SRoleInfo& info) { info.allyCost = 0.f; });
	circuit->UpdateFriendlyUnits();
	const int teamId = circuit->GetTeamId();
	const CCircuitDef::RoleT roleSize = roleInfos.size();
	for (const auto& kv : circuit->GetFriendlyUnits()) {
		const CCircuitDef* cdef = kv.second->GetCircuitDef();
		if ((cdef == nullptr) || !cdef->IsMobile()) {
			continue;
		}
		Unit* u = kv.second->GetUnit();
		if ((u->GetTeam() == teamId) || u->IsBeingBuilt()) {
			continue;
		}
		for (CCircuitDef::RoleT type = 0; type < roleSize; ++type) {
			if (cdef->IsRespRoleAny(CCircuitDef::GetMask(type))) {
				roleInfos[type].allyCost += cdef->GetCostM();
			}
		}
		auto it = defInfos.find(cdef->GetId());
		if (it != defInfos.end()) {
			it->second.allyCost += cdef->GetCostM();
		}
	}
}

float CMilitaryManager::GetVsMetal(const SRoleInfo::SVsInfo& vs) const
{
	using Target = SRoleInfo::SVsInfo::Target;
	const CEnemyManager* enemyMgr = circuit->GetEnemyManager();
	switch (vs.target) {
		case Target::ROLE: return vs.isOwn ? ownRoleCosts[vs.id] : enemyMgr->GetEnemyCost(vs.id);
		case Target::DEF: return vs.isOwn ? GetOwnDefCost(vs.id) : enemyMgr->GetEnemyDefCost(vs.id);
		case Target::ARMY: return vs.isOwn ? armyCost : enemyMgr->GetEnemyMobileCost();
	}
	return 0.f;
}

float CMilitaryManager::GetOwnDefCost(CCircuitDef::Id defId) const
{
	auto it = ownDefCosts.find(defId);
	return (it != ownDefCosts.end()) ? it->second : 0.f;
}

const CMilitaryManager::SRoleInfo* CMilitaryManager::GetDefInfo(const CCircuitDef* cdef) const
{
	auto it = defInfos.find(cdef->GetId());
	return (it != defInfos.end()) ? &it->second : nullptr;
}

float CMilitaryManager::RoleProbability(const CCircuitDef* cdef) const
{
	// The main role's response and the unit's own (response.<unit def>) if given: the gates of both hold, then the one
	// that wants the unit more sets its weight
	if (!IsRoleAllowed(cdef)) {
		return 0.f;
	}
	const SRoleInfo& roleInfo = roleInfos[cdef->GetMainRole()];
	const float prob = ResponseProbability(roleInfo, roleInfo.cost, cdef->GetCostM());
	const SRoleInfo* defInfo = GetDefInfo(cdef);
	return (defInfo == nullptr) ? prob
			: std::max(prob, ResponseProbability(*defInfo, GetOwnDefCost(cdef->GetId()), cdef->GetCostM()));
}

float CMilitaryManager::ResponseProbability(const SRoleInfo& info, float cost, float addCost) const
{
	// max_percent caps our own share of our own army
	if (cost + addCost > (armyCost + addCost) * info.maxPerc) {
		return 0.f;
	}
	float maxProb = 0.f;
	for (const SRoleInfo::SVsInfo& vs : info.vs) {
		const float vsMetal = GetVsMetal(vs);
		// Enemy team's metal vs the ally team's (ours + allies'). An own entry weighs this AI's units against this
		// AI's units of the response: allies keep their own ratios
		const float teamMetal = vs.isOwn ? cost : (cost + info.allyCost);
		const float prob = vsMetal / (teamMetal + 1.f) * vs.importance;
		// income_curve and density_curve scale the amount wanted (not the roll weight)
		if ((prob > maxProb) && (vsMetal * vs.ratio * info.incomeMult * info.densityMult >= teamMetal + addCost)) {
			maxProb = prob;
		}
	}
	return maxProb;
}

bool CMilitaryManager::IsNeedBigGun(const CCircuitDef* cdef) const
{
	return armyCost * circuit->GetEconomyManager()->GetEcoFactor() > cdef->GetCostM();
}

AIFloat3 CMilitaryManager::GetBigGunPos(CCircuitDef* bigDef) const
{
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	AIFloat3 pos = circuit->GetSetupManager()->GetBasePos();
	if (bigDef->GetMaxRange() < std::max(terrainMgr->GetTerrainWidth(), terrainMgr->GetTerrainHeight())) {
		CMetalManager* metalMgr = circuit->GetMetalManager();
		const CMetalData::Clusters& clusters = metalMgr->GetClusters();
		unsigned size = 1;
		for (unsigned i = 0; i < clusters.size(); ++i) {
			if (metalMgr->IsClusterFinished(i)) {
				pos += clusters[i].position;
				++size;
			}
		}
		pos /= size;
	}
	return pos;
}

bool CMilitaryManager::IsBigGunPowerable(CCircuitDef* cdef) const
{
	// A grid consumer (customParams.neededlink: Big Bertha, superweapons) needs a grid with enough energy in pylon
	// reach of where it would be built, else it stands unpowered
	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	return !economyMgr->IsGridConsumer(cdef) || economyMgr->IsGridReachable(cdef, GetBigGunPos(cdef));
}

void CMilitaryManager::DiceBigGun()
{
	if (superInfos.empty()) {
		return;
	}

	std::vector<SSuperInfo> candidates;
	candidates.reserve(superInfos.size());
	float magnitude = 0.f;
	for (SSuperInfo& info : superInfos) {
		if (info.cdef->IsAvailable(circuit->GetLastFrame()) && IsBigGunPowerable(info.cdef)) {
			candidates.push_back(info);
			magnitude += info.weight;
		}
	}
	if ((magnitude == 0.f) || candidates.empty()) {
		bigGunDef = superInfos[0].cdef;
		return;
	}

	unsigned choice = 0;
	float dice = (float)rand() / RAND_MAX * magnitude;
	for (unsigned i = 0; i < candidates.size(); ++i) {
		dice -= candidates[i].weight;
		if (dice < 0.f) {
			choice = i;
			break;
		}
	}
	bigGunDef = candidates[choice].cdef;
}

bool CMilitaryManager::IsEscalationSuper(const CCircuitDef* cdef) const
{
	// By id: allied AIs' units can carry another AI's CCircuitDef
	for (const SSuperInfo& info : escalation.supers) {
		if (info.cdef->GetId() == cdef->GetId()) {
			return true;
		}
	}
	return false;
}

CCircuitDef* CMilitaryManager::DiceEscalationSuper(bool isFrontOk) const
{
	const int frame = circuit->GetLastFrame();
	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	// Metal per second it can be built at: income (the lower of metal and energy, ZK builds take both), or the build
	// power escalation may use, whichever is less. Allies assisting only make it quicker
	const float rate = std::min(std::min(economyMgr->GetAvgMetalIncome(), economyMgr->GetAvgEnergyIncome()),
			circuit->GetBuilderManager()->GetBuildPower() * escalation.builderShare);
	// Affordable ones first; with none affordable, any of the others (a slow superweapon beats an idle army)
	std::vector<const SSuperInfo*> candidates;
	std::vector<const SSuperInfo*> slowCandidates;
	float magnitude = 0.f;
	float slowMagnitude = 0.f;
	for (const SSuperInfo& info : escalation.supers) {
		if (!info.cdef->IsAvailable(frame)
			|| (escalation.countered.find(info.cdef->GetId()) != escalation.countered.end())  // e.g. nuke vs antinuke
			|| (economyMgr->IsGridConsumer(info.cdef)
			&& !economyMgr->IsGridReachable(info.cdef, GetEscalationSuperPos(info.cdef, isFrontOk))))
		{
			continue;
		}
		if (info.cdef->GetCostM() <= rate * escalation.maxBuildSec) {
			candidates.push_back(&info);
			magnitude += info.weight;
		} else {
			slowCandidates.push_back(&info);
			slowMagnitude += info.weight;
		}
	}
	if (candidates.empty()) {
		candidates.swap(slowCandidates);
		magnitude = slowMagnitude;
	}
	if (candidates.empty()) {
		return nullptr;
	}
	if (magnitude <= 0.f) {
		return candidates[rand() % candidates.size()]->cdef;
	}
	float dice = (float)rand() / RAND_MAX * magnitude;
	for (const SSuperInfo* info : candidates) {
		dice -= info->weight;
		if (dice < 0.f) {
			return info->cdef;
		}
	}
	return candidates.back()->cdef;
}

AIFloat3 CMilitaryManager::GetEscalationSuperPos(CCircuitDef* superDef, bool isFrontOk) const
{
	if (!isFrontOk || !IsEscalationFront(superDef)) {
		return GetBigGunPos(superDef);
	}
	CInfluenceMap* inflMap = circuit->GetInflMap();
	CThreatMap* threatMap = circuit->GetThreatMap();
	CMetalManager* metalMgr = circuit->GetMetalManager();
	const CMetalData::Clusters& clusters = metalMgr->GetClusters();
	// Not enemy-held, and out of enemy weapon reach (influence is army balance, not coverage): builders keep the
	// threat check on escalation jobs, and would leave a covered site to go stale
	CMetalData::PointPredicate predicate = [inflMap, threatMap, metalMgr, &clusters](const int index) {
		const AIFloat3& pos = clusters[index].position;
		return metalMgr->IsClusterFinished(index) && (inflMap->GetInfluenceAt(pos) > -INFL_EPS)
			&& (threatMap->GetAllThreatAt(pos) <= THREAT_MIN);
	};
	const int index = metalMgr->FindNearestCluster(circuit->GetSetupManager()->GetLanePos(), predicate);
	return (index >= 0) ? clusters[index].position : GetBigGunPos(superDef);
}

bool CMilitaryManager::IsEscalationFront(const CCircuitDef* cdef) const
{
	return escalation.frontDefs.find(cdef->GetId()) != escalation.frontDefs.end();
}

int CMilitaryManager::RollEscalationDelay() const
{
	return escalation.delayMin + rand() % (escalation.delayMax - escalation.delayMin + 1);
}

void CMilitaryManager::UpdateEscalation()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	const int frame = circuit->GetLastFrame();
	const CCircuitDef::Id terraId = circuit->GetBuilderManager()->GetTerraDef()->GetId();

	// Enemies we know of (statics stay known out of sight until seen dying, or forgotten after 20 min).
	// Defs compared by id: allied AIs share the enemy list, and its units can carry another AI's CCircuitDef
	bool isEnemyTech = false;
	const CCircuitDef* techDef = nullptr;
	escalation.countered.clear();
	for (const auto& kv : circuit->GetEnemyManager()->GetEnemyUnits()) {
		const CCircuitDef* edef = kv.second->GetCircuitDef();
		if (edef == nullptr) {
			continue;
		}
		auto cit = escalation.counters.find(edef->GetId());
		if (cit != escalation.counters.end()) {
			escalation.countered.insert(cit->second.begin(), cit->second.end());
		}
		if (edef->GetId() == terraId) {
			circuit->GetAllyTeam()->SetTerraSeen();
		}
		if (!isEnemyTech && (escalation.enemyDefs.find(edef->GetId()) != escalation.enemyDefs.end())) {
			isEnemyTech = true;
			techDef = edef;
		}
	}

	// Allied team's mobile army, ours included: finished, no constructors or commanders (as the enemy sum)
	float allyArmy = 0.f;
	circuit->UpdateFriendlyUnits();
	for (const auto& kv : circuit->GetFriendlyUnits()) {
		CAllyUnit* au = kv.second;
		const CCircuitDef* cdef = au->GetCircuitDef();
		if (cdef == nullptr) {
			continue;
		}
		if (cdef->GetId() == terraId) {
			circuit->GetAllyTeam()->SetTerraSeen();
			continue;
		}
		if (!cdef->IsMobile() || cdef->IsBuilder() || cdef->IsRoleComm() || au->GetUnit()->IsBeingBuilt()) {
			continue;
		}
		allyArmy += cdef->GetCostM();
	}
	const float enemyArmy = circuit->GetEnemyManager()->GetMobileCostNoCommFaded(frame, enemyHalfLife);
	// Hysteresis: on at armyOn x, off below armyOff x. Escalation stops our reinforcements, so the ratio falls while
	// it is on; one threshold would switch it on and off every few seconds
	const float ratio = escalation.isOn ? escalation.armyOff : escalation.armyOn;
	const bool isArmy = (allyArmy > 0.f) && (allyArmy >= ratio * enemyArmy);
	const bool isTerra = !escalation.isNeedTerra || circuit->GetAllyTeam()->IsTerraSeen();

	const bool isTime = (frame >= escalation.sinceFrame);  // since: not before this much game time
	bool isOn = isTime && isArmy && isTerra && isEnemyTech;
	if (!isOn && escalation.isOn && isArmy && (frame < escalation.onFrame + escalation.minOnFrames)) {
		isOn = true;  // min_on: not off this soon after it turned on, unless the army fell below armyOff
	}
	if (isOn != escalation.isOn) {
		circuit->DLOG("ESCALATION %s: allied army %.0f m vs enemy %.0f m (need x%.1f), terraform %s, enemy tech %s",
				isOn ? "ON" : "OFF", allyArmy, enemyArmy, ratio,
				circuit->GetAllyTeam()->IsTerraSeen() ? "seen" : "not seen",
				(techDef != nullptr) ? techDef->GetDef()->GetName() : "none");
		escalation.isOn = isOn;
		if (isOn) {
			escalation.onFrame = frame;
		}
	}
	circuit->GetBuilderManager()->UpdateEscalation(isOn);
}

float CMilitaryManager::GetEnemyArmyRatio(float& enemyPerTeam, float& ours) const
{
	enemyPerTeam = circuit->GetEnemyManager()->GetMobileCostNoCommFaded(circuit->GetLastFrame(), enemyHalfLife)
			/ std::max(circuit->GetEnemyTeamSize(), 1);
	ours = armyCost;
	if (enemyPerTeam <= 0.f) {
		return -1.f;
	}
	// No army of ours: the enemy's counts as far ahead (the curve's last point)
	return (armyCost > 0.f) ? enemyPerTeam / armyCost : std::numeric_limits<float>::max();
}

void CMilitaryManager::UpdateDefenceTasks()
{
	/*
	 * Defend expansion
	 */
	const std::set<IFighterTask*>& tasks = GetTasks(IFighterTask::FightType::DEFEND);
	CMetalManager* mm = circuit->GetMetalManager();
//	CEconomyManager* em = circuit->GetEconomyManager();
//	CTerrainManager* tm = circuit->GetTerrainManager();
//	const CMetalData::Metals& spots = mm->GetSpots();
	const CMetalData::Clusters& clusters = mm->GetClusters();
//	const std::vector<CEnemyManager::SEnemyGroup>& enemyGroups = circuit->GetEnemyManager()->GetEnemyGroups();
	for (IFighterTask* task : tasks) {
		CDefendTask* dt = static_cast<CDefendTask*>(task);
//		if (dt->GetTarget() != nullptr) {
//			continue;
//		}
//		STerrainMapArea* area = dt->GetLeader()->GetArea();
//		CMetalData::PointPredicate predicate = [em, tm, area, &spots, &clusters](const int index) {
//			const CMetalData::MetalIndices& idcs = clusters[index].idxSpots;
//			for (int idx : idcs) {
//				if (!em->IsOpenSpot(idx) && tm->CanMoveToPos(area, spots[idx].position)) {
//					return true;
//				}
//			}
//			return false;
//		};
//		AIFloat3 center(tm->GetTerrainWidth() / 2, 0, tm->GetTerrainHeight() / 2);
//		int index = mm->FindNearestCluster(center, predicate);
//		if (index >= 0) {
//			dt->SetPosition(clusters[index].position);
//		}

		if (!IFighterTask::IsArmyType(dt->GetPromote())) {
			continue;
		}
//		int groupIdx = -1;
//		float minSqDist = std::numeric_limits<float>::max();
//		const AIFloat3& position = dt->GetPosition();
//		for (unsigned i = 0; i < enemyGroups.size(); ++i) {
//			const CEnemyManager::SEnemyGroup& group = enemyGroups[i];
//			const float sqDist = position.SqDistance2D(group.pos);
//			if (sqDist < minSqDist) {
//				minSqDist = sqDist;
//				groupIdx = i;
//			}
//		}
//		if (groupIdx >= 0) {
//			dt->SetMaxPower(std::max(minAttackers, enemyGroups[groupIdx].threat));
//		}
		dt->SetMaxPower(std::max(minAttackers, circuit->GetEnemyManager()->GetMaxGroupThreat()));
	}

	/*
	 * Porc update
	 */
	UpdatePreventSight();  // enemies near our mexes, half-taken clusters included (the sweep below skips those)

	const CChokeMap* chokeMap = circuit->GetChokeMap();
	if (chokeMap->GetConfig().isSpot && chokeMap->IsReady()) {
		SweepByTraffic();
		return;
	}
	decltype(defenceIdx) prevIdx = defenceIdx;
	while (defenceIdx < clusters.size()) {
		int index = defenceIdx++;
		if ((mm->IsClusterQueued(index) || mm->IsClusterFinished(index)) && IsOurCluster(index)) {
			MakeDefence(index);
			return;
		}
	}
	defenceIdx = 0;
	while (defenceIdx < prevIdx) {
		int index = defenceIdx++;
		if ((mm->IsClusterQueued(index) || mm->IsClusterFinished(index)) && IsOurCluster(index)) {
			MakeDefence(index);
			return;
		}
	}
}

void CMilitaryManager::UpdateDefence()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	const int frame = circuit->GetLastFrame();
	// Base towers: every entry due (the lists run latest first), each on its own
	for (auto ibd = buildDefence.begin(); ibd != buildDefence.end();) {
		BuildVector& list = ibd->second;
		for (int i = (int)list.size() - 1; (i >= 0) && (frame >= list[i].second); --i) {
			if (TryBaseTower(ibd->first, list[i].first, list[i].second)) {
				list.erase(list.begin() + i);
			}
		}
		ibd = list.empty() ? buildDefence.erase(ibd) : std::next(ibd);
	}

	// Hub towers, each on its own
	std::vector<SHubTower> waiting;
	for (const SHubTower& t : hubTowers) {
		if (!TryHubTower(t)) {
			waiting.push_back(t);
		}
	}
	hubTowers.swap(waiting);

	if (buildDefence.empty() && hubTowers.empty()) {
		circuit->GetScheduler()->RemoveTask(defend);
		defend = nullptr;
	}
}

bool CMilitaryManager::IsTurretEarly() const
{
	return circuit->GetLastFrame() < turretBudget.sinceFrame;
}

bool CMilitaryManager::IsWaiting(const CCircuitDef* def, int sinceFrame)
{
	// Not before budget.since; from then (or when due, if later) up to wait_sec for the balance
	const int waitFrom = std::max(sinceFrame, turretBudget.sinceFrame);
	return IsAccountTurret(def) && (IsTurretEarly()
		|| ((circuit->GetLastFrame() - waitFrom < turretBudget.waitFrames) && !CanAffordTurret(def->GetCostM())));
}

bool CMilitaryManager::TryBaseTower(const AIFloat3& pos, CCircuitDef* buildDef, int dueFrame)
{
	if (!buildDef->IsAvailable(circuit->GetLastFrame()) || (buildDef == sensorPlanner->GetPlannedDef())
		|| (buildDef->IsRoleAA() && IsAAPickerOn()))  // aa_turret places AA by what it guards, and only for enemy air
	{
		return true;
	}
	if (IsWaiting(buildDef, dueFrame)) {  // before the spot search, so a waiting turret doesn't search each second
		return false;
	}
	AIFloat3 buildPos = pos;
	// choke.spot.enable: an attacker goes to the best spot within the main tower's range
	const CChokeMap* chokeMap = circuit->GetChokeMap();
	if (chokeMap->GetConfig().isSpot) {
		const AIFloat3 spot = spotScorer->FindGuardSpot(buildDef, pos, chokeMap->GetMainRange());
		if (utils::is_valid(spot)) {
			buildPos = spot;
		}
	}
	if (!RefuseTurret(buildDef, buildPos, "base")) {  // turret.same_radius, turret.crowd_count
		TurretScope scope(this, TurretSpend::BASE);
		circuit->GetBuilderManager()->EnqueueTask(IBuilderTask::Priority::NORMAL, buildDef, buildPos,
												  IBuilderTask::BuildType::DEFENCE, 0.f, true, 0);
	}
	return true;
}

bool CMilitaryManager::TryHubTower(const SHubTower& t)
{
	if (t.hubId >= 0) {
		const CCircuitUnit* hub = circuit->GetTeamUnit(t.hubId);
		if ((hub == nullptr) || (hub->GetCircuitDef() != t.hubDef)) {
			return true;  // the building it guards is gone
		}
	}
	if (!t.def->IsAvailable(circuit->GetLastFrame())) {
		return true;
	}
	if (IsWaiting(t.def, t.frame)) {
		return false;
	}
	if (RefuseTurret(t.def, t.pos, "hub")) {  // turret.same_radius, turret.crowd_count
		return true;
	}
	TurretScope scope(this, TurretSpend::HUB);
	IBuilderTask* task = circuit->GetBuilderManager()->EnqueueTask(IBuilderTask::Priority::LOW, t.def, t.pos,
			IBuilderTask::BuildType::DEFENCE, 0.f, true, 0);
	if (t.isScored) {  // as the hub chain's own: its site on the blocking map
		task->SetFacing(UNIT_FACING_SOUTH);
		task->SetBuildPos(t.pos);
	}
	return true;
}

bool CMilitaryManager::HoldHubTower(CCircuitDef* def, const AIFloat3& pos, bool isScored, const CCircuitUnit* hub)
{
	if (!IsAccountTurret(def) || (!IsTurretEarly() && CanAffordTurret(def->GetCostM()))) {
		return false;
	}
	hubTowers.push_back({def, pos, isScored, (hub != nullptr) ? hub->GetId() : -1,
			(hub != nullptr) ? hub->GetCircuitDef() : nullptr, circuit->GetLastFrame()});
	StartDefend();
	return true;
}

bool CMilitaryManager::IsAAPickerOn() const
{
	return (aaPicker != nullptr) && aaPicker->IsEnabled();
}

bool CMilitaryManager::IsAccountTurret(const CCircuitDef* def) const
{
	return (turretPicker != nullptr) && (turretPicker->IsSilo(def)  // turret.silo: charged as the Cerberus, though unarmed
			|| (turretPicker->IsDefence(def) && (def->HasAntiLand() || def->HasAntiWater())));
}

void CMilitaryManager::StartDefend()
{
	if (defend == nullptr) {
		defend = std::make_shared<CGameTask>(&CMilitaryManager::UpdateDefence, this);
		circuit->GetScheduler()->RunTaskEvery(defend, FRAMES_PER_SEC);
	}
}

void CMilitaryManager::MakeBaseDefence(const AIFloat3& pos)
{
	if (baseDefence.empty() || (circuit->IsLoadSave() && (circuit->GetLastFrame() < 0))) {
		return;
	}
	buildDefence.push_back(std::make_pair(pos, baseDefence));
	const int frame = circuit->GetLastFrame();
	for (auto& entry : buildDefence.back().second) {  // a base set up late: its overdue towers due now, so they wait
		entry.second = std::max(entry.second, frame);   // for the account as long as an entry on time
	}
	StartDefend();
}

void CMilitaryManager::MarkPointOfInterest(CEnemyInfo* enemy)
{
	if (enemy->GetCircuitDef() != circuit->GetEconomyManager()->GetMexDef()) {  // TODO: if one of the list
		return;
	}
	int index = circuit->GetMetalManager()->FindNearestCluster(enemy->GetPos());
	SRaidPoint& rp = raidPath[index];
	rp.lastFrame = circuit->GetLastFrame();
	rp.units.insert(enemy);
	rp.weight = rp.units.size();  // TODO
}

void CMilitaryManager::ReactSuddenThreat(CEnemyInfo* enemy)
{
	CCircuitDef* edef = enemy->GetCircuitDef();
	// Turrets only: they are sudden once (first seen). A mobile enemy is sudden again at each return to LOS out of
	// radar, which at the edge of LOS can be several times a second
	if ((edef == nullptr) || edef->IsMobile() || !enemy->IsAttacker() || enemy->IsHidden()) {  // hidden: ignored (a mine)
		return;
	}
	const int frame = circuit->GetLastFrame();
	for (IFighterTask::FightType type : {IFighterTask::FightType::ATTACK, IFighterTask::FightType::GUNSHIP,
		IFighterTask::FightType::RAID, IFighterTask::FightType::RAID_DEFEND})
	{
		for (IFighterTask* task : GetTasks(type)) {
			static_cast<ISquadTask*>(task)->OnSuddenThreat(edef, enemy->GetPos(), frame);
		}
	}
	for (IFighterTask* task : GetTasks(IFighterTask::FightType::SCOUT)) {
		static_cast<CScoutTask*>(task)->OnSuddenThreat(enemy, frame);
	}
}

void CMilitaryManager::NoteEnemyKilled(const CEnemyInfo* enemy, int attackerId)
{
	attackBalance->NoteKill(attackerId, enemy->GetCost());
	if (!enemy->IsBeingBuilt()) {
		lossLog->OnEnemyKilled(attackerId, enemy->GetCost());
	}
	raidDefence->OnEnemyKilled(enemy, attackerId);
}

void CMilitaryManager::UnmarkPointOfInterest(CEnemyInfo* enemy)
{
	if (enemy->GetCircuitDef() != circuit->GetEconomyManager()->GetMexDef()) {  // TODO: if one of the list
		return;
	}
	int index = circuit->GetMetalManager()->FindNearestCluster(enemy->GetPos());
	SRaidPoint& rp = raidPath[index];
	rp.lastFrame = circuit->GetLastFrame();
	rp.units.erase(enemy);
	rp.weight = rp.units.size();  // TODO
}

IUnitTask* CMilitaryManager::DefaultMakeTask(CCircuitUnit* unit)
{
	// FIXME: Make central task assignment system.
	//        MilitaryManager should decide what tasks to merge.
	static const std::map<CCircuitDef::RoleT, IFighterTask::FightType> types = {
		{ROLE_TYPE(SCOUT),   IFighterTask::FightType::SCOUT},
		{ROLE_TYPE(RAIDER),  IFighterTask::FightType::RAID},
		{ROLE_TYPE(RIOT),    IFighterTask::FightType::DEFEND},
		{ROLE_TYPE(ARTY),    IFighterTask::FightType::ARTY},
		{ROLE_TYPE(AA),      IFighterTask::FightType::AA},
		{ROLE_TYPE(AH),      IFighterTask::FightType::AH},
		{ROLE_TYPE(BOMBER),  IFighterTask::FightType::BOMB},
		{ROLE_TYPE(SUPPORT), IFighterTask::FightType::SUPPORT},
		{ROLE_TYPE(MINE),    IFighterTask::FightType::SCOUT},  // FIXME
		{ROLE_TYPE(SUPER),   IFighterTask::FightType::SUPER},
	};
	IFighterTask* task = nullptr;
	CCircuitDef* cdef = unit->GetCircuitDef();
	if ((cdef->GetTargetPriority() != nullptr) && !cdef->IsMobile()) {
		return EnqueuePriorityArty();  // behaviour.json "target_tiers"
	}
	auto it = types.find(circuit->GetBindedRole(cdef->GetMainRole()));
	// Any main role with the scout attribute (scout as a secondary role) fills the scout quota first.
	// Units whose main role already leads to scouting keep their own path below and take no slot.
	if (IsQuotaScout(cdef) && IsScoutSlotFree(cdef)) {
		task = EnqueueTask(IFighterTask::FightType::SCOUT);
	}
	// While a hunt is on, new and repaired anti-heavy units join it, those with the support attribute too. Those with
	// artillery behaviour (as_artillery: Lance, Merlin, Phantom, Racketeer) always get their own artillery task, after a free guard slot
	const bool isAhUnit = (it != types.end()) && (it->second == IFighterTask::FightType::AH);
	const bool isAhArty = isAhUnit && IsAhArty(cdef);
	const bool isAhHunt = isAhUnit && !isAhArty && (cdef->IsRoleMine() || IsAhHunting());
	if (task != nullptr) {
		// scout picked above
	} else if (isAhHunt) {
		task = EnqueueAntiHeavy(unit);
	} else if (cdef->IsRoleSupport() && !isAhArty) {
		// Support (role or attribute), whatever the main role: an armed one is an attack unit (gathering, reinforce,
		// merge, rally; it joins whatever the speeds), an escort in groups led by a core (CAttackTask, quota.escort).
		// An unarmed one (shields) walks to a group, one it keeps up with first (CSupportTask), and never gets attack
		// orders. Neither takes guard slots
		task = IFighterTask::IsArmedUnit(cdef) ? EnqueueAttackBound(unit) : EnqueueTask(IFighterTask::FightType::SUPPORT);
	} else {
		// Any configured role may take a free guard slot (a constructor under threat now), unless it is a raider beside
		// a tracked raid (quota.raid_defence: it joins the main body, staying for that fight) or a solo hunter while a
		// raid is on (it anchors at a site; not one with no_raid_defence); else, quota.raid_defence (tier 1): while the
		// reserve is short, a new raider defends, and a scout takes a free approach
		const bool isSoloHunter = IsSoloHuntRole(cdef) && IFighterTask::IsArmedUnit(cdef);
		const bool isRaidNear = raidDefence->IsRole(cdef)
				&& raidDefence->IsRaidNear(unit->GetPos(circuit->GetLastFrame()));
		const bool isAnchor = isSoloHunter && raidDefence->IsRaidOn() && !cdef->IsAttrNoRaidDef();
		task = (isRaidNear || isAnchor) ? nullptr : FindGuardTask(unit);
		if (task == nullptr) {
			task = raidDefence->MakeTask(unit, isRaidNear);
		}
		if (task != nullptr) {
			// guard or defence group picked above
		} else if (isSoloHunter) {
			// quota.solo_hunt: alone on our ground until the one-off mex switch, then attack-bound
			task = EnqueueSoloHunt();
		} else if (it != types.end()) {
			switch (it->second) {
				case IFighterTask::FightType::RAID: {
					if (GetTasks(IFighterTask::FightType::RAID).empty()) {
						task = EnqueueDefend(IFighterTask::FightType::RAID, raid.min);
					}
				} break;
				case IFighterTask::FightType::AH: {
					// Artillery behaviour: its own task. Else no hunt (see above): the army; UpdateAhPull takes it out
					// once a heavy is seen
					task = isAhArty ? EnqueueAhArty() : EnqueueAttackBound(unit);
				} break;
				case IFighterTask::FightType::DEFEND: {
					task = EnqueueAttackBound(unit);  // see below
				} break;
				default: break;
			}
			if (task == nullptr) {
				task = EnqueueTask(it->second);
			}
		} else {
			// Attack-bound units start in a gathering (defend) group at base. While no attack task exists this
			// is the first army gathering to its power. Otherwise CDefendTask promotes it on its first update:
			// it reinforces the nearest stronger group it can join (EnqueueReinforce), or leaves as a small attack group.
			// quota.attack_merge.base_gather false: no gathering at all (EnqueueAttackBound)
			task = EnqueueAttackBound(unit);
		}
	}

	return task;
}

/*
 * "capture_hide" (behaviour.json, per unit): a capturer whose captured units cost more than
 * capture_hide x its own cost goes home and hides, because if it dies they go back to the enemy.
 * Its retreat task keeps it there until enough of them are gone to drop it below the line.
 */
void CMilitaryManager::UpdateCaptureHide()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	std::unordered_map<int, float> costByController;
	for (const auto& kv : capturedUnits) {
		costByController[kv.second.controllerId] += kv.second.cost;
	}

	for (CCircuitUnit* unit : army) {
		CCircuitDef* cdef = unit->GetCircuitDef();
		if (cdef->GetCaptureHide() <= 0.f) {
			continue;
		}
		auto it = costByController.find(unit->GetId());
		const float capturedCost = (it != costByController.end()) ? it->second : 0.f;
		unit->SetCaptureHide(capturedCost > cdef->GetCaptureHide() * cdef->GetCostM());

		const IUnitTask::Type type = unit->GetTask()->GetType();
		if (unit->IsCaptureHide() && (type != IUnitTask::Type::RETREAT) && (type != IUnitTask::Type::PLAYER)) {
			AssignTask(unit, EnqueueRetreat());
		}
	}
}

void CMilitaryManager::UpdateAhPull()
{
	// MakeTask sends a new anti-heavy unit to the army while no enemy heavy has been seen lately, and an anti-heavy
	// squad disbands once none has been seen for a while; without this pull the units stay in the army after a heavy
	// shows up
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	if (!IsEnemyHeavySeen(AH_HUNT_FRAMES)) {
		return;
	}
	for (CCircuitUnit* unit : army) {
		if ((circuit->GetBindedRole(unit->GetCircuitDef()->GetMainRole()) != ROLE_TYPE(AH))
			|| IsAhArty(unit->GetCircuitDef()))
		{
			continue;  // not anti-heavy, or artillery behaviour (its own task)
		}
		IUnitTask* task = unit->GetTask();
		if (task->GetType() != IUnitTask::Type::FIGHTER) {
			continue;  // retreat, player control, idle, ...
		}
		const IFighterTask::FightType type = static_cast<IFighterTask*>(task)->GetFightType();
		if (!IFighterTask::IsArmyType(type) && (type != IFighterTask::FightType::DEFEND)
			&& (type != IFighterTask::FightType::SUPPORT))  // support: only unarmed walkers now (armed ones are attack-bound)
		{
			continue;  // already anti-heavy, or a guard
		}
		if (task->GetState() == IUnitTask::State::DISENGAGE) {
			continue;  // fleeing: the next pass takes it
		}
		// Fighting: only for a heavy in weapon range (the group's targets are chaff to a long-reload anti-heavy weapon;
		// losing it now could tip the fight). Else one it reaches within 30 s, so a heavy across the map doesn't
		// empty the army. The next pass takes the others
		CCircuitDef* cdef = unit->GetCircuitDef();
		const float reach = (task->GetState() == IUnitTask::State::ENGAGE) ? cdef->GetMaxRange()
				: CAntiHeavyTask::GetHuntReach(cdef);
		if (IsQuarryWithin(unit, reach)) {
			AssignTask(unit, EnqueueAntiHeavy(unit));
		}
	}
}

bool CMilitaryManager::IsQuarryWithin(CCircuitUnit* unit, float range) const
{
	CCircuitDef* cdef = unit->GetCircuitDef();
	const AIFloat3& pos = unit->GetPos(circuit->GetLastFrame());
	for (auto& kv : circuit->GetEnemyInfos()) {
		CEnemyInfo* enemy = kv.second;
		if (!enemy->IsHidden() && enemy->IsInRadarOrLOS() && (pos.SqDistance2D(enemy->GetPos()) <= SQUARE(range))
			&& cdef->IsQuarry(enemy->GetCircuitDef()))
		{
			return true;
		}
	}
	return false;
}

bool CMilitaryManager::IsAhArty(const CCircuitDef* cdef) const
{
	return antiHeavy.isArtillery && (circuit->GetBindedRole(cdef->GetMainRole()) == ROLE_TYPE(AH))
			&& !cdef->IsAbleToFly() && !cdef->IsRoleMine() && !cdef->IsAttrMelee() && cdef->IsLongReload();
}

float CMilitaryManager::GetAhReadyDamage(CEnemyInfo* enemy, const IFighterTask* skip) const
{
	// Anti-heavy squads and anti-heavy units with artillery behaviour that target it (IFighterTask::SetTarget):
	// their units with a ready weapon and it in range
	const int frame = circuit->GetLastFrame();
	const AIFloat3& ePos = enemy->GetPos();
	float damage = 0.f;
	for (IFighterTask* task : enemy->GetTasks()) {
		const IFighterTask::FightType type = task->GetFightType();
		if ((task == skip) || !((type == IFighterTask::FightType::AH)
			|| ((type == IFighterTask::FightType::ARTY) && static_cast<CArtilleryTask*>(task)->IsAntiHeavy())))
		{
			continue;
		}
		for (CCircuitUnit* unit : task->GetAssignees()) {
			CCircuitDef* udef = unit->GetCircuitDef();
			if (unit->HasWeapon() && unit->IsWeaponReady(frame)
				&& (unit->GetPos(frame).SqDistance2D(ePos) <= SQUARE(udef->GetMaxRange())))
			{
				damage += udef->GetShotDamage();
			}
		}
	}
	return damage;
}

void CMilitaryManager::GetAhClaims(const IFighterTask* skip, F3Vec& outClaims, std::vector<int64_t>* outRanks) const
{
	outClaims.clear();
	if (outRanks != nullptr) {
		outRanks->clear();
	}
	auto addClaims = [&](const IFighterTask* task) {
		task->AddSpreadClaims(outClaims);
		if (outRanks != nullptr) {
			outRanks->resize(outClaims.size(), task->GetSpreadRank());
		}
	};
	for (IFighterTask* task : GetTasks(IFighterTask::FightType::AH)) {
		if (task != skip) {
			addClaims(task);
		}
	}
	for (IFighterTask* task : GetTasks(IFighterTask::FightType::ARTY)) {
		if ((task != skip) && static_cast<CArtilleryTask*>(task)->IsAntiHeavy()) {
			addClaims(task);
		}
	}
}

IFighterTask* CMilitaryManager::EnqueueAntiHeavy(CCircuitUnit* unit)
{
	if (!unit->GetCircuitDef()->IsRoleMine()) {
		for (IFighterTask* t : GetTasks(IFighterTask::FightType::AH)) {
			if (t->CanAssignTo(unit)) {
				return t;
			}
		}
	}
	return EnqueueTask(IFighterTask::FightType::AH);
}

bool CMilitaryManager::IsEnemyHeavySeen(int frames)
{
	const int frame = circuit->GetLastFrame();
	if (heavySeenFrame != frame) {  // once a frame: MakeTask asks for every new anti-heavy unit
		heavySeenFrame = frame;
		heavySeenAge = std::numeric_limits<int>::max();
		heavySightings.clear();
		if (circuit->GetEnemyManager()->GetEnemyCost(ROLE_TYPE(HEAVY)) >= 1.f) {  // else none is known: no scan
			for (auto& kv : circuit->GetEnemyInfos()) {
				const CEnemyInfo* enemy = kv.second;
				CCircuitDef* edef = enemy->GetCircuitDef();
				if ((edef == nullptr) || !edef->IsMobile() || !edef->IsEnemyRoleAny(CCircuitDef::RoleMask::HEAVY)) {
					continue;
				}
				const int lastSeen = enemy->GetData()->GetLastSeen();  // the frame it left radar
				const int age = enemy->IsInRadarOrLOS() ? 0 : (lastSeen >= 0) ? frame - lastSeen : -1;
				if (age >= 0) {
					heavySeenAge = std::min(heavySeenAge, age);
					heavySightings.push_back({enemy->GetPos(), age});
				}
			}
		}
	}
	return heavySeenAge < frames;
}

void CMilitaryManager::NoteAhRetreat(const AIFloat3& pos)
{
	ahRetreats.push_back({pos, circuit->GetLastFrame()});
}

bool CMilitaryManager::IsNearAhRetreat(const AIFloat3& pos, float radius)
{
	static constexpr int RETREAT_FRAMES = FRAMES_PER_SEC * 60;
	const int frame = circuit->GetLastFrame();
	ahRetreats.erase(std::remove_if(ahRetreats.begin(), ahRetreats.end(),
			[frame](const std::pair<AIFloat3, int>& r) { return frame >= r.second + RETREAT_FRAMES; }), ahRetreats.end());
	for (const auto& r : ahRetreats) {
		if (r.first.SqDistance2D(pos) < SQUARE(radius)) {
			return true;
		}
	}
	return false;
}

void CMilitaryManager::UpdateAhStats()
{
	// A shot: the weapon was ready a second ago and isn't now (anti-heavy reloads are long)
	const int frame = circuit->GetLastFrame();
	std::set<int> ready;
	auto note = [this, frame, &ready](IFighterTask* t, AhNote activity) {
		for (CCircuitUnit* unit : t->GetAssignees()) {
			NoteAh(unit->GetCircuitDef(), activity);
			if (unit->HasWeapon() && unit->IsWeaponReady(frame)) {
				ready.insert(unit->GetId());
			} else if (ahReady.find(unit->GetId()) != ahReady.end()) {
				NoteAh(unit->GetCircuitDef(), AhNote::SHOT);
			}
		}
	};
	for (IFighterTask* t : GetTasks(IFighterTask::FightType::AH)) {
		note(t, static_cast<CAntiHeavyTask*>(t)->GetActivity());
	}
	for (IFighterTask* t : GetTasks(IFighterTask::FightType::ARTY)) {  // anti-heavy units with artillery behaviour
		const CArtilleryTask* arty = static_cast<CArtilleryTask*>(t);
		if (arty->IsAntiHeavy()) {
			note(t, arty->GetAhActivity());
		}
	}
	ahReady.swap(ready);
}

void CMilitaryManager::LogAhStats()
{
	for (const auto& kv : ahStats) {
		const std::array<int, static_cast<int>(AhNote::_SIZE_)>& n = kv.second;
		auto at = [&n](AhNote note) { return n[static_cast<int>(note)]; };
		const int total = at(AhNote::HUNT) + at(AhNote::PARK) + at(AhNote::ENGAGE) + at(AhNote::FLEE);
		const float pct = (total > 0) ? 100.f / total : 0.f;
		circuit->DLOG("ANTIHEAVY last 60 s, %s: %i unit-s, hunting %.0f%%, parked %.0f%%, engaged %.0f%%, fleeing %.0f%%;"
				" %i shots, %i s with a radar-only heavy in range, %i flees, %i retreats, %i scoots, %i targets dropped",
				circuit->GetCircuitDef(kv.first)->GetDef()->GetName(), total, at(AhNote::HUNT) * pct,
				at(AhNote::PARK) * pct, at(AhNote::ENGAGE) * pct, at(AhNote::FLEE) * pct, at(AhNote::SHOT),
				at(AhNote::RADAR_ONLY), at(AhNote::FLEE_END), at(AhNote::RETREAT), at(AhNote::SCOOT), at(AhNote::DROP));
	}
	ahStats.clear();
}

void CMilitaryManager::Watchdog()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	for (CCircuitUnit* unit : army) {
		if (unit->GetTask()->GetType() == IUnitTask::Type::PLAYER) {
			continue;
		}
		auto commands = unit->GetUnit()->GetCurrentCommands();
		if (commands.empty()) {
			UnitIdle(unit);
		}
		utils::free_clear(commands);
	}
}

void CMilitaryManager::UpdateIdle()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	idleTask->Update();
}

void CMilitaryManager::UpdateFight()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	if (fightIterator >= fightUpdates.size()) {
		fightIterator = 0;
	}

	// stagger the Update's
	unsigned int n = (fightUpdates.size() / TEAM_SLOWUPDATE_RATE) + 1;

	while ((fightIterator < fightUpdates.size()) && (n != 0)) {
		IUnitTask* task = fightUpdates[fightIterator];
		if (task->IsDead()) {
			fightUpdates[fightIterator] = fightUpdates.back();
			fightUpdates.pop_back();
			ReleaseDeadTask(task);  // delete task (a unit still on it is moved off first)
		} else if (clusterPlanner->IsPaused(task)) {
			++fightIterator;  // quota.cluster: dormant, or walking in to a cluster (the planner orders it)
			n--;
		} else {
			const auto t0 = std::chrono::steady_clock::now();
			task->Update();
			if (!task->IsDead()) {
				task->LateUpdate();
			}
			// A slow one names itself (as SCOPED_TIME's CSlowScope): its fight type and size
			const int ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
			if (ms >= CSlowScope::SLOW_MS) {
				circuit->DLOG("SLOW %i | %i ms | fight task type %i, %i units", circuit->GetSkirmishAIId(), ms,
						static_cast<int>(static_cast<IFighterTask*>(task)->GetFightType()), (int)task->GetAssignees().size());
			}
			++fightIterator;
			n--;
		}
	}
}

void CMilitaryManager::UpdateClusters()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	clusterPlanner->Update();
}

void CMilitaryManager::UpdateFleeReach()
{
	const int frame = circuit->GetLastFrame();
	fleeReach->Prune(frame);
	static std::vector<IFighterTask*> polled;  // NOTE: micro-opt; Update may change the task sets
	polled.clear();
	auto poll = [this](IFighterTask* task) {
		if (!clusterPlanner->IsPaused(task)) {  // quota.cluster: walking in to a cluster, the planner orders it
			polled.push_back(task);
		}
	};
	for (IFighterTask* task : GetTasks(IFighterTask::FightType::SCOUT)) {
		poll(task);
	}
	for (IFighterTask::FightType type : {IFighterTask::FightType::RAID, IFighterTask::FightType::RAID_DEFEND}) {
		if (!fleeReach->IsOn() || !fleeReach->IsActive(type)) {
			continue;  // the log mode changes nothing: no poll
		}
		for (IFighterTask* task : GetTasks(type)) {
			poll(task);
		}
	}
	// quota.cluster: a cluster's raid group (raid mode) polls as a raid group
	if (fleeReach->IsOn() && fleeReach->IsActive(IFighterTask::FightType::RAID)) {
		for (IFighterTask* task : GetTasks(IFighterTask::FightType::CLUSTER)) {
			if (task->IsClusterRaid()) {
				poll(task);
			}
		}
	}
	for (IFighterTask* task : polled) {
		if (!task->IsDead() && task->PollFlee(frame)) {
			task->Update();
			if (!task->IsDead()) {
				task->LateUpdate();
			}
		}
	}
}

void CMilitaryManager::UpdateResign()
{
	const int frame = circuit->GetLastFrame();
	// 1v1 only: our ally team is just us (start script) and one enemy team (engine count less Gaia)
	if ((frame < resign.frame) || (circuit->GetAllyTeam()->GetSize() != 1) || (circuit->GetEnemyTeamSize() != 1)) {
		return;
	}

	CMetalManager* metalMgr = circuit->GetMetalManager();
	metalMgr->MarkAllyMexes();
	const int mexCount = metalMgr->GetMexCount();
	const int spotCount = metalMgr->GetSpots().size();

	// Army against army by metal value, commanders and constructors left out on both sides (a levelled commander
	// dwarfs any unit). Ours: the finished army. Theirs: every live mobile enemy seen in LOS, not faded
	const float ourMetal = armyCost;
	const float enemyMetal = circuit->GetEnemyManager()->GetMobileCostNoCommFaded(frame, 0.f);

	// No army left reads lost whatever we have seen of theirs (their artillery or bombers may never show)
	const bool isLost = (mexCount < resign.mexShare * spotCount)
			&& ((ourMetal <= 0.f) || (enemyMetal > resign.threatMult * ourMetal));
	if (!isLost) {
		if (resignSince >= 0) {
			circuit->LOG("RESIGN: no longer reads lost (frame %i)", frame);
			resignSince = -1;
		}
		return;
	}
	if (resignSince < 0) {
		resignSince = frame;
		circuit->LOG("RESIGN: reads lost (frame %i): mexes %i / %i spots, army metal %.0f vs enemy %.0f",
				frame, mexCount, spotCount, ourMetal, enemyMetal);
	}
	// It must read lost on every check for resign.holdFrames: a trade or a raid can look lost for a moment
	if (frame - resignSince >= resign.holdFrames) {
		circuit->LOG("RESIGN: now (frame %i)", frame);
		circuit->Surrender();
	}
}

namespace {

// An enemy the unit can aim at: its type known, in LOS, not hidden, in the unit's target category, and not a mobile
// building (a stream of Claw mines, or a silo's missile, never plants it)
bool IsPlantEnemy(const CCircuitDef* cdef, const CEnemyInfo* enemy)
{
	const CCircuitDef* edef = (enemy == nullptr) ? nullptr : enemy->GetCircuitDef();
	return (edef != nullptr) && enemy->IsInLOS() && !enemy->IsHidden()
		&& ((edef->GetCategory() & cdef->GetTargetCategory()) != 0) && !edef->IsMobileBuilding();
}

// edef's weapon range against rt (0: it can't hit that kind) plus slack reaches pos from ePos
bool IsInReachOf(const CCircuitDef* edef, const AIFloat3& ePos, const AIFloat3& pos, CCircuitDef::RangeType rt,
		float slack)
{
	const float range = edef->GetMaxRange(rt);
	return (range > 0.f) && (pos.SqDistance2D(ePos) <= SQUARE(range + slack));
}

// "light_plant": a one-unit squad's escape is its own step back. Artillery keeps its own flee (artillery_flee_margin)
bool IsLoneSquad(const IFighterTask* fighter)
{
	return (fighter->GetFightType() != IFighterTask::FightType::ARTY) && (fighter->GetAssignees().size() <= 1);
}

// "light_plant" step back's reach slack: 64 elmos more while stepping back, so it doesn't flip at the edge
float GetStepBackSlack(const CCircuitUnit::SPlant& plant)
{
	return plant.isStepBack ? SQUARE_SIZE * 8 : 0.f;
}

}  // namespace

/*
 * "plant" attribute (per unit, behaviour.json; Crabe): the unit never moves while
 *   a) its target or an armed enemy (IsCounted) in LOS that it can hit (its target category), not a mobile building
 *      (a stream of Claw mines), is within reach: for a
 *      Cannon the engine's height-adjusted range on a clear low arc (ballistics::IsShotClear, as static guns check),
 *      else its flat range; either x "plant".reach, so it walks on into range instead of stopping at the edge (once
 *      planted: x 1, so an enemy edging out but still in range doesn't move it). A
 *      planted unit whose weapon stands ready for "plant".idle_sec with only (a) holding isn't hitting: (a) is muted
 *      that long, so its task can move it, or
 *   b) a "plant".threats enemy that can fight, in LOS or on radar and in LOS within "plant".keep_sec (a recloaked
 *      Phantom shows on radar), has the unit within its weapon range. A blip never seen lately and a ghost don't count.
 * Planting stops the unit and sets hold position; while planted CCircuitUnit drops every move, fight, jump, gather
 * and orbit order (retreat included) and an attack becomes ZK's set-target (IsPlantHeld), and squads don't release
 * it as stuck. It unplants "plant".hold_sec after the reason last held: the type's move state comes back, the
 * set-target is cancelled and its task orders it again at once.
 *
 * "light_plant" attribute: plants for (a) only, whatever its task (b, the "plant".threats, doesn't count), with the
 * same "plant" reach, hold_sec and idle_sec, and in (a) any mobile enemy counts, armed or not (a constructor, a
 * paralysed unit). It plants on the first check that finds one in reach and stays planted unless it must move
 * (IsLightPlantReleased), then it unplants at once:
 *   - its task is a retreat (health), or its group of two or more runs (IFighterTask::IsEscaping: an attack or raid
 *     escape, low shields, a squad flee), or its artillery task flees (any size): until that ends;
 *   - step back: the threat where it stands reaches its task's escape line for the group's strength x
 *     "light_plant".danger (IFighterTask::IsUnitInDanger: the danger the squad pulls endangered units back for), or
 *     it is a one-unit group that runs (its group's escape is its own step back), and in both cases an enemy can
 *     actually reach it (FindEnemyReaching: its weapon range, plus 2 s of its walk), unless the group stands its
 *     ground (IsStandingGround: a fight in the base radius). It plants again once under that line x
 *     quota.danger_margin or 64 elmos out of reach, so one hit doesn't release it again. The threat map can't tell
 *     alone: it pads a turret's range by 190-250 elmos, so a unit that outranges it would never plant on it.
 * A unit with both attributes is a "plant" one.
 */
void CMilitaryManager::UpdatePlant()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	const int frame = circuit->GetLastFrame();
	if (isPlantThreats) {
		ReadPlantThreats(frame);
	}
	for (CCircuitUnit* unit : army) {
		const CCircuitDef* cdef = unit->GetCircuitDef();
		if (!cdef->IsAttrPlant() && !cdef->IsAttrLightPlant()) {
			continue;
		}
		const bool isLight = !cdef->IsAttrPlant();
		CCircuitUnit::SPlant& plant = unit->GetPlant();
		const bool isPlanted = unit->IsPlanted();
		const bool isPlayer = (unit->GetTask() == nullptr) || (unit->GetTask()->GetType() == IUnitTask::Type::PLAYER);
		const bool isLightAi = isLight && !isPlayer;
		const bool isLog = isLightAi && circuit->IsDebugLog();
		// "light_plant": free to move while it retreats or its group runs: unplant now, no reach query
		const bool isFree = isLightAi && IsLightPlantFree(unit, frame);
		const PlantReason reason = (isPlayer || isFree) ? PlantReason::NONE : GetPlantReason(unit, frame, isLight);
		// "light_plant" step back from a too-threatened spot: only asked when it is or would be planted; out of reach a
		// step back is over
		if (isLightAi && !isFree && !isPlanted && (reason == PlantReason::NONE)) {
			plant.isStepBack = false;
			if (isLog) {
				LogLightPlant(unit, frame, (frame < plant.muteFrame) ? "muted (idle watchdog)"
						: "beyond reach or no clear shot");
			}
		} else if (isFree || (isLightAi && IsLightStepBack(unit, frame))) {
			plant.idleFrame = -1;
			if (isPlanted) {
				Unplant(unit, false);
			}
			if (isLog) {
				const bool isRetreat = (unit->GetTask()->GetType() == IUnitTask::Type::RETREAT);
				LogLightPlant(unit, frame, !isFree ? "step back" : isRetreat ? "retreat" : "group escape",
						isFree ? nullptr : FindEnemyReaching(unit, unit->GetPos(frame), GetStepBackSlack(plant)));
			}
			continue;
		}

		// Idle watchdog: planted for a target only, and its weapon stands ready (not firing) for idle_sec
		if (isPlanted && (reason == PlantReason::TARGET) && unit->IsWeaponReady(frame)) {
			if (plant.idleFrame < 0) {
				plant.idleFrame = frame;
			} else if (frame - plant.idleFrame >= plantCfg.idleFrames) {
				plant.muteFrame = frame + plantCfg.idleFrames;
				plant.idleFrame = -1;
				Unplant(unit, false);
				if (isLog) {
					LogLightPlant(unit, frame, "idle watchdog: planted with its weapon ready for idle_sec", nullptr, false);
				}
				continue;
			}
		} else {
			plant.idleFrame = -1;
		}

		if (reason != PlantReason::NONE) {
			plant.frame = frame;  // the last frame the reason held
			if (!isPlanted) {
				TRY_UNIT(circuit, unit,
					unit->GetUnit()->Stop();
					unit->GetUnit()->SetMoveState(0);  // hold position: no chasing while idle
				)
				unit->ClearTarget();  // its task orders it again: an attack becomes set-target now
				unit->ForceUpdate(frame);
				plant.startFrame = frame;
			} else if (isLog && (frame - plant.startFrame >= FRAMES_PER_SEC)) {
				// a second to brake: still driving after it means an order got past the plant
				LogLightPlant(unit, frame, "planted, yet moving (pushed, or an order got past the plant)");
			}
		} else if (isPlanted && (isPlayer || (frame - plant.frame >= plantCfg.holdFrames))) {
			Unplant(unit, isPlayer);
		}
	}
}

void CMilitaryManager::LogLightPlant(CCircuitUnit* unit, int frame, const char* why, const CEnemyInfo* reacher,
		bool isMovingOnly)
{
	CCircuitUnit::SPlant& plant = unit->GetPlant();
	if (isMovingOnly) {
		if (frame < plant.logFrame) {
			return;
		}
		plant.logFrame = frame + FRAMES_PER_SEC;  // checked: the next check in a second
	}
	const float speed = unit->GetUnit()->GetVel().Length2D() * FRAMES_PER_SEC;  // elmos per second
	if (isMovingOnly && (speed < 10.f)) {
		return;  // standing: it isn't driving past anything
	}
	// The nearest enemy it can hit in LOS within its weapon range
	CCircuitDef* cdef = unit->GetCircuitDef();
	const AIFloat3& pos = unit->GetPos(frame);
	CEnemyInfo* nearest = nullptr;
	float nearestDist = std::numeric_limits<float>::max();
	float nearestRange = 0.f;
	for (int eId : circuit->GetCallback()->GetEnemyUnitIdsIn(pos, cdef->GetMaxRange(), false)) {
		CEnemyInfo* enemy = (eId == -1) ? nullptr : circuit->GetEnemyInfo(eId);
		if (!IsPlantEnemy(cdef, enemy)) {
			continue;
		}
		const float range = cdef->GetMaxRange(CCircuitDef::GetRangeType(enemy->GetCircuitDef(), enemy->GetPos()));
		const float dist = pos.distance2D(enemy->GetPos());
		if ((dist <= range) && (dist < nearestDist)) {
			nearest = enemy;
			nearestDist = dist;
			nearestRange = range;
		}
	}
	if (nearest == nullptr) {
		return;
	}
	plant.logFrame = frame + FRAMES_PER_SEC * 2;
	static const char* const taskNames[] = {"nil", "player", "idle", "wait", "retreat", "builder", "factory", "fighter"};
	static const char* const fightNames[] = {"rally", "guard", "defend", "scout", "raid", "attack", "bomb", "melee",
			"arty", "aa", "ah", "support", "super", "raid_defend", "cluster", "gunship"};
	static_assert(sizeof(fightNames) / sizeof(fightNames[0]) == static_cast<size_t>(IFighterTask::FightType::_SIZE_),
			"fightNames");
	const IUnitTask* task = unit->GetTask();
	const IFighterTask* fighter = (task->GetType() == IUnitTask::Type::FIGHTER) ? static_cast<const IFighterTask*>(task)
			: nullptr;
	const char* taskName = (fighter != nullptr) ? fightNames[static_cast<IFighterTask::FT>(fighter->GetFightType())]
			: taskNames[static_cast<int>(task->GetType())];
	const float reach = cdef->GetLightPlantReach(plantCfg.lightReach);
	// GetPlantReason skips a static enemy that can't fight (eco, nanoframe, paralysed) unless it is the unit's target
	const bool isSkipped = !nearest->IsCounted() && !nearest->GetCircuitDef()->IsMobile() && (nearest != unit->GetTarget());
	circuit->DLOG("LIGHT_PLANT: frame %i | %s (%i) at speed %.0f: %s | reached by %s (%i) | task %s (%i units) |"
			" %s (%i)%s at %.0f of range %.0f (reach %.0f) | health %.0f%% | threat here %.1f | mute %.1f s",
			frame, cdef->GetDef()->GetName(), unit->GetId(), speed, why,
			(reacher != nullptr) ? reacher->GetCircuitDef()->GetDef()->GetName() : "-",
			(reacher != nullptr) ? reacher->GetId() : -1, taskName, static_cast<int>(task->GetAssignees().size()),
			nearest->GetCircuitDef()->GetDef()->GetName(), nearest->GetId(), isSkipped ? " (unarmed static: no plant)" : "",
			nearestDist, nearestRange,
			nearestRange * reach, unit->GetHealthPercent() * 100.f,
			(fighter != nullptr) ? fighter->GetTaskThreatAt(unit, pos) : 0.f,
			std::max(0.f, float(plant.muteFrame - frame) / FRAMES_PER_SEC));
}

void CMilitaryManager::Unplant(CCircuitUnit* unit, bool isPlayer)
{
	unit->GetPlant().frame = -1;
	// Its task's move state (artillery and a parked anti-heavy squad hold), else its def's
	const IUnitTask* task = unit->GetTask();
	const int moveState = ((task != nullptr) && (task->GetType() == IUnitTask::Type::FIGHTER))
			? static_cast<const IFighterTask*>(task)->GetMoveState(unit) : unit->GetCircuitDef()->GetDefaultMoveState();
	TRY_UNIT(circuit, unit,
		unit->GetUnit()->SetMoveState(moveState);
		if (!isPlayer) {  // a player's own set-target stays
			unit->CmdCancelTarget();
		}
	)
	unit->ClearTarget();  // its task orders it again, the same target too
	unit->ForceUpdate(circuit->GetLastFrame());
}

void CMilitaryManager::ReadPlantThreats(int frame)
{
	plantThreats.clear();
	for (const auto& kv : circuit->GetEnemyManager()->GetEnemyUnits()) {
		CEnemyUnit* enemy = kv.second;
		CCircuitDef* edef = enemy->GetCircuitDef();
		if ((edef != nullptr) && (plantCfg.threats.find(edef->GetId()) != plantCfg.threats.end())
			&& !enemy->IsDead() && !enemy->IsIgnore() && enemy->IsCounted()
			&& enemy->IsSeenInLos(frame, plantCfg.keepFrames))
		{
			plantThreats.push_back(enemy);
		}
	}
}

bool CMilitaryManager::IsLightPlantFree(CCircuitUnit* unit, int frame) const
{
	const IUnitTask* task = unit->GetTask();
	if (task->GetType() != IUnitTask::Type::FIGHTER) {
		return task->GetType() == IUnitTask::Type::RETREAT;
	}
	const IFighterTask* fighter = static_cast<const IFighterTask*>(task);
	return !IsLoneSquad(fighter) && fighter->IsEscaping(frame);  // a lone one's escape is a step back
}

bool CMilitaryManager::IsLightStepBack(CCircuitUnit* unit, int frame)
{
	// From the danger line, until under it x quota.danger_margin. Not in a builder task (a commander)
	CCircuitUnit::SPlant& plant = unit->GetPlant();
	const IUnitTask* task = unit->GetTask();
	const IFighterTask* fighter = (task->GetType() == IUnitTask::Type::FIGHTER) ? static_cast<const IFighterTask*>(task) : nullptr;
	const float danger = std::max(unit->GetCircuitDef()->GetLightPlantDanger(plantCfg.lightDanger), 0.01f);
	const float share = danger * (plant.isStepBack ? dangerMargin : 1.f);
	// The threat map pads a turret's range by 190-250 elmos (its 64-elmo squares, slack_mod.all and .static, rounded
	// up): a unit that outranges it reads as endangered right where it fires from safely, and would be released there
	// for its task to walk it in. So the spot must also be in an enemy's reach. A one-unit group's escape (the same
	// padded danger) is its own step back, with the same test
	plant.isStepBack = (fighter != nullptr) && !fighter->IsStandingGround(frame)
			&& (fighter->IsUnitInDanger(unit, frame, share) || (IsLoneSquad(fighter) && fighter->IsEscaping(frame)))
			&& (FindEnemyReaching(unit, unit->GetPos(frame), GetStepBackSlack(plant)) != nullptr);
	return plant.isStepBack;
}

const CEnemyInfo* CMilitaryManager::FindEnemyReaching(CCircuitUnit* unit, const AIFloat3& pos, float slack) const
{
	static constexpr float CLOSE_SEC = 2.f;  // a mobile enemy's walk in this time counts: it reaches pos before we leave
	const CCircuitDef::RangeType rt = CCircuitDef::GetRangeType(unit->GetCircuitDef(), pos);
	for (const auto& kv : circuit->GetEnemyInfos()) {
		const CEnemyInfo* enemy = kv.second;
		if (enemy->IsHidden() || !enemy->IsCounted()) {  // IsCounted: armed, finished, its type known
			continue;
		}
		const CCircuitDef* edef = enemy->GetCircuitDef();
		if (IsInReachOf(edef, enemy->GetPos(), pos, rt, edef->GetSpeed() * CLOSE_SEC + slack)) {
			return enemy;
		}
	}
	return nullptr;
}

CMilitaryManager::PlantReason CMilitaryManager::GetPlantReason(CCircuitUnit* unit, int frame, bool isLight)
{
	CCircuitDef* cdef = unit->GetCircuitDef();
	const AIFloat3& pos = unit->GetPos(frame);

	// b) a threat has us in its range ("plant" only)
	const CCircuitDef::RangeType ourRt = CCircuitDef::GetRangeType(cdef, pos);
	if (!isLight) {
		for (CEnemyUnit* enemy : plantThreats) {
			if (IsInReachOf(enemy->GetCircuitDef(), enemy->GetPos(), pos, ourRt, 0.f)) {
				return PlantReason::THREAT;
			}
		}
	}

	// a) we can hit its target or an armed enemy in LOS from here. Plants within reach (light_plant: by default out to
	// its firing spots' band, 0.9-0.95 x range, so a unit at its spot plants); once planted it stays out to the full
	// range, so an enemy edging out past reach but still being hit doesn't move it (the idle watchdog frees it if the
	// weapon can't actually reach)
	const float reach = unit->IsPlanted() ? 1.f
			: isLight ? utils::clamp(cdef->GetLightPlantReach(plantCfg.lightReach), 0.1f, 1.f) : plantCfg.reach;
	const float maxRange = cdef->GetMaxRange() * reach;
	if ((maxRange <= 0.f) || (frame < unit->GetPlant().muteFrame)) {
		return PlantReason::NONE;
	}
	auto it = plantShells.find(cdef->GetId());
	if (it == plantShells.end()) {
		ballistics::SShell shell;
		CPriorityArtyTask::ReadShell(cdef, shell);  // no mount: not a cannon, flat range
		it = plantShells.emplace(cdef->GetId(), shell).first;
	}
	const ballistics::SShell& shell = it->second;
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	auto groundAt = [terrainMgr](float x, float z) {
		return std::max(terrainMgr->GetHeightAt(x, z), 0.f);  // shells fly over water
	};
	const CEnemyInfo* target = unit->GetTarget();
	const std::vector<int> enemies = circuit->GetCallback()->GetEnemyUnitIdsIn(pos, maxRange, false);
	for (int eId : enemies) {
		CEnemyInfo* enemy = (eId == -1) ? nullptr : circuit->GetEnemyInfo(eId);
		if (!IsPlantEnemy(cdef, enemy)) {
			continue;
		}
		const CCircuitDef* edef = enemy->GetCircuitDef();
		if (!enemy->IsCounted() && (enemy != target) && !(isLight && edef->IsMobile())) {
			continue;
		}
		const AIFloat3& ePos = enemy->GetPos();
		const float range = cdef->GetMaxRange(CCircuitDef::GetRangeType(edef, ePos)) * reach;
		if (range <= 0.f) {
			continue;
		}
		const bool isInReach = (shell.isCannon && !edef->IsAbleToFly())
				? ballistics::IsShotClear(pos.x, std::max(pos.y, 0.f) + ballistics::AIM_HEIGHT, pos.z,
						ePos.x, std::max(ePos.y, 0.f) + ballistics::AIM_HEIGHT, ePos.z, range, shell, groundAt)
				: (pos.SqDistance2D(ePos) <= SQUARE(range));
		if (isInReach) {
			return PlantReason::TARGET;
		}
	}
	return PlantReason::NONE;
}

/*
 * "drowned" (behaviour.json): a ground unit that ends up in water deeper than its move type allows (knocked or
 * pushed off a shore, dropped there, or the seabed terraformed under it) can't move or do anything useful.
 * After "time" seconds stuck there it self-destructs, so the squads and builder tasks waiting on it are freed.
 * @see CTerrainManager::IsStuckInWater. The order is sent once: CMD_SELFD toggles the countdown, the AI can't
 * read it back, and Zero-K gadgets (capture, unit given, mass self-D blocker) toggle it too.
 */
void CMilitaryManager::UpdateDrowned()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	const int frame = circuit->GetLastFrame();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	std::unordered_map<int, int> stillStuck;  // drops dead units and the ones that got out
	for (auto& kv : circuit->GetTeamUnits()) {
		CCircuitUnit* unit = kv.second;
		const AIFloat3& pos = unit->GetPos(frame);
		if (!terrainMgr->IsStuckInWater(unit->GetCircuitDef(), pos) || unit->GetUnit()->IsBeingBuilt()) {
			continue;
		}
		auto it = drownedSince.find(unit->GetId());
		int since = (it != drownedSince.end()) ? it->second : frame;
		if ((since >= 0) && (frame - since >= drownedFrames)) {
			TRY_UNIT(circuit, unit,
				unit->GetUnit()->SelfDestruct();
			)
			circuit->DLOG("DROWNED: frame %i | %s (%i) stuck in deep water at (%.0f, %.0f) for %.1f s, self-destruct",
					frame, unit->GetCircuitDef()->GetDef()->GetName(), unit->GetId(), pos.x, pos.z,
					float(frame - since) / FRAMES_PER_SEC);
			since = -1;
		}
		stillStuck.emplace(unit->GetId(), since);
	}
	drownedSince.swap(stillStuck);
}

void CMilitaryManager::AddArmyCost(CCircuitUnit* unit)
{
	AddResponse(unit);
	armyCost += unit->GetCircuitDef()->GetCostM();
}

void CMilitaryManager::DelArmyCost(CCircuitUnit* unit)
{
	DelResponse(unit);
	armyCost = std::max(armyCost - unit->GetCircuitDef()->GetCostM(), .0f);
}

void CMilitaryManager::UpdateAttackThreatFloor()
{
	// Metal value of the known enemy mobile army per enemy team against our army's, as economy.ms_pull_army
	float enemyPerTeam = 0.f, ours = 0.f;
	GetEnemyArmyRatio(enemyPerTeam, ours);
	const bool wasFloor = isAttackThreatFloor;
	if (ours < attackThreatFloor.on * enemyPerTeam) {
		isAttackThreatFloor = true;
	} else if (ours >= attackThreatFloor.off * enemyPerTeam) {
		isAttackThreatFloor = false;
	}  // else: keep, so the floor doesn't flip on every unit made or lost
	const bool isSwitch = (isAttackThreatFloor != wasFloor);
	// The numbers go to the log on every switch and every 30 s, so the floor can be checked against a game
	const int frame = circuit->GetLastFrame();
	if ((isSwitch || (frame >= attackThreatFloorLogFrame)) && circuit->IsDebugLog()) {  // the breakdown is for the log only
		attackThreatFloorLogFrame = frame + FRAMES_PER_SEC * 30;
		circuit->DLOG("THREAT FLOOR %s%s: army %.0f vs enemy %.0f metal per team (%.2f; on below %.2f, off from %.2f)",
				isAttackThreatFloor ? "on" : "off", isSwitch ? " (switched)" : "", ours, enemyPerTeam,
				(enemyPerTeam > 0.f) ? ours / enemyPerTeam : 0.f, attackThreatFloor.on, attackThreatFloor.off);
		// Where the two numbers come from: our army by type (metal, as compared; power, pwr_mod's view, for reference),
		// and the known enemies split into seen now and hidden (fading), all enemy teams together
		struct SType { int count = 0; float cost = 0.f; };
		std::map<const CCircuitDef*, SType> types;
		float armyPower = 0.f;
		for (CCircuitUnit* unit : army) {
			const CCircuitDef* cdef = unit->GetCircuitDef();
			SType& t = types[cdef];
			++t.count;
			t.cost += cdef->GetCostM();
			armyPower += cdef->GetPower();
		}
		std::vector<std::pair<const CCircuitDef*, SType>> top(types.begin(), types.end());
		std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.second.cost > b.second.cost; });
		std::string msg = utils::int_to_string(army.size(), "%i units") + utils::float_to_string(armyPower, ", power %.1f")
				+ "; top:";
		for (size_t i = 0; (i < top.size()) && (i < 6); ++i) {
			msg += " " + std::string(top[i].first->GetDef()->GetName()) + utils::int_to_string(top[i].second.count, " %ix")
					+ utils::float_to_string(top[i].second.cost, " %.0f");
		}
		circuit->DLOG("THREAT FLOOR ours: %s", msg.c_str());
		circuit->DLOG("THREAT FLOOR enemy: %s", circuit->GetEnemyManager()->GetMobileCostReport(frame, enemyHalfLife).c_str());
	}
	if (isSwitch && circuit->GetEconomyManager()->IsChat()) {
		// Public chat (economy.chat) (Game_sendTextMessage only runs "/" commands, as for the resign), with the numbers behind the
		// switch: enemy metal per team and our army's (as compared above), and the economy's mobile:static metal pull
		// with its army factor (economy.ms_pull_army; off before its since or with no enemy army known)
		const CEconomyManager* economyMgr = circuit->GetEconomyManager();
		const std::string chat = std::string("/say <CircuitAI> ") + (isAttackThreatFloor ? "Defending" : "Attacking")
				+ " | enemy metal: " + utils::float_to_string(enemyPerTeam, "%.0f")
				+ " | our metal: " + utils::float_to_string(ours, "%.0f")
				+ " | ms_pull: " + utils::float_to_string(economyMgr->GetPullMtoS(), "%.2f")
				+ ((economyMgr->GetPullMtoSArmyRatio() >= 0.f)
					? " (army x" + utils::float_to_string(economyMgr->GetPullMtoSArmyMult(), "%.2f") + ")"
					: std::string(" (army off)"));
		circuit->GetGame()->SendTextMessage(chat.c_str(), 0);
	}
}

} // namespace circuit
