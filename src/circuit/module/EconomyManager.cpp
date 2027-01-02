/*
 * EconomyManager.cpp
 *
 *  Created on: Sep 5, 2014
 *      Author: rlcevg
 */

#include "module/EconomyManager.h"
#include "module/BuilderManager.h"
#include "module/FactoryManager.h"
#include "module/MexBoard.h"
#include "module/MilitaryManager.h"
#include "setup/SetupManager.h"
#include "resource/MetalManager.h"
#include "resource/EnergyGrid.h"
#include "module/ChokeDefence.h"
#include "terrain/ChokeMap.h"
#include "terrain/TerrainManager.h"
#include "map/ThreatMap.h"
#include "map/InfluenceMap.h"
#include "unit/ally/AllyUnit.h"
#include "unit/enemy/EnemyUnit.h"
#include "task/IdleTask.h"
#include "task/RetreatTask.h"
#include "task/builder/BuildChain.h"
#include "task/builder/EnergyTask.h"
#include "task/builder/PylonTask.h"
#include "CircuitAI.h"
#include "util/GameAttribute.h"
#include "util/Scheduler.h"
#include "util/Utils.h"
#include "json/json.h"

#include "spring/SpringCallback.h"
#include "spring/SpringMap.h"

#include "AISCommands.h"
#include "Resource.h"
#include "Economy.h"
#include "Feature.h"
#include "FeatureDef.h"
#include "Team.h"
#include "Game.h"
#include "Log.h"

#include <algorithm>

namespace circuit {

#define STALL_REFILL	0.05f  // share of storage that ends a stall latch

using namespace springai;

#define PYLON_RANGE		500.0f
#define EXPAND_DEFENDED	0.3f  // choke.expand: score off a cluster behind a cut with towers at it
#define EXPAND_GATED	0.15f  // and behind a defensible cut without
#define PLOP_FIRST		5  // frames after the commander appears: the first try at its plop
#define OPENING_NO_SPOT	(FRAMES_PER_SEC * 20)  // economy.opening ends this long after the last open spot went

const char* RES_NAME_METAL = "Metal";
const char* RES_NAME_ENERGY = "Energy";

CEconomyManager::CEconomyManager(CCircuitAI* circuit)
		: IModule(circuit)
		, energyGrid(nullptr)
		, baseOnlyRadius(0.f)
		, fillDist(0.f)
		, tidalHeight(-10.f)
		, pylonDef(nullptr)
		, mexDef(nullptr)
		, storeDef(nullptr)
		, mexCount(0)
		, lastFacFrame(-1)
		, factoryIncome(0.f)
		, factoryTryFrame(0)
		, indexRes(0)
		, metalIncome(.0f)
		, energyIncome(.0f)
		, metalProduced(.0f)
		, metalUsed(.0f)
		, mspArmyFrame(0)
		, mspMexFrame(0)
		, buildSecFrame(0)
		, mspIncomeMult(1.f)
		, mspArmyMult(1.f)
		, mspMexMult(1.f)
		, mspMexX(0.f)
		, mspMapMult(1.f)
		, mspMapX(0.f)
		, mspLogFrame(0)
		, mspArmyRatio(-1.f)
		, isChat(false)
		, mspChatChange(0.f)
		, mspChatPull(-1.f)
		, mspChatFrame(0)
		, ecoFrame(-1)
		, isMetalEmpty(false)
		, isMetalFull(false)
		, isEnergyStalling(false)
		, isEnergyEmpty(false)
		, isMetalStall(false)
		, isEnergyStall(false)
		, metalCurFrame(-1)
		, metalPullFrame(-1)
		, energyCurFrame(-1)
		, energyPullFrame(-1)
		, energyUseFrame(-1)
		, metalCur(.0f)
		, metalPull(.0f)
		, energyCur(.0f)
		, energyPull(.0f)
		, energyUse(.0f)
		, geoSpotsFrame(-1)
		, geoThreat(1.f)
		, geoPriority(IUnitTask::Priority::HIGH)
		, geoMorphIncome(-1.f)
		, geoMorphFrame(0)
		, geoMorphing(nullptr)
		, gridLinkMaxPylons(6)
		, gridLinkMargin(1.1f)
{
	metalRes = circuit->GetCallback()->GetResourceByName(RES_NAME_METAL);
	energyRes = circuit->GetCallback()->GetResourceByName(RES_NAME_ENERGY);
	economy = circuit->GetCallback()->GetEconomy();

	metalIncomes.resize(INCOME_SAMPLES, 4.0f);  // Init metal income
	energyIncomes.resize(INCOME_SAMPLES, 6.0f);  // Init energy income

	// TODO: Use A* ai planning... or sth... STRIPS https://ru.wikipedia.org/wiki/STRIPS
	//       https://ru.wikipedia.org/wiki/Марковский_процесс_принятия_решений

	circuit->GetScheduler()->RunOnInit(std::make_shared<CGameTask>(&CEconomyManager::Init, this));

	/*
	 * factory handlers
	 */
	auto factoryFinishedHandler = [this](CCircuitUnit* unit) {
		lastFacFrame = this->circuit->GetLastFrame();
		int index = this->circuit->GetMetalManager()->FindNearestCluster(unit->GetPos(lastFacFrame));
		if (index >= 0) {
			clusterInfos[index].factory = unit;
		}
	};
	auto factoryDestroyedHandler = [this](CCircuitUnit* unit, CEnemyInfo* attacker) {
		if (unit->GetUnit()->IsBeingBuilt()) {
			return;
		}
		for (auto& info : clusterInfos) {
			if (info.factory == unit) {
				info.factory = nullptr;
			}
		}
	};

	/*
	 * resources
	 */
	auto energyFinishedHandler = [this](CCircuitUnit* unit) {
		const SEnergyExt* energyExt = energyDefs.GetAvailInfo(unit->GetCircuitDef());
		if (energyExt != nullptr) {
			const float income = energyExt->make;
			for (int i = 0; i < INCOME_SAMPLES; ++i) {
				energyIncomes[i] += income;
			}
			energyIncome += income;
		}
	};
	auto mexFinishedHandler = [this](CCircuitUnit* unit) {
		float income = unit->GetUnit()->GetRulesParamFloat("mexIncome", 0.f);
		for (int i = 0; i < INCOME_SAMPLES; ++i) {
			metalIncomes[i] += income;
		}
		metalIncome += income;
	};

	/*
	 * morph & plop
	 */
	auto comFinishedHandler = [this](CCircuitUnit* unit) {
		AddMorphee(unit);
		this->circuit->GetSetupManager()->SetCommander(unit);

		// The plop goes as soon as the game allows it (its facplop rules param, set a few frames after the commander
		// appears), not 1 s later
		this->circuit->GetScheduler()->RunTaskAfter(std::make_shared<CGameTask>(&CEconomyManager::StartCommander, this,
				unit->GetId(), FRAMES_PER_SEC - PLOP_FIRST), PLOP_FIRST);
	};
	auto comDestroyedHandler = [this](CCircuitUnit* unit, CEnemyInfo* attacker) {
		RemoveMorphee(unit);

		CSetupManager* setupMgr = this->circuit->GetSetupManager();
		CCircuitUnit* commander = setupMgr->GetCommander();
		if (commander == unit) {
			setupMgr->SetCommander(nullptr);
		}
	};

	float maxAreaDivCost = .0f;
	float maxStoreDivCost = .0f;
	CCircuitDef* commDef = circuit->GetSetupManager()->GetCommChoice();

	for (CCircuitDef& cdef : circuit->GetCircuitDefs()) {
		const std::map<std::string, std::string>& customParams = cdef.GetDef()->GetCustomParams();

		if (!cdef.IsMobile()) {
			if (cdef.GetDef()->IsNeedGeo()) {
				geoDefIds.insert(cdef.GetId());
			}

			if (commDef->CanBuild(&cdef)) {
				// pylon
				auto it = customParams.find("pylonrange");
				if (it != customParams.end()) {
					const float range = utils::string_to_float(it->second);
					float areaDivCost = M_PI * SQUARE(range) / cdef.GetCostM();
					if (maxAreaDivCost < areaDivCost) {
						maxAreaDivCost = areaDivCost;
						pylonDef = &cdef;  // armestor
						pylonRange = range;
					}
				}

				// storage
				float storeDivCost = cdef.GetDef()->GetStorage(metalRes) / cdef.GetCostM();
				if (maxStoreDivCost < storeDivCost) {
					maxStoreDivCost = storeDivCost;
					storeDef = &cdef;  // armmstor
				}

				// mex
				// BA: float metalConverts = unitDef->GetMakesResource(metalRes);
				//     float metalExtracts = unitDef->GetExtractsResource(metalRes);
				//     float netMetal = unitDef->GetResourceMake(metalRes) - unitDef->GetUpkeep(metalRes);
				if ((((it = customParams.find(               "ismex")) != customParams.end()) && (utils::string_to_int(it->second) == 1))
				||  (((it = customParams.find("metal_extractor_mult")) != customParams.end()) && (utils::string_to_int(it->second) > 0))) {
					finishedHandler[cdef.GetId()] = mexFinishedHandler;
					mexDef = &cdef;  // cormex
					cdef.SetIsMex(true);
				}
			}

			// factory
			if (cdef.GetDef()->IsBuilder() && cdef.IsBuilder()) {
				finishedHandler[cdef.GetId()] = factoryFinishedHandler;
				destroyedHandler[cdef.GetId()] = factoryDestroyedHandler;
			}

			// energy
			// BA: float netEnergy = unitDef->GetResourceMake(energyRes) - unitDef->GetUpkeep(energyRes);
			auto it = customParams.find("income_energy");
			if ((it != customParams.end()) && (utils::string_to_float(it->second) > 1)) {
				finishedHandler[cdef.GetId()] = energyFinishedHandler;
				energyDefs.AddDef(&cdef);

				// geothermal that morphs into an upgrade (energygeo -> energyheavygeo)
				if (IsGeoDef(&cdef) && (customParams.find("morphto") != customParams.end())) {
					finishedHandler[cdef.GetId()] = [this, energyFinishedHandler](CCircuitUnit* unit) {
						energyFinishedHandler(unit);
						geoMorphees.insert(unit);
					};
					destroyedHandler[cdef.GetId()] = [this](CCircuitUnit* unit, CEnemyInfo* attacker) {
						geoMorphees.erase(unit);
						if (geoMorphing == unit) {
							geoMorphing = nullptr;
						}
					};
				}
			}

		} else {

			// commander
			if (cdef.IsRoleComm()) {
				finishedHandler[cdef.GetId()] = comFinishedHandler;
				destroyedHandler[cdef.GetId()] = comDestroyedHandler;
			}
		}
	}

	ReadConfig();

	if (mexDef == nullptr) {
		mexDef = defaultDef;
	}
	if (pylonDef == nullptr) {
		pylonDef = defaultDef;
		pylonRange = PYLON_RANGE;
	}
}

CEconomyManager::~CEconomyManager()
{
	delete metalRes;
	delete energyRes;
	delete economy;
}

void CEconomyManager::ReadConfig()
{
	const Json::Value& root = circuit->GetSetupManager()->GetConfig();
	const std::string& cfgName = circuit->GetSetupManager()->GetConfigName();
	const Json::Value& econ = root["economy"];
	// eps_step: a number, or [[<seconds>, <eps_step>], ...] over game time; missing = 0.25
	const Json::Value& eps = econ["eps_step"];
	if (eps.isNumeric()) {
		ecoStepCurve = {{0.f, eps.asFloat()}};
	} else {
		CMilitaryManager::ReadCurve(circuit, eps, "economy.eps_step", "seconds", ecoStepCurve);
	}
	UpdateEcoFactor();
	metalMod = (1.f - econ.get("excess", -1.f).asFloat());
	const Json::Value& recl = econ["reclaim"];
	reclaimValueExp = recl.get("value_exp", 0.5f).asFloat();
	reclaimHelperSec = std::max(recl.get("helper_sec", 20.f).asFloat(), 0.f);
	reclaimUntakenSec = std::max(recl.get("untaken_sec", 30.f).asFloat(), 1.f);
	reclaimStoreAt = recl.get("store_at", 0.7f).asFloat();
	const Json::Value& travel = recl["travel"];
	reclaimTravelMetal = travel.get("metal", 2000.f).asFloat();
	reclaimTravelFloor = travel.get("floor", 5.f).asFloat();
	auto readTravel = [&travel](const char* key, float defMaxSec) {
		const Json::Value& sec = travel[key];  // [<seconds at 1 metal>, <seconds at travel.metal>]
		return SReclaimTravel{sec.get((unsigned)0, 1.f).asFloat(), sec.get((unsigned)1, defMaxSec).asFloat()};
	};
	reclaimTravel = readTravel("sec", 30.f);
	reclaimTravelStarved = readTravel("starved_sec", 60.f);
	const Json::Value& swch = econ["switch"];
	const int minSwitch = swch.get((unsigned)0, 800).asInt();
	const int maxSwitch = swch.get((unsigned)1, 900).asInt();
	switchTime = (minSwitch + rand() % (maxSwitch - minSwitch + 1)) * FRAMES_PER_SEC;
	factoryIncome = std::max(econ.get("factory_income", 40.f).asFloat(), 0.f);

	{
		const Json::Value& bd = econ["build_delay"];
		float value = bd[0].get((unsigned)0, -1.f).asFloat();
		bdInfo.startDelay = (value > 0.f) ? (value * FRAMES_PER_SEC) : 0;
		bdInfo.startFrame = bd[0].get((unsigned)1, 0).asInt() * FRAMES_PER_SEC;
		value = bd[1].get((unsigned)0, -1.f).asFloat();
		bdInfo.endDelay = (value > 0.f) ? (value * FRAMES_PER_SEC) : 0;
		bdInfo.endFrame = bd[1].get((unsigned)1, 0).asInt() * FRAMES_PER_SEC;
		bdInfo.fraction = (bdInfo.endFrame != bdInfo.startFrame)
				? float(bdInfo.endDelay - bdInfo.startDelay) / (bdInfo.endFrame - bdInfo.startFrame)
				: 0.f;
		buildDelay = bdInfo.startDelay;
	}

	const Json::Value& energy = econ["energy"];
	{
		const Json::Value& factor = energy["factor"];
		efInfo.startFactor = factor[0].get((unsigned)0, 0.5f).asFloat();
		efInfo.startFrame = factor[0].get((unsigned)1, 300 ).asInt() * FRAMES_PER_SEC;
		efInfo.endFactor = factor[1].get((unsigned)0, 2.0f).asFloat();
		efInfo.endFrame = factor[1].get((unsigned)1, 3600).asInt() * FRAMES_PER_SEC;
		efInfo.fraction = (efInfo.endFrame != efInfo.startFrame)
				? (efInfo.endFactor - efInfo.startFactor) / (efInfo.endFrame - efInfo.startFrame)
				: 0.f;
		energyFactor = efInfo.startFactor;
	}

	pylonLinkInc = energy.get("link_inc", 16.0f).asFloat();
	linkStuckFrames = std::max(energy.get("link_stuck_sec", 30).asInt(), 0) * FRAMES_PER_SEC;
	const Json::Value& pylonInc = energy["pylon_inc"];
	pylonIncCenter = pylonInc.get("center", 30.0f).asFloat();
	pylonIncNode = pylonInc.get("node", 20.0f).asFloat();
	pylonIncLink = pylonInc.get("link", 40.0f).asFloat();
	pylonEnergyInc = energy.get("pylon_energy_inc", 0.f).asFloat();

	auto readDefs = [this, &cfgName](const Json::Value& names, std::set<CCircuitDef*>& outDefs) {
		for (const Json::Value& name : names) {
			CCircuitDef* cdef = circuit->GetCircuitDef(name.asCString());
			if (cdef == nullptr) {
				circuit->LOG("CONFIG %s: has unknown UnitDef '%s'", cfgName.c_str(), name.asCString());
			} else {
				outDefs.insert(cdef);
			}
		}
	};
	readDefs(energy["fill"]["unit"], fillDefs);
	fillDist = std::max(energy["fill"].get("max_dist", 1500.f).asFloat(), 0.f);
	const Json::Value& baseOnly = energy["base_only"];  // also the older plain list of names
	readDefs(baseOnly.isObject() ? baseOnly["unit"] : baseOnly, baseOnlyDefs);
	baseOnlyRadius = baseOnly.isObject() ? baseOnly.get("radius", 1500.f).asFloat() : 1500.f;

	{
		const Json::Value& gridLink = energy["grid_link"];
		gridLinkMaxPylons = std::max(gridLink.get("max_pylons", 6).asInt(), 0);
		gridLinkMargin = std::max(gridLink.get("margin", 1.1f).asFloat(), 1.f);
		Json::Value producers = gridLink["producers"];
		if (producers.isNull()) {
			for (const char* name : {"energyfusion", "energyheavygeo", "energysingu"}) {
				producers.append(name);
			}
		}
		readDefs(producers, gridLinkProducers);
	}

	{
		const Json::Value& over = energy["overflow"];
		overflow.waste = std::max(over.get("waste", 5.f).asFloat(), 0.f);
		overflow.highInc = over.get("high_inc", 250.f).asFloat();
		Json::Value hold = over["hold"];
		if (hold.isNull()) {
			for (const char* name : {"energyfusion", "energysingu"}) {
				hold.append(name);
			}
		}
		readDefs(hold, overflow.hold);
	}

	{
		const Json::Value& geo = energy["geo"];
		geoThreat = geo.get("threat", 1.0f).asFloat();
		const std::string prio = geo.get("priority", "high").asString();
		geoPriority = (prio == "low") ? IUnitTask::Priority::LOW
				: (prio == "normal") ? IUnitTask::Priority::NORMAL
				: IUnitTask::Priority::HIGH;
		if ((prio != "low") && (prio != "normal") && (prio != "high")) {
			circuit->LOG("CONFIG %s: economy.energy.geo.priority: unknown value '%s', using 'high'", cfgName.c_str(), prio.c_str());
		}
		const Json::Value& morph = geo["morph"];
		geoMorphIncome = morph.get((unsigned)0, -1.f).asFloat();
		geoMorphFrame = morph.get((unsigned)1, 0).asInt() * FRAMES_PER_SEC;
	}

	// Energy built behind the base, away from the enemy, instead of at the nearest mex spot
	const Json::Value& rear = energy["rear"];
	for (const std::string& name : rear.getMemberNames()) {
		CCircuitDef* cdef = circuit->GetCircuitDef(name.c_str());
		if (cdef == nullptr) {
			circuit->LOG("CONFIG %s: has unknown UnitDef '%s'", cfgName.c_str(), name.c_str());
			continue;
		}
		const Json::Value& r = rear[name];
		SRearInfo info;
		info.minDist = std::max(r.get("min", 0.f).asFloat(), 0.f);
		info.maxDist = r.get("max", 1200.f).asFloat();
		if (info.maxDist < info.minDist + SQUARE_SIZE * 16) {
			circuit->LOG("CONFIG %s: economy.energy.rear.%s max %.0f is below min %.0f + 128, using %.0f", cfgName.c_str(),
					name.c_str(), info.maxDist, info.minDist, info.minDist + SQUARE_SIZE * 16);
			info.maxDist = info.minDist + SQUARE_SIZE * 16;
		}
		info.isLink = r.get("link", true).asBool();
		const Json::Value& relax = r["relax"];
		info.relaxSteps = std::max(relax.get("steps", 2).asInt(), 0);
		info.relaxGrow = std::max(relax.get("grow", 0.5f).asFloat(), 0.f);
		info.relaxTurn = utils::clamp(relax.get("turn", 30.f).asFloat(), 0.f, 90.f);
		info.isAnywhere = relax.get("anywhere", true).asBool();
		info.pos = -RgtVector;
		info.facing = UNIT_COMMAND_BUILD_NO_FACING;
		info.nextFrame = 0;
		rearInfos[cdef] = info;
	}

	std::vector<std::pair<std::string, int>> engies;
	std::string type = circuit->GetTerrainManager()->IsWaterMap() ? "water" : "land";
	const Json::Value& surf = energy[type];
	for (const std::string& engy : surf.getMemberNames()) {
		const int min = surf[engy][0].asInt();
		const int max = surf[engy].get(1, min).asInt();
		const int limit = min + rand() % (max - min + 1);
		engies.push_back(std::make_pair(engy, limit));
	}

	for (unsigned i = 0; i < engies.size(); ++i) {
		const char* name = engies[i].first.c_str();
		CCircuitDef* cdef = circuit->GetCircuitDef(name);
		if (cdef == nullptr) {
			circuit->LOG("CONFIG %s: has unknown UnitDef '%s'", cfgName.c_str(), name);
			continue;
		}
		engyLimits[cdef] = engies[i].second;
	}

	// NOTE: Must have
	defaultDef = circuit->GetCircuitDef(econ["default"].asCString());
	if (defaultDef == nullptr) {
		throw CException("economy.default");
	}
}

void CEconomyManager::Init()
{
	energyGrid = circuit->GetAllyTeam()->GetEnergyGrid().get();
	tidalHeight = circuit->GetGame()->GetRulesParamFloat("tidalHeight", -10.f);  // unit_windmill_control

	const size_t clSize = circuit->GetMetalManager()->GetClusters().size();
	clusterInfos.resize(clSize, {nullptr, -FRAMES_PER_SEC});
	const size_t spSize = circuit->GetMetalManager()->GetSpots().size();
	openSpots.resize(spSize, true);

	const Json::Value& econ = circuit->GetSetupManager()->GetConfig()["economy"];
	const Json::Value& mexCap = econ["mex_max"];
	const float mm = mexCap.get((unsigned)0, 2.f).asFloat();
	mexMax = (mm < 1.f) ? decltype(mexMax)(mm * spSize) : std::numeric_limits<decltype(mexMax)>::max();
	isAllyMexMax = mexCap.get((unsigned)1, true).asBool();
	mexJobMod = std::max(econ.get("mex_jobs", 1.5f).asFloat(), 0.f);
	const Json::Value& mexFront = econ["mex_front"];
	{
		// bias and comm_bias: a number, or [[<density>, <bias>], ...] at the map player density (as
		// response.<role>.density_curve, but the curve gives the bias itself: linear between points, flat beyond the
		// ends, may be negative); fixed for the game, clamped to [-0.9, 0.9]
		const std::string& cfgName = circuit->GetSetupManager()->GetConfigName();
		const float density = CMilitaryManager::GetMapDensity(circuit);
		auto readBias = [this, &cfgName, density](const Json::Value& value, const char* key, float def) {
			if (value.isNull()) {
				return def;
			}
			if (value.isNumeric()) {
				return value.asFloat();
			}
			std::vector<std::pair<float, float>> curve;
			if (value.isArray()) {
				for (const Json::Value& pt : value) {
					if (!pt.isArray() || (pt.size() < 2) || !pt[0].isNumeric() || !pt[1].isNumeric()) {
						circuit->LOG("CONFIG %s: mex_front.%s points must be [<density>, <bias>]", cfgName.c_str(), key);
						continue;
					}
					curve.emplace_back(pt[0].asFloat(), pt[1].asFloat());
				}
			} else {
				circuit->LOG("CONFIG %s: mex_front.%s must be a number or a list of [<density>, <bias>] points",
						cfgName.c_str(), key);
			}
			if (curve.empty()) {
				return def;
			}
			std::sort(curve.begin(), curve.end());
			const float bias = utils::eval_curve(curve, density);
			circuit->DLOG("DENSITY: mex_front.%s %.3f (map player density %.2f)", key, bias, density);
			return bias;
		};
		mexFrontBias = utils::clamp(readBias(mexFront["bias"], "bias", 0.15f), -0.9f, 0.9f);
		// missing = bias
		mexFrontCommBias = utils::clamp(readBias(mexFront["comm_bias"], "comm_bias", mexFrontBias), -0.9f, 0.9f);
	}
	mexFrontClusters = std::max(mexFront.get("clusters", 3).asInt(), 1);
	mexFrontStarted = utils::clamp(mexFront.get("started", 0.3f).asFloat(), 0.f, 0.9f);

	// Seconds for this map: a number, or a map size curve (CMilitaryManager::ReadMapSeconds)
	{
		const float mapSize = std::sqrt(float(CTerrainManager::GetTerrainWidth()) * CTerrainManager::GetTerrainHeight()) / 512.f;
		// mex_escort: missing = 300 s
		const float escortSec = CMilitaryManager::ReadMapSeconds(circuit, econ["mex_escort"], "mex_escort", 300.f);
		mexEscortFrame = escortSec * FRAMES_PER_SEC;
		// opening: {"fair_share": <ally team's mexes / its fair share of spots>, "time": <seconds or curve>,
		// "log": <OPENING lines>}; both 0 = no opening rules
		const Json::Value& opening = econ["opening"];
		openingFairShare = std::max(opening.get("fair_share", 0.68f).asFloat(), 0.f);
		const float openingSec = CMilitaryManager::ReadMapSeconds(circuit, opening["time"], "opening.time", 0.f);
		openingEnd = openingSec * FRAMES_PER_SEC;  // 0 = no time limit
		isOpening = ((openingEnd > 0) || (openingFairShare > 0.f)) && (spSize > 0);
		// The log runs until the opening ends (UpdateOpening cuts it short)
		openingLogEnd = (isOpening && opening.get("log", true).asBool())
				? ((openingEnd > 0) ? openingEnd : std::numeric_limits<int>::max() / 2) : -1;
		circuit->DLOG("mex_escort: map size %.1f -> %.0f seconds; opening %.0f seconds, fair share %.2f", mapSize,
				escortSec, isOpening ? openingSec : 0.f, isOpening ? openingFairShare : 0.f);
	}

	const Json::Value& pull = econ["ms_pull"];
	mspInfos.reserve(pull.size());
	mspInfos.push_back(SPullMtoS {
		.pull = pull[0].get((unsigned)0, 1.0f).asFloat(),
		.mex = (int)(pull[0].get((unsigned)1, 0.0f).asFloat() * spSize),
		.fraction = 0.f
	});
	for (unsigned i = 1; i < pull.size(); ++i) {
		SPullMtoS mspInfoEnd;
		mspInfoEnd.pull = pull[i].get((unsigned)0, 0.25f).asFloat();
		mspInfoEnd.mex = pull[i].get((unsigned)1, 0.75f).asFloat() * spSize;
		mspInfoEnd.fraction = 0.f;
		mspInfos.push_back(mspInfoEnd);
		SPullMtoS& mspInfoBegin = mspInfos[i - 1];
		mspInfoBegin.fraction = (mspInfoEnd.mex != mspInfoBegin.mex)
				? (mspInfoEnd.pull - mspInfoBegin.pull) / (mspInfoEnd.mex - mspInfoBegin.mex)
				: 0.f;
	}
	std::sort(mspInfos.begin(), mspInfos.end());
	pullMtoS = mspInfos.front().pull;

	// ms_pull multipliers (ms_pull_income, ms_pull_army): [[<x>, <mult >= 0>], ...], linear between points and
	// clamped at the ends; a missing key takes the defaults below, [] turns that multiplier off
	{
		const std::string& cfgName = circuit->GetSetupManager()->GetConfigName();
		auto readCurve = [this, &cfgName](const Json::Value& value, const char* key,
				std::vector<std::pair<float, float>> def) {
			if (value.isNull()) {
				return def;
			}
			std::vector<std::pair<float, float>> curve;
			if (!value.isArray()) {
				circuit->LOG("CONFIG %s: %s must be a list of [<x>, <multiplier>] points, using none", cfgName.c_str(), key);
				return curve;
			}
			for (const Json::Value& pt : value) {
				if (!pt.isArray() || (pt.size() < 2) || !pt[0].isNumeric() || !pt[1].isNumeric() || (pt[1].asFloat() < 0.f)) {
					circuit->LOG("CONFIG %s: %s points must be [<x>, <multiplier >= 0>]", cfgName.c_str(), key);
					continue;
				}
				curve.emplace_back(pt[0].asFloat(), pt[1].asFloat());
			}
			std::sort(curve.begin(), curve.end());
			return curve;
		};
		mspIncomeCurve = readCurve(econ["ms_pull_income"], "economy.ms_pull_income", {{30.f, 1.f}, {160.f, 0.7f}});
		const Json::Value& army = econ["ms_pull_army"];
		if (!army.isNull() && !army.isObject()) {
			circuit->LOG("CONFIG %s: economy.ms_pull_army must be {\"since\", \"curve\"}, using the defaults", cfgName.c_str());
		}
		const bool isArmy = army.isObject();
		mspArmyCurve = readCurve(isArmy ? army["curve"] : Json::Value(), "economy.ms_pull_army.curve", {{0.5f, 1.3f}, {2.f, 0.7f}});
		mspArmyFrame = std::max(isArmy ? army.get("since", 300.f).asFloat() : 300.f, 0.f) * FRAMES_PER_SEC;
		// ms_pull_mex: as build_chain.json porcupine.budget.mex; ms_pull_map: x = map player density (as
		// response.<role>.density_curve); missing or [] = x1
		mspMexCurve = readCurve(econ["ms_pull_mex"], "economy.ms_pull_mex", {});
		mspMexMult = utils::eval_curve(mspMexCurve, 0.f);
		const std::vector<std::pair<float, float>> mapCurve = readCurve(econ["ms_pull_map"], "economy.ms_pull_map", {});
		// Map player density: shortest edge x half the longest (area / 2) in 512-elmo squares / allied team size
		mspMapX = CMilitaryManager::GetMapDensity(circuit);
		mspMapMult = utils::eval_curve(mapCurve, mspMapX);
		circuit->DLOG("MS_PULL config: map x%.2f (density %.1f), mex curve (%u points)",
				mspMapMult, mspMapX, (unsigned)mspMexCurve.size());
		const Json::Value& buildSec = econ["build_sec"];
		if (!buildSec.isNull() && !buildSec.isObject()) {
			circuit->LOG("CONFIG %s: economy.build_sec must be {\"since\", \"curve\"}, off", cfgName.c_str());
		}
		const bool isBuildSec = buildSec.isObject();
		buildSecCurve = readCurve(isBuildSec ? buildSec["curve"] : Json::Value(), "economy.build_sec.curve", {});
		pylonIncCurve = readCurve(econ["energy"]["pylon_inc_time"], "economy.energy.pylon_inc_time", {});
		buildSecFrame = std::max(isBuildSec ? buildSec.get("since", 0.f).asFloat() : 0.f, 0.f) * FRAMES_PER_SEC;
		isChat = circuit->IsDebugLog() && econ.get("chat", false).asBool();  // debug_log false: off
		mspChatChange = isChat ? std::max(econ.get("ms_pull_chat", 0.25f).asFloat(), 0.f) : 0.f;
	}

	CSetupManager::StartFunc subinit = [this](const AIFloat3& pos) {
		metalProduced = economy->GetCurrent(metalRes) * metalMod;

		CScheduler* scheduler = circuit->GetScheduler().get();
		CAllyTeam* allyTeam = circuit->GetAllyTeam();
		if (circuit->IsCommMerge() && !circuit->IsLoadSave()) {
			const int spotId = circuit->GetMetalManager()->FindNearestSpot(pos);
			const int clusterId = (spotId < 0) ? -1 : circuit->GetMetalManager()->GetCluster(spotId);
			int ownerId = allyTeam->GetClusterTeam(clusterId).teamId;
			if (ownerId < 0) {
				ownerId = circuit->GetTeamId();
				allyTeam->OccupyCluster(clusterId, ownerId);
			} else if (ownerId != circuit->GetTeamId()) {
				// Resign
				circuit->Resign(ownerId, economy);
				return;
			}
			// FIXME: DEBUG
//			CCircuitUnit* commander = circuit->GetSetupManager()->GetCommander();
//			if (commander == nullptr) {
//				commander = circuit->GetTeamUnits().begin()->second;
//			}
//			int ownerId = allyTeam->GetAreaTeam(commander->GetArea()).teamId;
//			if (ownerId < 0) {
//				ownerId = circuit->GetTeamId();
//				allyTeam->OccupyArea(commander->GetArea(), ownerId);
//			} else if (ownerId != circuit->GetTeamId()) {
//				// Resign
//				circuit->Resign(ownerId, economy);
//				return;
//			}
			// FIXME: DEBUG
		}

		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CEconomyManager::UpdateEcoFactor, this), FRAMES_PER_SEC * 10);

		const int interval = allyTeam->GetSize() * FRAMES_PER_SEC;
		auto update = static_cast<IBuilderTask* (CEconomyManager::*)(void)>(&CEconomyManager::UpdateFactoryTasks);
		scheduler->RunTaskEvery(std::make_shared<CGameTask>(update, this),
								interval, circuit->GetSkirmishAIId() + 0 + 10 * interval);
		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CEconomyManager::UpdateStorageTasks, this),
								interval, circuit->GetSkirmishAIId() + 1 + interval / 2);

		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CEconomyManager::UpdateResourceIncome, this), TEAM_SLOWUPDATE_RATE);

		if (geoMorphIncome >= 0.f) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CEconomyManager::UpdateGeoMorph, this),
									FRAMES_PER_SEC * 10, circuit->GetSkirmishAIId() + 2);
		}

		if (gridLinkMaxPylons > 0) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CEconomyManager::UpdateGridLinks, this),
									FRAMES_PER_SEC * 2, circuit->GetSkirmishAIId() + 3);
		}

		if (isOpening) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CEconomyManager::UpdateOpening, this),
									FRAMES_PER_SEC, circuit->GetSkirmishAIId() + 4);
		}
	};

	circuit->GetSetupManager()->ExecOnFindStart(subinit);
}

int CEconomyManager::UnitCreated(CCircuitUnit* unit, CCircuitUnit* builder)
{
	// The game keeps a consumer's nanoframe in the grid (active by neededlink): link it while it is being built, so it
	// works the moment it finishes (a superweapon takes minutes)
	WatchGridLink(unit);

	auto search = createdHandler.find(unit->GetCircuitDef()->GetId());
	if (search != createdHandler.end()) {
		search->second(unit, builder);
	}

	return 0; //signaling: OK
}

int CEconomyManager::UnitFinished(CCircuitUnit* unit)
{
	WatchGridLink(unit);

	auto search = finishedHandler.find(unit->GetCircuitDef()->GetId());
	if (search != finishedHandler.end()) {
		search->second(unit);
	}

	return 0; //signaling: OK
}

int CEconomyManager::UnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker)
{
	// NOTE: If more actions should be done then consider moving into damagedHandler
	// Commanders only: a geothermal's morph ignores the commander stop (CMD_UPGRADE_STOP) and runs on, and the
	// commander morph list would later send it a commander upgrade
	if (unit->IsMorphing() && !IsGeoDef(unit->GetCircuitDef())
		&& (unit->GetUnit()->GetHealth() < unit->GetUnit()->GetMaxHealth() * 0.5f))
	{
		unit->StopUpgrade();  // StopMorph();
		AddMorphee(unit);
	}

	return 0; //signaling: OK
}

int CEconomyManager::UnitDestroyed(CCircuitUnit* unit, CEnemyInfo* attacker)
{
	auto itLink = gridLinks.find(unit->GetId());
	if (itLink != gridLinks.end()) {
		AbortGridPylon(itLink->second);
		gridLinks.erase(itLink);
	}

	auto search = destroyedHandler.find(unit->GetCircuitDef()->GetId());
	if (search != destroyedHandler.end()) {
		search->second(unit, attacker);
	}

	return 0; //signaling: OK
}

CCircuitDef* CEconomyManager::GetLowEnergy(const AIFloat3& pos, float& outMake, bool isOrFill) const
{
	const int frame = circuit->GetLastFrame();
	auto getWorst = [this, frame, &outMake](auto isGood) {
		return energyDefs.GetWorstDef([frame, &outMake, &isGood](CCircuitDef* cdef, const SEnergyExt& data) {
			if (cdef->IsAvailable(frame) && isGood(cdef)) {
				outMake = data.make;
				return true;
			}
			return false;
		});
	};
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	CCircuitDef* cdef = getWorst([this, terrainMgr, &pos](CCircuitDef* cdef) {
		return !IsGeoDef(cdef) && terrainMgr->CanBeBuiltAtSafe(cdef, pos) && IsAllowedAt(cdef, pos);
	});
	// None for its ground (not for threat): a fill def finds its own site
	if ((cdef == nullptr) && isOrFill && (circuit->GetThreatMap()->GetAllThreatAt(pos) <= THREAT_MIN)) {
		cdef = getWorst([this](CCircuitDef* cdef) { return IsFillDef(cdef); });
	}
	return cdef;
}

void CEconomyManager::AddEnergyDefs(const std::set<CCircuitDef*>& buildDefs)
{
	energyDefs.AddDefs(buildDefs, [this](CCircuitDef* cdef, SEnergyExt& data) -> float {
		data.make = utils::string_to_float(cdef->GetDef()->GetCustomParams().find("income_energy")->second);
		auto lit = engyLimits.find(cdef);
		data.limit = (lit != engyLimits.end()) ? lit->second : 0;
		// TODO: Instead of plain sizeX, sizeZ use AI's yardmap size
		return SQUARE(data.make) / ((cdef->GetCostM()/* + cdef->GetCostE() * 0.05f*/) * cdef->GetDef()->GetXSize() * cdef->GetDef()->GetZSize());
	});

	// DEBUG
//	for (const auto& ei : energyDefs.GetInfos()) {
//		circuit->LOG("%s | costM=%f | costE=%f | make=%f | efficiency=%f | limit=%i", ei.cdef->GetDef()->GetName(),
//				ei.cdef->GetCostM(), ei.cdef->GetCostE(), ei.data.make, ei.score, ei.data.limit);
//	}
}

void CEconomyManager::RemoveEnergyDefs(const std::set<CCircuitDef*>& buildDefs)
{
	energyDefs.RemoveDefs(buildDefs);

	// DEBUG
//	for (const auto& ei : energyDefs.GetInfos()) {
//		circuit->LOG("%s | costM=%f | costE=%f | make=%f | efficiency=%f | limit=%i", ei.cdef->GetDef()->GetName(),
//				ei.cdef->GetCostM(), ei.cdef->GetCostE(), ei.data.make, ei.score, ei.data.limit);
//	}
}

void CEconomyManager::UpdateResourceIncome()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	float oddEnergyIncome = circuit->GetTeam()->GetRulesParamFloat("OD_energyIncome", 0.f);
	float oddEnergyChange = circuit->GetTeam()->GetRulesParamFloat("OD_energyChange", 0.f);

	energyIncomes[indexRes] = economy->GetIncome(energyRes) + oddEnergyIncome - std::max(.0f, oddEnergyChange);
	metalIncomes[indexRes] = economy->GetIncome(metalRes) + economy->GetReceived(metalRes);
	++indexRes %= INCOME_SAMPLES;

	metalIncome = .0f;
	for (int i = 0; i < INCOME_SAMPLES; i++) {
		metalIncome += metalIncomes[i];
	}
	metalIncome /= INCOME_SAMPLES;

	energyIncome = .0f;
	for (int i = 0; i < INCOME_SAMPLES; i++) {
		energyIncome += energyIncomes[i];
	}
	energyIncome /= INCOME_SAMPLES;

	// Energy wasted: the overdrive gadget couldn't spend it on mexes on its grid nor refund it into storage.
	// On above waste, off below half of it
	const float allies = std::max(circuit->GetTeam()->GetRulesParamFloat("OD_allies", 1.f), 1.f);
	const float waste = std::max(circuit->GetTeam()->GetRulesParamFloat("OD_team_energyWaste", 0.f), 0.f) / allies;
	overflow.avgWaste += (waste - overflow.avgWaste) * 0.1f;
	overflow.isOverflow = (overflow.waste > 0.f) && (overflow.avgWaste > overflow.waste * (overflow.isOverflow ? 0.5f : 1.f));

	metalProduced += metalIncome * metalMod;
	metalUsed += economy->GetUsage(metalRes);
}

float CEconomyManager::GetMetalCur()
{
	if (metalCurFrame/* + TEAM_SLOWUPDATE_RATE*/ < circuit->GetLastFrame()) {
		metalCurFrame = circuit->GetLastFrame();
		metalCur = economy->GetCurrent(metalRes);
	}
	return metalCur;
}

float CEconomyManager::GetMetalPull()
{
	if (metalPullFrame/* + TEAM_SLOWUPDATE_RATE*/ < circuit->GetLastFrame()) {
		metalPullFrame = circuit->GetLastFrame();
		metalPull = economy->GetPull(metalRes) + circuit->GetTeam()->GetRulesParamFloat("extraMetalPull", 0.f);
	}
	return metalPull;
}

float CEconomyManager::GetEnergyCur()
{
	if (energyCurFrame/* + TEAM_SLOWUPDATE_RATE*/ < circuit->GetLastFrame()) {
		energyCurFrame = circuit->GetLastFrame();
		energyCur = economy->GetCurrent(energyRes);
	}
	return energyCur;
}

float CEconomyManager::GetEnergyPull()
{
	if (energyPullFrame/* + TEAM_SLOWUPDATE_RATE*/ < circuit->GetLastFrame()) {
		energyPullFrame = circuit->GetLastFrame();
		float extraEnergyPull = circuit->GetTeam()->GetRulesParamFloat("extraEnergyPull", 0.f);
//		float oddEnergyOverdrive = circuit->GetTeam()->GetRulesParamFloat("OD_energyOverdrive", 0.f);
//		float oddEnergyChange = circuit->GetTeam()->GetRulesParamFloat("OD_energyChange", 0.f);
//		float extraChange = std::min(.0f, oddEnergyChange) - std::min(.0f, oddEnergyOverdrive);
//		float teamEnergyWaste = circuit->GetTeam()->GetRulesParamFloat("OD_team_energyWaste", 0.f);
//		float numAllies = circuit->GetTeam()->GetRulesParamFloat("OD_allies", 1.f);
//		if (numAllies < 1.f) {
//			numAllies = 1.f;
//		}
		energyPull = economy->GetPull(energyRes) + extraEnergyPull/* + extraChange - teamEnergyWaste / numAllies*/;
	}
	return energyPull;
}

float CEconomyManager::GetEnergyUse()
{
	if (energyUseFrame/* + TEAM_SLOWUPDATE_RATE*/ < circuit->GetLastFrame()) {
		energyUseFrame = circuit->GetLastFrame();
		energyUse = economy->GetUsage(energyRes);
	}
	return energyUse;
}

bool CEconomyManager::IsMetalEmpty()
{
	UpdateEconomy();
	return isMetalEmpty;
}

bool CEconomyManager::IsMetalFull()
{
	UpdateEconomy();
	return isMetalFull;
}

bool CEconomyManager::IsEnergyStalling()
{
	UpdateEconomy();
	return isEnergyStalling;
}

bool CEconomyManager::IsEnergyEmpty()
{
	UpdateEconomy();
	return isEnergyEmpty;
}

bool CEconomyManager::IsStallFix(const IBuilderTask* task) const
{
	// Unlike IsIgnoreStallingPull, no mex while only energy stalls: a mex costs energy too. Reads the latches as the
	// caller's IsStalling left them this pick. A NOW factory is the AI's way back to making constructors: without
	// it a stall that lasts (energy jobs keep the pull up) would leave it with none
	const IBuilderTask::BuildType type = task->GetBuildType();
	return (isMetalStall && ((type == IBuilderTask::BuildType::MEX) || (type == IBuilderTask::BuildType::PYLON)))
		|| (isEnergyStall && (type == IBuilderTask::BuildType::ENERGY))
		|| ((type == IBuilderTask::BuildType::FACTORY) && (task->GetPriority() == IBuilderTask::Priority::NOW));
}

bool CEconomyManager::IsMetalStall()
{
	UpdateEconomy();
	return isMetalStall;
}

bool CEconomyManager::IsEnergyStall()
{
	UpdateEconomy();
	return isEnergyStall;
}

bool CEconomyManager::IsAllyOpenSpot(int spotId) const
{
	return IsOpenSpot(spotId) && circuit->GetMetalManager()->IsOpenSpot(spotId);
}

std::set<int> CEconomyManager::GetEnemyMexSpots() const
{
	CMetalManager* metalMgr = circuit->GetMetalManager();
	std::set<int> result;
	for (const auto& kv : circuit->GetEnemyInfos()) {
		const CCircuitDef* edef = kv.second->GetCircuitDef();
		if ((edef == nullptr) || (edef->GetId() != mexDef->GetId()) || kv.second->GetData()->IsDead()) {
			continue;
		}
		const int index = metalMgr->FindNearestSpot(kv.second->GetPos());
		if ((index >= 0)
			&& (metalMgr->GetSpots()[index].position.SqDistance2D(kv.second->GetPos()) < SQUARE(SQUARE_SIZE * 2)))
		{
			result.insert(index);
		}
	}
	return result;
}

bool CEconomyManager::IsEnemyMexAt(const AIFloat3& pos) const
{
	return GetEnemyMexSpots().count(circuit->GetMetalManager()->FindNearestSpot(pos)) > 0;
}

bool CEconomyManager::IsEnemyMexCovered(const AIFloat3& pos) const
{
	const int frame = circuit->GetLastFrame();
	circuit->UpdateFriendlyUnits();
	for (const auto& kv : circuit->GetFriendlyUnits()) {
		const CCircuitDef* adef = kv.second->GetCircuitDef();
		if ((adef != nullptr) && !adef->IsMobile() && adef->IsAttacker() && adef->HasAntiLand()
			&& (kv.second->GetPos(frame).SqDistance2D(pos) < SQUARE(adef->GetMaxRange(CCircuitDef::RangeType::LAND))))
		{
			return true;
		}
	}
	return false;
}

bool CEconomyManager::IsOpenSpot(int spotId) const
{
	return openSpots[spotId] && ((isAllyMexMax ? circuit->GetMetalManager()->GetMexCount() : mexCount) < mexMax);
}

void CEconomyManager::SetOpenSpot(int spotId, bool value)
{
	if (openSpots[spotId] == value) {
		return;
	}
	openSpots[spotId] = value;
	value ? --mexCount : ++mexCount;
}

bool CEconomyManager::IsIgnorePull(const IBuilderTask* task) const
{
	if (mexMax != std::numeric_limits<decltype(mexMax)>::max()) {
		return false;
	}
	return ((task->GetBuildType() == IBuilderTask::BuildType::MEX) ||
			(task->GetBuildType() == IBuilderTask::BuildType::PYLON));
}

float CEconomyManager::GetOwnPull(CCircuitUnit* unit) const
{
	// IBuilderTask::ShowAssignee adds the build power of a unit on a job with a buildDef (pull not ignored)
	const IUnitTask* task = unit->GetTask();
	if ((task != nullptr) && ((task->GetType() == IUnitTask::Type::BUILDER) || (task->GetType() == IUnitTask::Type::FACTORY))) {
		const IBuilderTask* bt = static_cast<const IBuilderTask*>(task);
		if ((bt->GetBuildDef() != nullptr) && !IsIgnorePull(bt)) {
			return 0.f;
		}
	}
	return unit->GetBuildSpeed();
}

bool CEconomyManager::IsFactoryOverShare(CCircuitUnit* unit)
{
	UpdateEconomy();
	const float builderPull = circuit->GetBuilderManager()->GetMetalPull();
	const float factoryPull = circuit->GetFactoryManager()->GetMetalPull() + GetOwnPull(unit);
	return (builderPull > 0.f) && (factoryPull * pullMtoS > builderPull);
}

bool CEconomyManager::IsIgnoreStallingPull(const IBuilderTask* task) const
{
//	if (mexMax != std::numeric_limits<decltype(mexMax)>::max()) {
//		return false;  // NOTE: may completely block expansion
//	}
	if ((task->GetBuildType() == IBuilderTask::BuildType::MEX) ||
		(task->GetBuildType() == IBuilderTask::BuildType::PYLON))
	{
		return true;
	}
	return ((task->GetBuildType() == IBuilderTask::BuildType::ENERGY) &&
			circuit->GetEconomyManager()->IsEnergyStalling());
}

IBuilderTask* CEconomyManager::MakeEconomyTasks(const AIFloat3& position, CCircuitUnit* unit)
{
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	if (!builderMgr->CanEnqueueTask()) {
		return nullptr;
	}
	CMetalManager* metalMgr = circuit->GetMetalManager();
	int index = metalMgr->FindNearestCluster(position);
	if (index < 0) {
		return nullptr;
	}
	// Short of energy, energy jobs too, but not from a commander past commander.json jobs.time (they would be queued
	// where it stands for constructors) unless energy stalls (a stall fix it takes itself). Such a search has a slot of
	// its own, once a second, so it doesn't take the cluster's from a constructor that would queue energy
	const bool isShort = IsEnergyShort();
	const bool isEnergy = isShort && (IsEnergyStall() || (unit == nullptr)
			|| !builderMgr->IsCommKindOff(unit, IBuilderTask::BuildType::ENERGY));
	int& slotFrame = (isShort && !isEnergy) ? commMetalFrame : clusterInfos[index].metalFrame;
	const int frame = circuit->GetLastFrame();
	if (slotFrame + FRAMES_PER_SEC >= frame) {
		return nullptr;
	}
	slotFrame = frame;

	return UpdateMetalTasks(position, unit, isEnergy);
}

IBuilderTask* CEconomyManager::UpdateMetalTasks(const AIFloat3& position, CCircuitUnit* unit, bool isEnergy)
{
	if (!circuit->GetBuilderManager()->CanEnqueueTask(16)) {
		return nullptr;
	}

	// Energy stall: queue energy, but keep expanding. Mex jobs then rank as NORMAL (CBuilderManager::GetJobRank).
	// Mex and reclaim are both searched on every pass (reclaim costs no energy, so a stall doesn't stop it);
	// the job picker then chooses between them by travel and priority.
	// Geo isn't only a stall fix: a free vent is the cheapest energy there is, so look for one on every pass
	IBuilderTask* task = isEnergy ? UpdateEnergyTasks(position, unit) : UpdateGeoTasks(position, unit);
	IBuilderTask* mexTask = UpdateMexTasks(position, unit);
	// Only a builder between jobs opens reclaim: a walking one's check (IBuilderTask::Reevaluate) doesn't
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	IBuilderTask* reclaimTask = ((unit == nullptr) || (unit->GetTask() == builderMgr->GetIdleTask()))
			? UpdateReclaimTasks(position, unit) : nullptr;

	return (task != nullptr) ? task : (mexTask != nullptr) ? mexTask : reclaimTask;
}

IBuilderTask* CEconomyManager::UpdateMexTasks(const AIFloat3& position, CCircuitUnit* unit)
{
	if (!mexDef->IsAvailable(circuit->GetLastFrame())) {
		return nullptr;
	}
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	// economy.mex_board, in the opening: the board makes the mex jobs, one per builder, and this is the unit's
	if (builderMgr->GetMexBoard()->IsActive()) {
		return (unit != nullptr) ? builderMgr->GetMexBoard()->GetMexJob(unit) : nullptr;
	}
	const float cost = mexDef->GetCostM();
	const unsigned maxCount = (builderMgr->GetBuildPower() / cost * 8 + 2) * mexJobMod;
	if (builderMgr->GetTasks(IBuilderTask::BuildType::MEX).size() >= maxCount) {
		return nullptr;
	}

	CMetalManager* metalMgr = circuit->GetMetalManager();
	CMetalData::PointPredicate predicate = GetMexSpotTest(unit);
	// A commander's search uses its own bias (mex_front.comm_bias)
	const CMetalManager::ClusterScore score = GetMexScore((unit != nullptr) && unit->GetCircuitDef()->IsRoleComm());
	const int index = score
			? metalMgr->GetMexToBuild(position, predicate, mexFrontClusters, score)
			: metalMgr->GetMexToBuild(position, predicate);
	return (index == -1) ? nullptr : EnqueueMex(index);
}

IBuilderTask* CEconomyManager::EnqueueMex(int index)
{
	CMetalManager* metalMgr = circuit->GetMetalManager();
	const AIFloat3& pos = metalMgr->GetSpots()[index].position;
	IBuilderTask* task = circuit->GetBuilderManager()->EnqueueTask(IBuilderTask::Priority::HIGH, mexDef, pos,
			IBuilderTask::BuildType::MEX, mexDef->GetCostM(), .0f);
	task->SetBuildPos(pos);
	SetOpenSpot(index, false);
	return task;
}

CCircuitDef* CEconomyManager::GetChainEnergy(const SBuildChain* chain, const AIFloat3& pos) const
{
	if ((chain == nullptr) || (chain->energy <= 0.f) || (GetAvgEnergyIncome() >= chain->energy)) {
		return nullptr;
	}
	float make;
	// isOrFill: on ground too steep for any energy beside it, the fill can still find a site
	CCircuitDef* energyDef = GetLowEnergy(pos, make, true);
	if ((energyDef == nullptr) || !chain->isMexEngy) {
		return energyDef;
	}
	const CMetalManager* metalMgr = circuit->GetMetalManager();
	const int index = metalMgr->FindNearestSpot(pos);
	return ((index >= 0) && (metalMgr->GetSpots()[index].income > make * 0.8f)) ? energyDef : nullptr;
}

std::function<bool (int spot)> CEconomyManager::GetMexSpotTest(CCircuitUnit* unit, bool isHeldOpen, bool isSafe) const
{
	// Open, not ours yet, no threat, reachable (by this unit, or by any builder) and free to build on. A spot an enemy
	// mex we know of holds (seen now or before) is free when the builder can build the turret that clears it
	// (CBMexTask), no friendly turret reaches it already and the turret account (porcupine.budget) can pay
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	CMap* map = circuit->GetMap();
	const CMetalData::Metals* spots = &circuit->GetMetalManager()->GetSpots();
	const CCircuitDef* escortDef = militaryMgr->GetDefaultPorc();
	const bool isEscort = (escortDef != nullptr) && escortDef->IsAvailable(circuit->GetLastFrame())
			&& ((unit == nullptr) || unit->GetCircuitDef()->CanBuild(escortDef->GetId()));
	const CMexBoard* board = isHeldOpen ? builderMgr->GetMexBoard() : nullptr;
	return [this, spots, map, terrainMgr, builderMgr, unit, isEscort, militaryMgr, escortDef, board, isSafe,
			enemyMexSpots = GetEnemyMexSpots()](int index) {
		const AIFloat3& pos = (*spots)[index].position;
		return ((IsAllyOpenSpot(index) || ((board != nullptr) && board->IsHeld(index))) && !terrainMgr->IsZoneAlly(pos)
				// hostile environment
				&& (isSafe ? terrainMgr->CanBeBuiltAtSafe(mexDef, pos) : terrainMgr->CanBeBuiltAt(mexDef, pos))
				&& ((unit == nullptr) ? builderMgr->IsBuilderInArea(mexDef, pos)
					: isSafe ? terrainMgr->CanReachAtSafe(unit, pos, unit->GetCircuitDef()->GetBuildDistance())
					: terrainMgr->CanReachAt(unit, pos, unit->GetCircuitDef()->GetBuildDistance()))
				&& ((enemyMexSpots.count(index) > 0)
					? (isEscort && !IsEnemyMexCovered(pos) && militaryMgr->CanAffordTurret(escortDef->GetCostM()))
					: map->IsPossibleToBuildAt(mexDef->GetDef(), pos, UNIT_COMMAND_BUILD_NO_FACING)));
	};
}

std::vector<AIFloat3> CEconomyManager::GetAllyAnchors() const
{
	std::vector<AIFloat3> anchors;
	if (circuit->GetAllyTeam()->GetSize() <= 1) {
		return anchors;
	}
	for (CCircuitAI* ai : circuit->GetGameAttribute()->GetCircuits()) {
		if ((ai != circuit) && ai->IsInitialized() && (ai->GetAllyTeamId() == circuit->GetAllyTeamId())
			&& utils::is_valid(ai->GetSetupManager()->GetBasePos()))
		{
			anchors.push_back(ai->GetSetupManager()->GetBasePos());
		}
	}
	const int frame = circuit->GetLastFrame();
	circuit->UpdateFriendlyUnits();
	for (const auto& kv : circuit->GetFriendlyUnits()) {
		const CCircuitDef* cdef = kv.second->GetCircuitDef();
		if ((cdef != nullptr) && !cdef->IsMobile() && cdef->IsBuilder() && !cdef->IsMissileSilo()
			&& (circuit->GetTeamUnit(kv.first) == nullptr))
		{
			anchors.push_back(kv.second->GetPos(frame));
		}
	}
	return anchors;
}

const std::vector<int>& CEconomyManager::GetTestedSpots()
{
	const int frame = circuit->GetLastFrame();
	if ((testedFrame < 0) || (frame - testedFrame >= FRAMES_PER_SEC)) {
		testedFrame = frame;
		testedSpots.clear();
		// Not one nearer an ally's base or factory than our base: the ally takes it
		const std::vector<AIFloat3> anchors = GetAllyAnchors();
		const AIFloat3& basePos = circuit->GetSetupManager()->GetBasePos();
		const CMetalData::Metals& spots = circuit->GetMetalManager()->GetSpots();
		const std::function<bool (int spot)> isOpen = GetMexSpotTest(nullptr, true);
		for (int i = 0; i < (int)spots.size(); ++i) {
			const AIFloat3& pos = spots[i].position;
			const float sqOurs = basePos.SqDistance2D(pos);
			if (std::none_of(anchors.begin(), anchors.end(), [&pos, sqOurs](const AIFloat3& a) {
					return a.SqDistance2D(pos) < sqOurs;
				}) && isOpen(i))
			{
				testedSpots.push_back(i);
			}
		}
	}
	return testedSpots;
}

void CEconomyManager::UpdateOpening()
{
	if (!isOpening) {
		return;
	}
	// Spots the mex job search would take for some builder (not an ally's), and those on safe ground
	// (economy.buildpower_spots)
	const CMetalData::Metals& spots = circuit->GetMetalManager()->GetSpots();
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	openSpotCount = safeSpotCount = 0;
	for (int i : GetTestedSpots()) {
		if (IsAllyOpenSpot(i)) {  // not one the mex board holds
			++openSpotCount;
			safeSpotCount += militaryMgr->IsSafeGround(spots[i].position) ? 1 : 0;
		}
	}
	const int frame = circuit->GetLastFrame();
	// A spot the mex board holds keeps it going: a builder is on the way or about to be
	const bool isAnySpot = (openSpotCount > 0) || circuit->GetBuilderManager()->GetMexBoard()->IsHolding();
	noSpotFrame = isAnySpot ? -1 : (noSpotFrame < 0) ? frame : noSpotFrame;
	const bool isSpotless = (noSpotFrame >= 0) && (frame - noSpotFrame >= OPENING_NO_SPOT);
	// Our ally team's finished mexes over fair_share of its fair share: the map's spots over the ally teams in the
	// start script (0.68 = 34% of the spots with two)
	const CSetupData& setupData = circuit->GetGameAttribute()->GetSetupData();
	int allyTeams = 0;
	for (int i = 0; i < setupData.GetAllyTeamCount(); ++i) {
		allyTeams += (setupData.GetAllyTeam(i)->GetSize() > 0) ? 1 : 0;
	}
	CMetalManager* metalMgr = circuit->GetMetalManager();
	metalMgr->MarkAllyMexes();
	const float fairSpots = float(spots.size()) / std::max(allyTeams, 1);
	const bool isMexShare = (openingFairShare > 0.f) && (metalMgr->GetMexCount() > openingFairShare * fairSpots);
	const bool isTimeUp = (openingEnd > 0) && (frame >= openingEnd);
	if (isSpotless || isMexShare || isTimeUp) {
		// Builders keep their jobs: nothing is picked again for it
		isOpening = false;
		if (openingLogEnd >= 0) {
			// The OPENING lines stop with the next minute's ("opening over"), not at the time cap
			const int minute = FRAMES_PER_SEC * 60;
			openingLogEnd = std::min(openingLogEnd, (frame / minute + 1) * minute);
		}
		circuit->DLOG("OPENING ends at %i:%02i (%s; ally mexes %i of %i spots)", frame / FRAMES_PER_SEC / 60,
				frame / FRAMES_PER_SEC % 60, isSpotless ? "no open spot left" : isMexShare ? "fair_share" : "time",
				metalMgr->GetMexCount(), int(spots.size()));
	}
}

CMetalManager::ClusterScore CEconomyManager::GetMexFrontScore(float bias) const
{
	const AIFloat3& basePos = circuit->GetSetupManager()->GetBasePos();
	const AIFloat3& lanePos = circuit->GetSetupManager()->GetLanePos();
	if (((bias == 0.f) && (mexFrontClusters <= 1)) || !utils::is_valid(basePos) || !utils::is_valid(lanePos)
		|| (basePos.SqDistance2D(lanePos) <= SQUARE(SQUARE_SIZE)))
	{
		return nullptr;
	}
	// Pick the cluster, then its nearest open spot. Cluster score: distance to its nearest open spot
	// x (1 - bias x progress) x (1 - started) if we already queued or built a mex there.
	// progress = the cluster centre's projection on base->lane over the base-lane distance,
	// clamped to [-1, 1] (base = 0, lane = 1). The started bonus keeps clusters finishing one at a time.
	const CMetalManager* metalMgr = circuit->GetMetalManager();
	const AIFloat3 laneDir = lanePos - basePos;
	const float sqLaneLen = laneDir.SqLength2D();
	const float startedMod = 1.f - mexFrontStarted;
	const std::vector<float> expandMods = GetExpandMods();
	return [metalMgr, basePos, laneDir, sqLaneLen, bias, startedMod, expandMods](int cluster, float dist) {
		const AIFloat3& center = metalMgr->GetClusters()[cluster].position;
		const float progress = utils::clamp((center - basePos).dot2D(laneDir) / sqLaneLen, -1.f, 1.f);
		const float mod = metalMgr->IsClusterStarted(cluster) ? startedMod : 1.f;
		const float expandMod = expandMods.empty() ? 1.f : expandMods[cluster];
		return dist * (1.f - bias * progress) * mod * expandMod;
	};
}

std::vector<float> CEconomyManager::GetExpandMods() const
{
	const CChokeMap* chokeMap = circuit->GetChokeMap();
	if (!chokeMap->GetConfig().isExpand || !chokeMap->IsReady()) {
		return {};
	}
	const CChokeDefence* chokeDefence = circuit->GetMilitaryManager()->GetChokeDefence();
	std::vector<float> mods(circuit->GetMetalManager()->GetClusters().size(), 1.f);
	for (const CChokeMap::SPointInfo& pi : chokeMap->GetPointInfos()) {
		if (pi.pocket < 0) {
			continue;
		}
		const CChokeMap::SPocket& pocket = chokeMap->GetPockets()[pi.pocket];
		const float mod = chokeDefence->IsPocketDefended(pocket) ? 1.f - EXPAND_DEFENDED
				: pocket.isQualified ? 1.f - EXPAND_GATED : 1.f;
		mods[pi.cluster] = std::min(mods[pi.cluster], mod);
	}
	return mods;
}

std::vector<CEconomyManager::SReclaimFeature> CEconomyManager::GetReclaimFeatures(const std::vector<int>& featureIds)
{
	// Id-only callbacks and the per-def metal cache: no wrapper objects, and trees cost one call each
	COOAICallback* clb = circuit->GetCallback();
	std::vector<SReclaimFeature> features;
	for (int featureId : featureIds) {
		const float metal = GetFeatureDefMetal(clb->Feature_GetDefId(featureId));
		if (metal < 1.0f) {
			continue;
		}
		const float metalLeft = metal * clb->Feature_GetReclaimLeft(featureId);
		if (metalLeft < 1.0f) {
			continue;
		}
		AIFloat3 pos = clb->Feature_GetPosition(featureId);
		CTerrainManager::CorrectPosition(pos);  // Impulsed flying feature
		features.push_back({pos, metal, metalLeft});
	}
	return features;
}

float CEconomyManager::GetFeatureDefMetal(int featureDefId)
{
	if (featureDefId < 0) {
		return 0.f;  // not visible
	}
	if ((size_t)featureDefId >= featureDefMetal.size()) {
		featureDefMetal.resize(featureDefId + 1, -1.f);
	}
	float& metal = featureDefMetal[featureDefId];
	if (metal < 0.f) {  // defs don't change during a game
		COOAICallback* clb = circuit->GetCallback();
		metal = clb->FeatureDef_IsReclaimable(featureDefId)
				? std::max(clb->FeatureDef_GetContainedResource(featureDefId, metalRes->GetResourceId()), 0.f)
				: 0.f;
	}
	return metal;
}

float CEconomyManager::GetReclaimMetal(CCircuitDef* builderDef, const AIFloat3& position)
{
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	STerrainMapArea* area = terrainMgr->GetCurrentMapArea(builderDef, position).first;  // nullptr = flying
	const int frame = circuit->GetLastFrame();
	auto it = reclaimMetal.find(area);
	if ((it != reclaimMetal.end()) && (frame < it->second.second)) {
		return it->second.first;
	}

	// Reach + any-threat test by area (no unit at hand): stricter than UpdateReclaimTasks, which allows threat under our cover
	const float range = builderDef->GetBuildDistance();
	float metal = 0.f;
	for (const SReclaimFeature& feature : GetReclaimFeatures(circuit->GetCallback()->GetFeatureIds())) {
		if (terrainMgr->CanMobileReachAtSafe(area, feature.pos, range)) {
			metal += feature.metalLeft;
		}
	}

	reclaimMetal[area] = std::make_pair(metal, frame + FRAMES_PER_SEC * 10);
	return metal;
}

IBuilderTask* CEconomyManager::UpdateReclaimTasks(const AIFloat3& position, CCircuitUnit* unit, bool isNear)
{
	// No new reclaim jobs while metal storage is nearly full; running jobs carry on
	if ((unit == nullptr) || IsMetalFull()) {
		return nullptr;
	}

	// Jobs with constructors on them are uncapped; jobs nobody took yet are capped at max(1, constructors / 2)
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	const std::set<IBuilderTask*>& reclaimTasks = builderMgr->GetTasks(IBuilderTask::BuildType::RECLAIM);
	const unsigned untakenCount = std::count_if(reclaimTasks.begin(), reclaimTasks.end(),
			[](const IBuilderTask* t) { return t->GetAssignees().empty(); });
	const bool canOpenJob = untakenCount < std::max(1u, builderMgr->GetWorkerCount() / 2);
	if (!canOpenJob && std::none_of(reclaimTasks.begin(), reclaimTasks.end(),
			[unit](const IBuilderTask* t) { return t->CanAssignTo(unit); }))
	{
		return nullptr;  // nothing to open or join: skip the feature scan
	}

	// Near search: each feature's allowed travel (seconds at the unit's speed) scales with its metal left
	const float speed = unit->GetCircuitDef()->GetSpeed();  // elmos per second
	const bool isStarved = (GetMetalPull() * 0.8f > GetAvgMetalIncome());
	const SReclaimTravel& travel = isStarved ? reclaimTravelStarved : reclaimTravel;
	COOAICallback* clb = circuit->GetCallback();
	std::vector<SReclaimFeature> features = GetReclaimFeatures(isNear
			? clb->GetFeatureIdsIn(position, speed * std::max(travel.maxSec, reclaimTravelFloor))
			: clb->GetFeatureIds());
	if (isNear) {  // too far for its metal
		features.erase(std::remove_if(features.begin(), features.end(), [&](const SReclaimFeature& f) {
			return position.SqDistance2D(f.pos) > SQUARE(speed * GetReclaimTravelSec(travel, f.metalLeft));
		}), features.end());
	}

	// Best-ranked safe feature whose job can still take this unit: join it, or open a new job there.
	// A full job doesn't stop the search, the next feature is tried.
	IBuilderTask* job = nullptr;
	const SReclaimFeature* best = FindReclaimFeature(position, features, [&](const SReclaimFeature& f) {
		auto it = std::find_if(reclaimTasks.begin(), reclaimTasks.end(),
				[&f](const IBuilderTask* t) { return utils::is_equal_pos(f.pos, t->GetTaskPos()); });
		job = (it != reclaimTasks.end()) ? *it : nullptr;
		return ((job != nullptr) ? job->CanAssignTo(unit) : canOpenJob)  // not full, or room for another untaken job
			&& IsReclaimSafe(unit, f.pos);
	});
	if (best == nullptr) {
		return nullptr;
	}
	return (job != nullptr) ? job
			: builderMgr->EnqueueReclaim(IBuilderTask::Priority::HIGH, best->pos, best->metal, FRAMES_PER_SEC * reclaimUntakenSec,
										 8.0f/*unit->GetCircuitDef()->GetBuildDistance()*/);
}

const CEconomyManager::SReclaimFeature* CEconomyManager::FindReclaimFeature(const AIFloat3& position,
		const std::vector<SReclaimFeature>& features, const std::function<bool (const SReclaimFeature&)>& isAccepted) const
{
	std::vector<std::pair<float, const SReclaimFeature*>> heap;  // rank, feature; min-heap on rank
	heap.reserve(features.size());
	for (const SReclaimFeature& feature : features) {
		heap.emplace_back(GetReclaimRank(position.SqDistance2D(feature.pos), feature.metalLeft), &feature);
	}
	auto greater = [](const auto& a, const auto& b) { return a.first > b.first; };
	std::make_heap(heap.begin(), heap.end(), greater);
	while (!heap.empty()) {
		std::pop_heap(heap.begin(), heap.end(), greater);
		const SReclaimFeature* feature = heap.back().second;
		heap.pop_back();
		if (isAccepted(*feature)) {
			return feature;
		}
	}
	return nullptr;
}

float CEconomyManager::GetReclaimTravelSec(const SReclaimTravel& travel, float metalLeft) const
{
	// Linear from (1 metal, minSec) to (reclaimTravelMetal, maxSec), capped at maxSec, never below the floor
	const float t = std::min(std::max(metalLeft - 1.f, 0.f) / std::max(reclaimTravelMetal - 1.f, 1.f), 1.f);
	return std::max(travel.minSec + (travel.maxSec - travel.minSec) * t, reclaimTravelFloor);
}

bool CEconomyManager::IsReclaimSafe(CCircuitUnit* unit, const AIFloat3& pos) const
{
	// Same rule as other builder jobs (CBuilderManager::MakeBuilderTask): unsafe only when the enemy threat there
	// beats the builder's own AND the enemy holds the area (influence < 0), so wrecks behind our army count.
	// The map lookups go first: they are cheaper than the reach test.
	CThreatMap* threatMap = circuit->GetThreatMap();
	threatMap->SetThreatType(unit);
	const bool isCovered = (threatMap->GetThreatAt(pos) <= threatMap->GetUnitThreat(unit))
		|| (circuit->GetInflMap()->GetInfluenceAt(pos) >= -INFL_EPS);
	return isCovered && circuit->GetTerrainManager()->CanReachAt(unit, pos, unit->GetCircuitDef()->GetBuildDistance());
}

IUnitTask::Priority CEconomyManager::GetEnergyPriority(const CCircuitDef* cdef)
{
	if (IsEnergyShort()) {
		return IUnitTask::Priority::HIGH;
	}
	if (!IsGeoDef(cdef)) {
		return IUnitTask::Priority::NORMAL;
	}
	// A geo is the cheapest energy per metal, so it may outrank normal jobs. Not in a metal stall: at ZK's high
	// build priority it would take the scarce metal from the mex jobs (the latch's hysteresis keeps this from flickering)
	return ((geoPriority == IUnitTask::Priority::HIGH) && IsMetalStall()) ? IUnitTask::Priority::NORMAL : geoPriority;
}

float CEconomyManager::GetReclaimRank(float sqDist, float metalLeft) const
{
	return std::sqrt(sqDist) / std::pow(std::max(metalLeft, 1.f), reclaimValueExp);
}

IBuilderTask* CEconomyManager::UpdateGeoTasks(const AIFloat3& position, CCircuitUnit* unit)
{
	if (geoDefIds.empty()) {
		return nullptr;
	}
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	if (!builderMgr->CanEnqueueTask(32)) {
		return nullptr;
	}
	// One geo job at a time. The shared energy-job cap in UpdateEnergyTasks allows a 500-metal job only
	// while no energy job at all is queued, and solars and winds almost always are, so geo has its own count
	const std::set<IBuilderTask*>& energyTasks = builderMgr->GetTasks(IBuilderTask::BuildType::ENERGY);
	for (const IBuilderTask* t : energyTasks) {
		if (IsGeoDef(t->GetBuildDef())) {
			return nullptr;
		}
	}

	// Same income test as other energy, but always with the full time budget: the stall budget (a quarter)
	// needs an income only a late game has, which is why a stall never queued a geo
	const float income = std::min(GetAvgMetalIncome(), GetAvgEnergyIncome()) * energyFactor * ecoFactor;
	const int frame = circuit->GetLastFrame();
	for (const auto& engy : energyDefs.GetInfos()) {
		if (!IsGeoDef(engy.cdef) || !engy.cdef->IsAvailable(frame) || (engy.cdef->GetCount() >= engy.data.limit) ||
			(engy.cdef->GetCostM() * 16.0f >= MAX_BUILD_SEC * SQUARE(income))
			// builder_jobs.big_assist: a big one (moho) under way, ours or an ally's near
			|| builderMgr->IsBigUnderWay(engy.cdef, IBuilderTask::BuildType::ENERGY))
		{
			continue;
		}
		const AIFloat3 ventPos = FindGeoSpot(engy.cdef, position, unit);  // also checks safety and reach
		if (utils::is_valid(ventPos)) {
			const IBuilderTask::Priority priority = GetEnergyPriority(engy.cdef);
			// exactly on the vent: no shake, build position fixed (also marks the vent as taken)
			IBuilderTask* task = builderMgr->EnqueueTask(priority, engy.cdef, ventPos, IBuilderTask::BuildType::ENERGY, 0.f, true);
			task->SetBuildPos(ventPos);
			return task;
		}
	}
	return nullptr;
}

IBuilderTask* CEconomyManager::UpdateEnergyTasks(const AIFloat3& position, CCircuitUnit* unit)
{
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	if (!builderMgr->CanEnqueueTask(32)) {
		return nullptr;
	}

	// check energy / metal ratio
	float metalIncome = GetAvgMetalIncome();
	const float energyIncome = GetAvgEnergyIncome();
	const bool isEnergyStalling = IsEnergyShort();
	// TODO: e-stalling needs separate array of energy-defs sorted by cost

	// Select proper energy UnitDef to build
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	// Budget for energy jobs. Normally a time-scaled share of the lower income. Short of energy, that share shrinks
	// with the shortage and caps energy at 1-2 jobs. ZK's high build priority gives energy jobs the scarce energy
	// first, so in a shortage budget by metal income instead: enough jobs to soak up the energy and spare metal.
	// Not while metal stalls too: that metal is short as well, and energy jobs would take it from mex jobs.
	// Only the number of jobs: isQuickToBuild keeps the scaled income, or a shortage would bring the slow fusion forward
	metalIncome = std::min(metalIncome, energyIncome) * energyFactor * ecoFactor;
	const float jobIncome = (isEnergyStalling && !IsMetalStall()) ? std::max(metalIncome, GetAvgMetalIncome()) : metalIncome;
	const float buildPower = std::min(builderMgr->GetBuildPower(), jobIncome);
	const int taskSize = builderMgr->GetTasks(IBuilderTask::BuildType::ENERGY).size();
	const float maxBuildTime = MAX_BUILD_SEC * (isEnergyStalling ? 0.25f : 1.f);
	const IBuilderTask::Priority priority = isEnergyStalling ? IBuilderTask::Priority::HIGH : IBuilderTask::Priority::NORMAL;
	// Room for one more job of this def: about 8 jobs per buildPower/cost. builder_jobs.big_assist: none while one of
	// it is under way, ours or an ally's near: builders pick that one instead
	auto canQueue = [taskSize, buildPower, builderMgr](CCircuitDef* cdef) {
		return (taskSize < (int)(buildPower / cdef->GetCostM() * 8 + 1))
			&& !builderMgr->IsBigUnderWay(cdef, IBuilderTask::BuildType::ENERGY);
	};
	// TODO: Select proper scale/quadratic function (x*x) and smoothing coefficient (8).
	//       МЕТОД НАИМЕНЬШИХ КВАДРАТОВ ! (income|buildPower, make/cost) - points
	//       solar       geothermal    fusion         singu           ...
	//       (10, 2/70), (15, 25/500), (20, 35/1000), (30, 225/4000), ...
	auto isQuickToBuild = [maxBuildTime, metalIncome](CCircuitDef* cdef) {
		return cdef->GetCostM() * 16.0f < maxBuildTime * SQUARE(metalIncome);
	};
	// Geothermal first: by the efficiency sort it ranks below fusion, and fusion at its limit stops the
	// loop below, so geo would hardly ever be built (UpdateGeoTasks has its own queue and time checks)
	IBuilderTask* geoTask = UpdateGeoTasks(position, unit);
	if (geoTask != nullptr) {
		return geoTask;
	}

	const int frame = circuit->GetLastFrame();
	CCircuitDef* bestDef = nullptr;
	CCircuitDef* hopeDef = nullptr;
	bool isLastHope = isEnergyStalling;
	bool isCheapRoom = false;  // a solar is under its limit, wherever this builder stands (a wind may have no site left)
	for (const auto& engy : energyDefs.GetInfos()) {  // sorted by high-tech first
		// Geothermal is handled above; skipping it here means its limit or a missing vent never blocks other energy
		// Rear energy is built behind the base, so the builder's own spot doesn't matter: it needs a free rear spot
		const bool isRear = IsRearDef(engy.cdef);
		isCheapRoom |= !isRear && !IsGeoDef(engy.cdef) && engy.cdef->IsAvailable(frame) && !IsBaseOnlyAt(engy.cdef, position)
				&& (engy.cdef->GetCount() < engy.data.limit);
		if (!engy.cdef->IsAvailable(frame) || IsGeoDef(engy.cdef)
			|| (!isRear && !terrainMgr->CanBeBuiltAtSafe(engy.cdef, position))
			|| (!isEnergyStalling && IsEnergyOverflow() && (overflow.hold.find(engy.cdef) != overflow.hold.end())))
		{
			continue;  // energy.overflow.hold: more of it would be wasted too, finish the grid first
		}
		if (IsBaseOnlyAt(engy.cdef, position) && !HasFillSite(engy.cdef, position, unit)) {
			continue;  // nowhere for a wind: skip to a solar instead of stopping all energy
		}

		if (engy.cdef->GetCount() < engy.data.limit) {
			// No rear spot now: skip to cheaper energy instead of stopping all energy (or building it at the front)
			if (isRear && !utils::is_valid(GetRearPos(engy.cdef, unit))) {
				continue;
			}
			isLastHope = false;
			if (canQueue(engy.cdef)) {
				bestDef = engy.cdef;
				if (isQuickToBuild(engy.cdef)) {
					break;
				}
			} else if (isQuickToBuild(engy.cdef)) {
				bestDef = nullptr;
				break;
			}
		} else if (!isEnergyStalling) {
			// At its limit: try the next one instead of stopping, so cheap energy at its limit doesn't hold back
			// fusion and singu (bestDef keeps a dearer one that has room)
			continue;
		} else if ((hopeDef == nullptr) && (!isRear || utils::is_valid(GetRearPos(engy.cdef, unit)))) {
			hopeDef = engy.cdef;
			isLastHope = isLastHope && canQueue(hopeDef);
		}
	}
	if (isLastHope) {
		bestDef = hopeDef;
	}

	if (bestDef == nullptr) {
		return nullptr;
	}
	// A builder with no place for a solar here (e.g. under threat) leaves energy to others, not a slow fusion too early
	if (IsRearDef(bestDef) && isCheapRoom && !isQuickToBuild(bestDef)) {
		return nullptr;
	}
	if (IsRearDef(bestDef)) {
		circuit->DLOG("ENERGY_PICK %s: short %i, quick %i, energy jobs %i, metal income %.0f, energy income %.0f, scaled income %.1f",
				bestDef->GetDef()->GetName(), isEnergyStalling, isQuickToBuild(bestDef), taskSize, GetAvgMetalIncome(),
				energyIncome, metalIncome);
	}

	// economy.energy.fill: beside a mex on no grid with energy, else into a gap of the grid plan, else on the grid
	// with the least energy per mex; at the nearest metal spot only when none of these is in reach, and never a
	// base_only piece on land (it would clump at that mex)
	if (!IsRearDef(bestDef)) {
		IBuilderTask* task = EnqueueFillEnergy(bestDef, position, unit, priority);
		if (task != nullptr) {
			return task;
		}
	}

	// Find place to build
	AIFloat3 buildPos = -RgtVector;
	CMetalManager* metalMgr = circuit->GetMetalManager();
	if (IsRearDef(bestDef)) {
		buildPos = GetRearPos(bestDef, unit);  // checked in the loop, so valid
	} else if (!bestDef->IsRoleSupport()) {
		const CMetalData::Metals& spots = metalMgr->GetSpots();
		CMetalData::PointPredicate predicate = [this, &spots, terrainMgr, bestDef](int index) {
			return !terrainMgr->IsZoneAlly(spots[index].position) && !IsBaseOnlyAt(bestDef, spots[index].position);
		};
		int index = metalMgr->FindNearestSpot(position, predicate);
		if (index != -1) {
			const CMetalData::Metals& spots = metalMgr->GetSpots();
			buildPos = spots[index].position;
		}
	} else {
		const AIFloat3& startPos = circuit->GetSetupManager()->GetBasePos();
		int index = metalMgr->FindNearestCluster(startPos);
		if (index >= 0) {
			const CMetalData::Clusters& clusters = metalMgr->GetClusters();
			buildPos = clusters[index].position;

			// TODO: Calc enemy vector and move position into opposite direction
			AIFloat3 mapCenter(circuit->GetTerrainManager()->GetTerrainWidth() / 2, 0, circuit->GetTerrainManager()->GetTerrainHeight() / 2);
			buildPos += (buildPos - mapCenter).Normalize2D() * 300.0f * (bestDef->GetCostM() / energyDefs.GetFirstDef()->GetCostM());
			CCircuitDef* bdef = (unit == nullptr) ? bestDef : unit->GetCircuitDef();
			CTerrainManager::CorrectPosition(buildPos);
			buildPos = circuit->GetTerrainManager()->GetBuildPosition(bdef, buildPos);
		}
	}

	if (utils::is_valid(buildPos) && terrainMgr->CanBeBuiltAtSafe(bestDef, buildPos) &&
		((unit == nullptr) || terrainMgr->CanReachAtSafe(unit, buildPos, unit->GetCircuitDef()->GetBuildDistance())))
	{
		auto it = rearInfos.find(bestDef);
		if (it == rearInfos.end()) {
			if (IsFillDef(bestDef)) {
				LogEnergyJob(bestDef, "nearest-spot", buildPos);
			}
			return builderMgr->EnqueueTask(priority, bestDef, buildPos, IBuilderTask::BuildType::ENERGY, SQUARE_SIZE * 16.0f, true);
		}
		// Rear: build exactly on the open site found, reserved now (like mex and geo) so the next search skips it
		IBuilderTask* task = builderMgr->EnqueueTask(priority, bestDef, buildPos, IBuilderTask::BuildType::ENERGY, 0.f, true);
		task->SetFacing(it->second.facing);  // before SetBuildPos: the blocker uses it
		task->SetBuildPos(buildPos);
		it->second.nextFrame = 0;
		return task;
	}

	return nullptr;
}

IBuilderTask* CEconomyManager::EnqueueEscalationEnergy(CCircuitDef* cdef)
{
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	auto it = rearInfos.find(cdef);
	if (it != rearInfos.end()) {
		const AIFloat3 pos = GetRearPos(cdef, nullptr);
		if (utils::is_valid(pos)) {
			// Exactly on the open site, reserved now (as UpdateEnergyTasks does)
			IBuilderTask* task = builderMgr->EnqueueTask(IBuilderTask::Priority::NOW, cdef, pos,
														 IBuilderTask::BuildType::ENERGY, 0.f, true);
			task->SetFacing(it->second.facing);  // before SetBuildPos: the blocker uses it
			task->SetBuildPos(pos);
			it->second.nextFrame = 0;
			return task;
		}
	}
	// No rear site: near the base, the builder searches for an open spot around it
	AIFloat3 pos = circuit->GetSetupManager()->GetBasePos();
	CTerrainManager::CorrectPosition(pos);
	if (!circuit->GetTerrainManager()->CanBeBuiltAtSafe(cdef, pos)) {
		return nullptr;
	}
	return builderMgr->EnqueueTask(IBuilderTask::Priority::NOW, cdef, pos, IBuilderTask::BuildType::ENERGY,
								   SQUARE_SIZE * 32.0f, true);
}

AIFloat3 CEconomyManager::GetRearPos(CCircuitDef* cdef, CCircuitUnit* unit)
{
	SRearInfo& info = rearInfos.find(cdef)->second;
	const int frame = circuit->GetLastFrame();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	// Cached: searched again every 10 s and right after a job takes the site. Unsafe meanwhile (enemies behind
	// the base): cheaper energy for now, no search on every call while raiders move about
	if (frame >= info.nextFrame) {
		info.pos = FindRearPos(cdef, info, unit);
		info.nextFrame = frame + FRAMES_PER_SEC * 10;
	}
	if (!utils::is_valid(info.pos) || !terrainMgr->CanBeBuiltAtSafe(cdef, info.pos)
		|| ((unit != nullptr) && !terrainMgr->CanReachAtSafe(unit, info.pos, unit->GetCircuitDef()->GetBuildDistance())))
	{
		return -RgtVector;
	}
	return info.pos;
}

AIFloat3 CEconomyManager::FindRearPos(CCircuitDef* cdef, SRearInfo& info, CCircuitUnit* unit)
{
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	CSetupManager* setupMgr = circuit->GetSetupManager();
	const AIFloat3& basePos = setupMgr->GetBasePos();
	if (!utils::is_valid(basePos)) {
		return -RgtVector;
	}
	// Front = start->lane: both fixed, so the rear doesn't swing as enemies are seen, nor flip when the base
	// moves to a surviving forward factory (the lane is mex_front's front too). No lane yet: towards the seen
	// enemies, else the map centre
	const AIFloat3& startPos = utils::is_valid(setupMgr->GetStartPos()) ? setupMgr->GetStartPos() : basePos;
	AIFloat3 front = setupMgr->GetLanePos() - startPos;
	if (!utils::is_valid(setupMgr->GetLanePos()) || (front.SqLength2D() < SQUARE(SQUARE_SIZE * 8))) {
		front = circuit->GetEnemyManager()->GetEnemyPos() - startPos;
		if (front.SqLength2D() < SQUARE(SQUARE_SIZE * 8)) {
			front = CTerrainManager::GetTerrainCenter() - startPos;
		}
	}
	front.y = 0.f;
	const float frontLen = front.Length2D();
	const AIFloat3 frontDir = (frontLen > 1.f) ? front / frontLen : ZeroVector;
	// Face the front, as IBuilderTask::FindBuildSite faces the map centre: build chain "front" offsets
	// (anti-air on fusion and singu) then point at the enemy
	info.facing = (std::fabs(frontDir.x) > std::fabs(frontDir.z))
			? ((frontDir.x > 0.f) ? UNIT_FACING_EAST : UNIT_FACING_WEST)
			: ((frontDir.z > 0.f) ? UNIT_FACING_SOUTH : UNIT_FACING_NORTH);

	// The configured band first, then (rear.relax) further out and wider round the sides, a step at a time
	for (int step = 0; step <= info.relaxSteps; ++step) {
		const float maxDist = info.maxDist * (1.f + info.relaxGrow * step);
		const AIFloat3 pos = FindRearPosIn(cdef, info, unit, basePos, frontDir, maxDist, info.relaxTurn * step);
		if (utils::is_valid(pos)) {
			if (step > 0) {
				circuit->DLOG("REAR %s: relaxed %i step(s), within %.0f and %.0f deg of the back", cdef->GetDef()->GetName(),
						step, maxDist, 90.f + info.relaxTurn * step);
			}
			return pos;
		}
	}
	if (!info.isAnywhere) {
		return -RgtVector;
	}
	// Last: no direction, distance or ally-zone rule, the open site nearest the base. FindBuildSite still keeps
	// block_map spacing (the blast radius), buildable and safe ground; the builder must reach it
	CTerrainManager::TerrainPredicate isReach = [terrainMgr, unit](const AIFloat3& p) {
		return (unit == nullptr) || terrainMgr->CanReachAtSafe(unit, p, unit->GetCircuitDef()->GetBuildDistance());
	};
	const float radius = std::max(terrainMgr->GetTerrainWidth(), terrainMgr->GetTerrainHeight());
	AIFloat3 from = basePos;
	CTerrainManager::CorrectPosition(from);
	const AIFloat3 pos = terrainMgr->FindBuildSite(cdef, from, radius, info.facing, isReach);
	if (utils::is_valid(pos)) {
		circuit->DLOG("REAR %s: anywhere, %.0f from the base", cdef->GetDef()->GetName(), pos.distance2D(basePos));
	}
	return pos;
}

AIFloat3 CEconomyManager::FindRearPosIn(CCircuitDef* cdef, SRearInfo& info, CCircuitUnit* unit, const AIFloat3& basePos,
		const AIFloat3& frontDir, float maxDist, float turnDeg)
{
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	// A site behind the base (within 90 + turnDeg deg of straight back), min..maxDist from it, out of allies' zones (as the
	// mex-spot placement), the builder can reach. FindBuildSite adds the rest: block_map spacing (fusion and
	// singu: their blast radius, against our, allies' and reserved buildings), buildable and safe, nearest first
	const float sqMin = SQUARE(info.minDist);
	const float sqMax = SQUARE(maxDist);
	const float sinTurn = std::sin(turnDeg * float(M_PI) / 180.f);  // forward of sideways by up to turnDeg
	auto isRear = [terrainMgr, unit, &basePos, &frontDir, sqMin, sqMax, sinTurn](const AIFloat3& p) {
		const AIFloat3 d = p - basePos;
		const float sqDist = d.SqLength2D();
		return (sqDist >= sqMin) && (sqDist <= sqMax) && (d.dot2D(frontDir) <= std::sqrt(sqDist) * sinTurn)
			&& !terrainMgr->IsZoneAlly(p)
			&& ((unit == nullptr) || terrainMgr->CanReachAtSafe(unit, p, unit->GetCircuitDef()->GetBuildDistance()));
	};

	if (info.isLink) {
		// Grid buildings (ours and allies', the grid is shared) a site behind the base could link to,
		// rear-most first: the site nearest one of them, within link range, so the energy overdrives mexes
		CEnergyGrid* grid = GetEnergyGrid();
		const float ourRange = grid->GetPylonRange(cdef->GetId());
		struct SNode { AIFloat3 pos; float link; float back; };
		std::vector<SNode> nodes;
		const int frame = circuit->GetLastFrame();
		circuit->UpdateFriendlyUnits();
		for (const auto& kv : circuit->GetFriendlyUnits()) {
			CCircuitDef* udef = kv.second->GetCircuitDef();
			if ((udef == nullptr) || !udef->IsPylon()) {
				continue;
			}
			const AIFloat3& pos = kv.second->GetPos(frame);
			const float link = ourRange + grid->GetPylonRange(udef->GetId());
			const float back = -(pos - basePos).dot2D(frontDir);
			const float dist = pos.distance2D(basePos);
			if ((back > -link - dist * sinTurn) && (dist > info.minDist - link) && (dist < maxDist + link)) {
				nodes.push_back({pos, link, back});
			}
		}
		std::sort(nodes.begin(), nodes.end(), [](const SNode& a, const SNode& b) { return a.back > b.back; });
		const size_t MAX_NODES = 8;  // bounded: each is a FindBuildSite over 1.5 x the link range
		for (size_t i = 0; i < std::min(nodes.size(), MAX_NODES); ++i) {
			const SNode& node = nodes[i];
			const float sqLink = SQUARE(node.link);
			CTerrainManager::TerrainPredicate isLinked = [&isRear, &node, sqLink](const AIFloat3& p) {
				return (p.SqDistance2D(node.pos) < sqLink) && isRear(p);
			};
			// Search from half the link range behind the node: nearest first then means behind it, not beside the base
			AIFloat3 from = node.pos - frontDir * (node.link * 0.5f);
			CTerrainManager::CorrectPosition(from);
			const AIFloat3 pos = terrainMgr->FindBuildSite(cdef, from, node.link * 1.5f, info.facing, isLinked);
			if (utils::is_valid(pos)) {
				return pos;
			}
		}
	}

	// No link (or none possible): the site nearest the point straight back at max distance
	AIFloat3 ideal = basePos - frontDir * maxDist;
	CTerrainManager::CorrectPosition(ideal);
	CTerrainManager::TerrainPredicate predicate = isRear;
	return terrainMgr->FindBuildSite(cdef, ideal, maxDist, info.facing, predicate);
}

void CEconomyManager::UpdateGeoSpots()
{
	// Zero-K keeps Gaia features (map vents) visible through fog (featureLOS.featureVisibility = 1), so this
	// normally finds every vent at once; merging with known spots covers games where features need LOS.
	// Id-only calls: one engine call per feature (its def), position only for vents.
	COOAICallback* clb = circuit->GetCallback();
	for (int featureId : clb->GetFeatureIds()) {
		if (!IsGeoFeatureDef(clb->Feature_GetDefId(featureId))) {
			continue;
		}
		const AIFloat3 pos = clb->Feature_GetPosition(featureId);
		const bool isKnown = std::any_of(geoSpots.begin(), geoSpots.end(), [&pos](const AIFloat3& spot) {
			return spot.SqDistance2D(pos) < SQUARE(SQUARE_SIZE * 2);
		});
		if (!isKnown) {
			geoSpots.push_back(pos);
			geoBlockedFrame.push_back(-1);
		}
	}
}

bool CEconomyManager::IsGeoFeatureDef(int featureDefId)
{
	if (featureDefId < 0) {
		return false;  // not visible
	}
	if ((size_t)featureDefId >= featureDefIsGeo.size()) {
		featureDefIsGeo.resize(featureDefId + 1, -1);
	}
	int8_t& isGeo = featureDefIsGeo[featureDefId];
	if (isGeo < 0) {  // defs don't change during a game
		isGeo = circuit->GetCallback()->FeatureDef_IsGeoThermal(featureDefId) ? 1 : 0;
	}
	return isGeo == 1;
}

const std::vector<AIFloat3>& CEconomyManager::GetGeoSpots()
{
	const int frame = circuit->GetLastFrame();
	if (frame >= geoSpotsFrame) {
		UpdateGeoSpots();
		geoSpotsFrame = frame + FRAMES_PER_SEC * 60;
	}
	return geoSpots;
}

bool CEconomyManager::IsGeoSpotTaken(const AIFloat3& spot) const
{
	for (IBuilderTask* t : circuit->GetBuilderManager()->GetTasks(IBuilderTask::BuildType::ENERGY)) {
		if (IsGeoDef(t->GetBuildDef()) && (t->GetPosition().SqDistance2D(spot) < SQUARE(SQUARE_SIZE * 4))) {
			return true;
		}
	}
	return false;
}

AIFloat3 CEconomyManager::FindGeoSpot(CCircuitDef* cdef, const AIFloat3& position, CCircuitUnit* unit)
{
	const std::vector<AIFloat3>& spots = GetGeoSpots();
	if (spots.empty()) {
		return -RgtVector;
	}

	// Nearest first, so the checks below stop at the first vent that passes
	std::vector<std::pair<float, unsigned>> byDist;
	byDist.reserve(spots.size());
	for (unsigned i = 0; i < spots.size(); ++i) {
		byDist.emplace_back(position.SqDistance2D(spots[i]), i);
	}
	std::sort(byDist.begin(), byDist.end());

	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	CThreatMap* threatMap = circuit->GetThreatMap();
	const int frame = circuit->GetLastFrame();
	for (const auto& [sqDist, i] : byDist) {
		const AIFloat3& spot = spots[i];
		if ((geoBlockedFrame[i] > frame) ||
			terrainMgr->IsZoneAlly(spot) ||
			!terrainMgr->CanBeBuiltAtSafe(cdef, spot) ||
			(threatMap->GetAllThreatAt(spot) > geoThreat) ||
			((unit != nullptr) && !terrainMgr->CanReachAtSafe(unit, spot, unit->GetCircuitDef()->GetBuildDistance())) ||
			IsGeoSpotTaken(spot))
		{
			continue;
		}
		// Engine call last. A vent it rejects (almost always: a geo stands on it) is skipped for 10 s,
		// so taken vents don't cost an engine call on every energy pick
		if (!circuit->GetMap()->IsPossibleToBuildAt(cdef->GetDef(), spot, UNIT_COMMAND_BUILD_NO_FACING)) {
			geoBlockedFrame[i] = frame + FRAMES_PER_SEC * 10;
			continue;
		}
		return spot;
	}
	return -RgtVector;
}

void CEconomyManager::UpdateGeoMorph()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	const int frame = circuit->GetLastFrame();
	// One at a time, by ZK's own state (unit_morph's "morphing" rules param): a morph short of metal can run far past
	// its 90 s, and a timeout here used to start a second one while the first still ran. A geo morphed by a player
	// counts too. The rules param is set when ZK starts the morph, at the latest 10 s (this interval) after the command
	auto isMorphing = [](CCircuitUnit* unit) {
		return unit->GetUnit()->GetRulesParamFloat("morphing", 0.f) > 0.f;
	};
	if (geoMorphing != nullptr) {
		if (isMorphing(geoMorphing)) {
			return;
		}
		geoMorphing = nullptr;  // stopped or refused: that geo isn't retried, let another one try
	}
	if (geoMorphees.empty() || (frame < geoMorphFrame) || (GetAvgMetalIncome() * ecoFactor < geoMorphIncome) ||
		IsMetalEmpty() || IsEnergyStalling() ||
		std::any_of(geoMorphees.begin(), geoMorphees.end(), isMorphing))
	{
		return;
	}

	CThreatMap* threatMap = circuit->GetThreatMap();
	for (auto it = geoMorphees.begin(); it != geoMorphees.end(); ++it) {
		CCircuitUnit* unit = *it;
		if (((unit->GetTask() != nullptr) && (unit->GetTask()->GetType() == IUnitTask::Type::PLAYER)) ||
			(unit->GetHealthPercent() < 0.9f) ||
			(threatMap->GetAllThreatAt(unit->GetPos(frame)) > geoThreat))
		{
			continue;
		}
		unit->Morph();
		geoMorphing = unit;
		geoMorphees.erase(it);
		break;
	}
}

IBuilderTask* CEconomyManager::UpdateFactoryTasks(const AIFloat3& position, CCircuitUnit* unit)
{
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	if (!builderMgr->CanEnqueueTask(64)) {
		return nullptr;
	}

	/*
	 * check air pads
	 */
	CFactoryManager* factoryMgr = circuit->GetFactoryManager();
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	CCircuitDef* airpadDef = factoryMgr->GetAirpadDef();
	const std::set<IBuilderTask*> &factoryTasks = builderMgr->GetTasks(IBuilderTask::BuildType::FACTORY);
	const unsigned airpadFactor = SQUARE((airpadDef->GetCount() + factoryTasks.size()) * 4);
	const int frame = circuit->GetLastFrame();
	if (airpadDef->IsAvailable(frame) &&
		(militaryMgr->GetRoleUnits(ROLE_TYPE(BOMBER)).size() > airpadFactor))
	{
		CCircuitDef* bdef;
		AIFloat3 buildPos;
		if (unit == nullptr) {
			bdef = airpadDef;
			buildPos = factoryMgr->GetClosestHaven(circuit->GetSetupManager()->GetBasePos());
		} else {
			bdef = unit->GetCircuitDef();
			buildPos = factoryMgr->GetClosestHaven(unit);
		}
		if (!utils::is_valid(buildPos)) {
			buildPos = circuit->GetSetupManager()->GetBasePos();
		}
		CTerrainManager* terrainMgr = circuit->GetTerrainManager();
		buildPos = terrainMgr->GetBuildPosition(bdef, buildPos);

		if (terrainMgr->CanBeBuiltAtSafe(airpadDef, buildPos) &&
			((unit == nullptr) || terrainMgr->CanReachAtSafe(unit, buildPos, unit->GetCircuitDef()->GetBuildDistance())))
		{
			return builderMgr->EnqueueFactory(IBuilderTask::Priority::NORMAL, airpadDef, buildPos);
		}
	}

	/*
	 * check buildpower
	 */
	const float metalIncome = std::min(GetAvgMetalIncome(), GetAvgEnergyIncome())/* * ecoFactor*/;
	CCircuitDef* assistDef = factoryMgr->GetAssistDef();
	const float factoryFactor = (metalIncome - assistDef->GetBuildSpeed()) * 1.2f;
	const int nanoSize = builderMgr->GetTasks(IBuilderTask::BuildType::NANO).size();
	const float factoryPower = factoryMgr->GetFactoryPower() + nanoSize * assistDef->GetBuildSpeed();
	// A new factory is due when the switch timer runs out, or (factory_income) while none is queued and we have fewer
	// than 1 + floor(metal income without reclaim / factory_income). Due is tried at most every 30 s, so nanos are built
	// between tries that find no place for one
	const bool isTry = (frame >= factoryTryFrame);
	const bool isBelowMin = isTry && (factoryIncome > 0.f) && factoryTasks.empty()
			&& (GetEcoMetalIncome() >= factoryMgr->GetFactoryCount() * factoryIncome);
	const bool isSwitchTime = isTry && ((lastFacFrame + switchTime <= frame) || isBelowMin);
	if (isSwitchTime) {
		factoryTryFrame = frame + FRAMES_PER_SEC * 30;
	}
	// No factory at all (the plop failed, or the only factory died with no rebuild owed): one is due now, whatever the
	// income. The build power test below compares income with nano power only, so under ~10 m/s it would wait for the
	// switch timer (9 to 13 min), with nothing to build units or constructors meanwhile
	const bool isNoFactory = (factoryMgr->GetFactoryCount() == 0);
	if ((factoryPower >= factoryFactor) && !isSwitchTime && !isNoFactory) {
		return nullptr;
	}

	/*
	 * check nanos
	 */
	if (!isSwitchTime && !isNoFactory) {
		CCircuitUnit* factory = factoryMgr->NeedUpgrade();
		if ((factory != nullptr) && assistDef->IsAvailable(frame)) {
			AIFloat3 buildPos = factory->GetPos(frame);
			switch (factory->GetUnit()->GetBuildingFacing()) {
				default:
				case UNIT_FACING_SOUTH:
					buildPos.z -= 128.0f;  // def->GetZSize() * SQUARE_SIZE * 2;
					break;
				case UNIT_FACING_EAST:
					buildPos.x -= 128.0f;  // def->GetXSize() * SQUARE_SIZE * 2;
					break;
				case UNIT_FACING_NORTH:
					buildPos.z += 128.0f;  // def->GetZSize() * SQUARE_SIZE * 2;
					break;
				case UNIT_FACING_WEST:
					buildPos.x += 128.0f;  // def->GetXSize() * SQUARE_SIZE * 2;
					break;
			}

			CTerrainManager* terrainMgr = circuit->GetTerrainManager();
			CCircuitDef* bdef = (unit == nullptr) ? factory->GetCircuitDef() : unit->GetCircuitDef();
			CTerrainManager::CorrectPosition(buildPos);
			buildPos = terrainMgr->GetBuildPosition(bdef, buildPos);

			if (terrainMgr->CanBeBuiltAtSafe(assistDef, buildPos) &&
				((unit == nullptr) || terrainMgr->CanReachAtSafe(unit, buildPos, unit->GetCircuitDef()->GetBuildDistance())))
			{
				return builderMgr->EnqueueTask(IBuilderTask::Priority::HIGH, assistDef, buildPos,
											   IBuilderTask::BuildType::NANO, SQUARE_SIZE * 8, true);
			}
		}
	}

	/*
	 * check factories
	 */
	if (!factoryTasks.empty() || factoryMgr->IsRebuildOwed()) {  // a lost factory's replacement first, once safe
		return nullptr;
	}

	// factory_income: one line per floor try, the factory queued or why none was
	auto floorLog = [this, factoryMgr, isBelowMin](const char* result) {
		if (isBelowMin) {
			circuit->DLOG("FACTORY_INCOME %s: %i factories at %.1f m (one more per %.0f)", result,
					factoryMgr->GetFactoryCount(), GetEcoMetalIncome(), factoryIncome);
		}
	};

	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	const AIFloat3& enemyPos = circuit->GetEnemyManager()->GetEnemyPos();
	const bool isStart = (factoryMgr->GetFactoryCount() == 0);
	AIFloat3 buildPos;
	if (isStart) {
		buildPos = circuit->GetSetupManager()->GetBasePos();
	} else {
		// A switch goes toward the front: from our finished cluster nearest the middle of the map. The floor is there
		// for build power: the free cluster nearest our base, else the base itself (as support factories)
		AIFloat3 pos(circuit->GetSetupManager()->GetBasePos());
		CMetalManager* metalMgr = circuit->GetMetalManager();
		const CMetalData::Clusters& clusters = metalMgr->GetClusters();
		if (!isBelowMin) {
			AIFloat3 center = (pos + enemyPos) * 0.5f;
			float minSqDist = std::numeric_limits<float>::max();
			for (unsigned i = 0; i < clusters.size(); ++i) {
				if (!metalMgr->IsClusterFinished(i)) {
					continue;
				}
				const float sqDist = center.SqDistance2D(clusters[i].position);
				if (minSqDist > sqDist) {
					minSqDist = sqDist;
					pos = clusters[i].position;
				}
			}
		}

		CMetalData::PointPredicate predicate = [this, terrainMgr, &clusters](const int index) {
			return (clusterInfos[index].factory == nullptr) && !terrainMgr->IsZoneAlly(clusters[index].position);
		};
		int index = metalMgr->FindNearestCluster(pos, predicate);
		if (index >= 0) {
			buildPos = clusters[index].position;
		} else if (isBelowMin) {
			buildPos = pos;  // the base
		} else {
			return nullptr;
		}
	}

	CCircuitDef* facDef = factoryMgr->GetFactoryToBuild(buildPos, isStart);
	if (facDef == nullptr) {
		floorLog("none: no factory type fits");
		return nullptr;
	}
	if (facDef->IsRoleSupport()) {
		buildPos = circuit->GetSetupManager()->GetBasePos();
	}

	const float sqStartDist = enemyPos.SqDistance2D(circuit->GetSetupManager()->GetStartPos());
	const float sqBuildDist = enemyPos.SqDistance2D(buildPos);
	float size = (sqStartDist > sqBuildDist) ? -200.0f : 200.0f;  // std::max(facUDef->GetXSize(), facUDef->GetZSize()) * SQUARE_SIZE;
	buildPos.x += (buildPos.x > enemyPos.x) ? -size : size;
	buildPos.z += (buildPos.z > enemyPos.z) ? -size : size;

	// identify area to build by factory representatives
	CCircuitDef* bdef;
	CCircuitDef* landDef = factoryMgr->GetLandDef(facDef);
	if (landDef != nullptr) {
		if (landDef->GetMobileId() < 0) {
			bdef = landDef;
		} else {
			STerrainMapArea* area = terrainMgr->GetMobileTypeById(landDef->GetMobileId())->areaLargest;
			// FIXME: area->percentOfMap < 40.0 doesn't seem right as water identifier
			bdef = ((area == nullptr) || (area->percentOfMap < 40.0)) ? factoryMgr->GetWaterDef(facDef) : landDef;
		}
	} else {
		bdef = factoryMgr->GetWaterDef(facDef);
	}
	if (bdef == nullptr) {
		floorLog("none: no area for its units");
		return nullptr;
	}

	CTerrainManager::CorrectPosition(buildPos);
	buildPos = terrainMgr->GetBuildPosition(bdef, buildPos);

	// A lost factory's spot, its caretakers idle there and safe for a while: there, else the pick above
	CFactoryManager::SLostSite* lostSite = factoryMgr->GetRebuildSite(true, false, facDef, unit);
	if ((lostSite != nullptr) || (terrainMgr->CanBeBuiltAtSafe(facDef, buildPos) &&
		((unit == nullptr) || terrainMgr->CanReachAtSafe(unit, buildPos, unit->GetCircuitDef()->GetBuildDistance()))))
	{
		lastFacFrame = frame;
		floorLog(facDef->GetDef()->GetName());
		// NOW while few constructors, or while no factory of ours can make constructors (the replacement job was lost);
		// HIGH for the floor, so builders take it over nearby NORMAL work (economy.builder_jobs weight and travel)
		IBuilderTask::Priority priority = ((builderMgr->GetWorkerCount() <= 2) || !factoryMgr->HasBuilderFactory(frame))
				? IBuilderTask::Priority::NOW
				: isBelowMin ? IBuilderTask::Priority::HIGH : IBuilderTask::Priority::NORMAL;
		return (lostSite != nullptr)
				? factoryMgr->EnqueueRebuild(priority, facDef, *lostSite, buildPos)
				: builderMgr->EnqueueFactory(priority, facDef, buildPos);
	}

	floorLog("none: site unsafe or blocked");
	return nullptr;
}

IBuilderTask* CEconomyManager::UpdateFactoryTasks()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	return UpdateFactoryTasks(circuit->GetSetupManager()->GetBasePos());
}

IBuilderTask* CEconomyManager::UpdateStorageTasks()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	if (!builderMgr->CanEnqueueTask()) {
		return nullptr;
	}

	if ((storeDef == nullptr) || !storeDef->IsAvailable(circuit->GetLastFrame())) {
		return UpdatePylonTasks();
	}

	// Constructors reclaiming and metal close to full: storage at NOW, even if storage is already 10x income.
	// Running reclaim isn't stopped by full storage (it still denies the metal to the enemy).
	// The job scan first: it's cheaper than the storage engine call
	const std::set<IBuilderTask*>& reclaimTasks = builderMgr->GetTasks(IBuilderTask::BuildType::RECLAIM);
	const bool isReclaimStore = (reclaimStoreAt > 0.f)
			&& std::any_of(reclaimTasks.begin(), reclaimTasks.end(),
						   [](const IBuilderTask* t) { return !t->GetAssignees().empty(); })
			&& (GetMetalCur() > GetStorage(metalRes) * reclaimStoreAt);

	const std::set<IBuilderTask*>& storeTasks = builderMgr->GetTasks(IBuilderTask::BuildType::STORE);
	if (!storeTasks.empty()) {
		if (isReclaimStore) {
			for (IBuilderTask* t : storeTasks) {
				t->ChangePriority(IBuilderTask::Priority::NOW);  // upgrade the one already queued
			}
		}
		return UpdatePylonTasks();
	}

	const float metalIncome = std::min(GetAvgMetalIncome(), GetAvgEnergyIncome());
	if (!isReclaimStore && (GetStorage(metalRes) > 10 * metalIncome)) {
		return UpdatePylonTasks();
	}

	const AIFloat3& startPos = circuit->GetSetupManager()->GetBasePos();
	CMetalManager* metalMgr = circuit->GetMetalManager();
	int index = metalMgr->FindNearestSpot(startPos);
	AIFloat3 buildPos;
	if (index != -1) {
		const CMetalData::Metals& spots = metalMgr->GetSpots();
		buildPos = spots[index].position;
	} else {
		CTerrainManager* terrainMgr = circuit->GetTerrainManager();
		int terWidth = terrainMgr->GetTerrainWidth();
		int terHeight = terrainMgr->GetTerrainHeight();
		float x = terWidth / 4 + rand() % (int)(terWidth / 2);
		float z = terHeight / 4 + rand() % (int)(terHeight / 2);
		buildPos = AIFloat3(x, circuit->GetMap()->GetElevationAt(x, z), z);
	}
	return builderMgr->EnqueueTask(isReclaimStore ? IBuilderTask::Priority::NOW : IBuilderTask::Priority::HIGH,
								   storeDef, buildPos, IBuilderTask::BuildType::STORE);
}

IBuilderTask* CEconomyManager::EnqueueFillEnergy(CCircuitDef* cdef, const AIFloat3& pos, CCircuitUnit* unit,
		IUnitTask::Priority priority)
{
	const float maxDist = GetFillDist(cdef);
	if (maxDist <= 0.f) {
		return nullptr;
	}
	energyGrid->SetAuthority(circuit);
	CEnergyGrid::SLinkSite site;
	AIFloat3 buildPos;
	int step;
	IGridLink* gap = energyGrid->FindFillSite(cdef, pos, maxDist, GetFillPredicate(cdef, unit), site, buildPos, step);
	if (!utils::is_valid(buildPos)) {
		return nullptr;
	}
	LogEnergyJob(cdef, (step == 1) ? "fill-bare-mex" : (step == 2) ? "fill-gap" : "fill-poor-grid", buildPos, &site.from, &site.to);
	// An energy job on that exact site, so every energy rule applies; it holds the gap (one piece per gap at a time)
	IBuilderTask* task = circuit->GetBuilderManager()->EnqueueTask(priority, cdef, buildPos, IBuilderTask::BuildType::ENERGY, 0.f, true);
	task->SetBuildPos(buildPos);
	static_cast<CBEnergyTask*>(task)->SetLinkSite(site, gap);
	return task;
}

float CEconomyManager::GetFillDist(CCircuitDef* cdef)
{
	if (!IsFillDef(cdef) || (energyGrid == nullptr)) {
		return 0.f;
	}
	// Short of energy: only a third as far, as the walk would outlast the build (the nearest metal spot instead)
	return IsEnergyShort() ? fillDist / 3.f : fillDist;
}

bool CEconomyManager::HasFillSite(CCircuitDef* cdef, const AIFloat3& pos, CCircuitUnit* unit)
{
	const float maxDist = GetFillDist(cdef);
	if (maxDist <= 0.f) {
		return false;
	}
	energyGrid->SetAuthority(circuit);
	CEnergyGrid::SLinkSite site;
	AIFloat3 buildPos;
	int step;
	energyGrid->FindFillSite(cdef, pos, maxDist, GetFillPredicate(cdef, unit), site, buildPos, step);
	return utils::is_valid(buildPos);
}

CEnergyGrid::Predicate CEconomyManager::GetFillPredicate(CCircuitDef* cdef, CCircuitUnit* unit)
{
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	return [this, terrainMgr, builderMgr, cdef, unit](const AIFloat3& p) {
		return !terrainMgr->IsZoneAlly(p) && terrainMgr->CanBeBuiltAtSafe(cdef, p) && IsAllowedAt(cdef, p)
			&& ((unit != nullptr) ? terrainMgr->CanReachAtSafe(unit, p, unit->GetCircuitDef()->GetBuildDistance())
								  : builderMgr->IsBuilderInArea(cdef, p));
	};
}

IBuilderTask* CEconomyManager::EnqueueCheapEnergy(CCircuitDef* cdef, const AIFloat3& pos, CCircuitUnit* unit,
		IUnitTask::Priority priority, float shake)
{
	IBuilderTask* task = EnqueueFillEnergy(cdef, pos, unit, priority);
	if ((task == nullptr) && !IsBaseOnlyAt(cdef, pos) && circuit->GetTerrainManager()->CanBeBuiltAt(cdef, pos)) {
		task = circuit->GetBuilderManager()->EnqueueTask(priority, cdef, pos, IBuilderTask::BuildType::ENERGY, shake, true);
		if (IsFillDef(cdef)) {
			LogEnergyJob(cdef, "here", pos);  // the mex chain's (at its mex) or a builder's last resort (where it stands)
		}
	}
	return task;
}

void CEconomyManager::LogEnergyJob(const CCircuitDef* cdef, const char* path, const AIFloat3& pos,
		const AIFloat3* from, const AIFloat3* to) const
{
	const int sec = circuit->GetLastFrame() / FRAMES_PER_SEC;
	const char* name = cdef->GetDef()->GetName();
	if ((from != nullptr) && (to != nullptr)) {
		circuit->DLOG("ENERGY_JOB %i:%02i %s %s at (%.0f, %.0f) from (%.0f, %.0f) to (%.0f, %.0f)", sec / 60, sec % 60,
				name, path, pos.x, pos.z, from->x, from->z, to->x, to->z);
	} else {
		circuit->DLOG("ENERGY_JOB %i:%02i %s %s at (%.0f, %.0f)", sec / 60, sec % 60, name, path, pos.x, pos.z);
	}
}

bool CEconomyManager::IsBaseOnlyAt(CCircuitDef* cdef, const AIFloat3& pos) const
{
	return (baseOnlyDefs.find(cdef) != baseOnlyDefs.end()) && (circuit->GetMap()->GetElevationAt(pos.x, pos.z) > tidalHeight);
}

bool CEconomyManager::IsAllowedAt(CCircuitDef* cdef, const AIFloat3& pos) const
{
	if (!IsBaseOnlyAt(cdef, pos)) {
		return true;
	}
	const float baseRange = circuit->GetMilitaryManager()->GetBaseDefRange();
	const float radius = (baseOnlyRadius > 0.f) ? std::min(baseOnlyRadius, baseRange) : baseRange;
	return pos.SqDistance2D(circuit->GetSetupManager()->GetBasePos()) < SQUARE(radius);
}

void CEconomyManager::UpdateLinkerPieces()
{
	const int frame = circuit->GetLastFrame();
	const bool isRush = IsEnergyOverflow() && (overflow.highInc >= 0.f) && (GetAvgEnergyIncome() * ecoFactor >= overflow.highInc);
	for (IBuilderTask* task : circuit->GetBuilderManager()->GetTasks(IBuilderTask::BuildType::PYLON)) {
		CBPylonTask* pylonTask = static_cast<CBPylonTask*>(task);
		IGridLink* link = pylonTask->GetLink();
		if (link == nullptr) {  // the grid link watchdog's
			continue;
		}
		// No nanoframe yet after link_stuck_sec: the linker plans past it, and it stays HIGH until done
		const bool isStuck = (linkStuckFrames > 0) && (task->GetTarget() == nullptr)
				&& (frame - pylonTask->GetQueuedFrame() >= linkStuckFrames);
		link->SetStuck(isStuck);  // read by the next search's tree filter
		if (isStuck) {
			pylonTask->Promote();
		}
		const IBuilderTask::Priority priority = (isRush || pylonTask->IsPromoted()) ? IBuilderTask::Priority::HIGH
				: IBuilderTask::Priority::NORMAL;
		if (task->GetPriority() != priority) {
			task->ChangePriority(priority);
		}
	}
}

IBuilderTask* CEconomyManager::UpdatePylonTasks()
{
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	if (energyGrid != nullptr) {
		UpdateLinkerPieces();
	}
	if (!builderMgr->CanEnqueueTask()) {
		return nullptr;
	}

	const float energyIncome = GetAvgEnergyIncome();
	const float metalIncome = std::min(GetAvgMetalIncome(), energyIncome);
	if (metalIncome * ecoFactor < pylonLinkInc) {
		return nullptr;
	}

	const float cost = pylonDef->GetCostM();
	unsigned count = builderMgr->GetBuildPower() / cost * 8 + 1;
	if (builderMgr->GetTasks(IBuilderTask::BuildType::PYLON).size() >= count) {
		return nullptr;
	}

	energyGrid->SetAuthority(circuit);
	energyGrid->Update();

	CCircuitDef* buildDef;
	AIFloat3 buildPos;
	IGridLink* link = energyGrid->GetLinkToBuild(buildDef, buildPos);
	if ((link == nullptr) || (buildDef == nullptr)) {
		return nullptr;
	}

	if (utils::is_valid(buildPos)) {
		// Exactly there (CEnergyGrid::FindLinkSite's site links), reserved now so the next search skips it
		IBuilderTask* task = builderMgr->EnqueuePylon(IBuilderTask::Priority::NORMAL, buildDef, buildPos, link, buildDef->GetCostM());
		task->SetBuildPos(buildPos);
		UpdateLinkerPieces();  // HIGH at once while overflowing
		LogEnergyJob(buildDef, "linker", buildPos);
		return task;
	} else {
		link->SetValid(false);
		energyGrid->SetForceRebuild(true);
		// TODO: Optimize: when invalid link appears start watchdog gametask
		//       that will traverse invalidLinks vector and enable link on timeout.
		//       When invalidLinks is empty remove watchdog gametask.
		circuit->GetScheduler()->RunTaskAfter(std::make_shared<CGameTask>([link](CEnergyGrid* energyGrid) {
			link->SetValid(true);
			energyGrid->SetForceRebuild(true);
		}, energyGrid), FRAMES_PER_SEC * 120);
	}

	return nullptr;
}

bool CEconomyManager::IsGridConsumer(CCircuitDef* cdef) const
{
	return (cdef != nullptr) && (energyGrid != nullptr) && (energyGrid->GetNeededLink(cdef->GetId()) > 0.f);
}

bool CEconomyManager::IsGridReachable(CCircuitDef* cdef, const AIFloat3& pos, int maxPylons, float margin)
{
	if ((cdef == nullptr) || (energyGrid == nullptr)) {
		return true;
	}
	const float needed = energyGrid->GetNeededLink(cdef->GetId());
	if (needed <= 0.f) {
		return true;
	}
	// The watchdog's pylons link each other at 2 x their range; 0.85 leaves room for the site search
	const int pylons = (maxPylons >= 0) ? std::min(maxPylons, gridLinkMaxPylons) : gridLinkMaxPylons;
	const float linkMargin = (margin >= 0.f) ? std::max(margin, 1.f) : gridLinkMargin;
	const float pylonLink = (pylons > 0) ? energyGrid->GetPylonRange(pylonDef->GetId()) : 0.f;
	const float reach = energyGrid->GetPylonRange(cdef->GetId()) + pylonLink * 2.f * 0.85f * pylons;
	for (const CEnergyGrid::SGridNode& node : energyGrid->GetGridNodes()) {
		if ((node.capacity >= needed * linkMargin) && (pos.distance2D(node.pos) - node.range < reach)) {
			return true;
		}
	}
	return false;
}

void CEconomyManager::WatchGridLink(CCircuitUnit* unit)
{
	if (gridLinkMaxPylons <= 0) {
		return;
	}
	// A consumer from its nanoframe; big energy once finished (a nanoframe makes nothing): its energy only
	// overdrives mexes on its own grid
	const bool isProducer = !IsGridConsumer(unit->GetCircuitDef());
	if (isProducer && ((gridLinkProducers.find(unit->GetCircuitDef()) == gridLinkProducers.end()) || unit->GetUnit()->IsBeingBuilt())) {
		return;
	}
	// Kept if already watched (created, then finished). First read after one slow update of the overdrive
	// gadget: it marks every new consumer unpowered at first
	gridLinks.emplace(unit->GetId(), SGridLink{0, circuit->GetLastFrame() + FRAMES_PER_SEC * 2, 0, 0, -RgtVector, 0, isProducer});
}

void CEconomyManager::AbortGridPylon(const SGridLink& info)
{
	IBuilderTask* task = FindGridPylonTask(info.pylonPos);
	if ((task != nullptr) && (task->GetTarget() == nullptr)) {
		circuit->GetBuilderManager()->AbortTask(task);
	}
}

void CEconomyManager::UpdateGridLinks()
{
	if (gridLinks.empty()) {
		return;
	}
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	const int frame = circuit->GetLastFrame();
	for (auto it = gridLinks.begin(); it != gridLinks.end();) {
		CCircuitUnit* unit = circuit->GetTeamUnit(it->first);
		if (unit == nullptr) {  // captured or given away: UnitDestroyed didn't run
			AbortGridPylon(it->second);
			it = gridLinks.erase(it);
			continue;
		}
		SGridLink& info = (it++)->second;
		if (frame < info.nextFrame) {
			continue;
		}
		// Our pylon still queued or building: wait for it. Once it's up, read again after the gadget's next grid update
		if (utils::is_valid(info.pylonPos)) {
			if (FindGridPylonTask(info.pylonPos) == nullptr) {
				info.pylonPos = -RgtVector;
			}
			info.nextFrame = frame + FRAMES_PER_SEC * 2;
			continue;
		}
		info.nextFrame = frame + FRAMES_PER_SEC * 10;
		// Paralysed or disarmed: out of the grid for now, and its gridNumber is stale. Not a read
		Unit* u = unit->GetUnit();
		if (CEnergyGrid::IsOffGrid(u, !info.isProducer)) {
			continue;
		}
		// A producer's grid as the snapshot has it; not in it (just paralysed, or newer than the snapshot): not a read
		const CEnergyGrid::SGridNode* self = info.isProducer ? energyGrid->GetGridNode(unit->GetId()) : nullptr;
		if (info.isProducer && (self == nullptr)) {
			continue;
		}
		if (info.isProducer ? (self->mexCount > 0) : (u->GetRulesParamFloat("lowpower", 0.f) <= 0.f)) {
			info.darkReads = 0;
			info.pylons = 0;
			info.backoff = 0;
			continue;
		}
		// Two unpowered (producer: mex-less) reads in a row (10 s apart): a stunned fusion or a wind lull doesn't spend pylons
		if (++info.darkReads < 2) {
			continue;
		}
		if (!LinkToGrid(unit, info)) {
			info.backoff = utils::clamp(info.backoff * 2, FRAMES_PER_SEC * 60, FRAMES_PER_SEC * 300);
			info.nextFrame = frame + info.backoff;
		}
	}
}

bool CEconomyManager::LinkToGrid(CCircuitUnit* unit, SGridLink& info)
{
	const int frame = circuit->GetLastFrame();
	const float pylonLink = energyGrid->GetPylonRange(pylonDef->GetId());  // 0: no real pylon (default def)
	// A producer still makes its energy off the grid, linking only adds overdrive: at most half its cost in pylons
	const int maxPylons = info.isProducer
			? std::min(gridLinkMaxPylons, (int)(unit->GetCircuitDef()->GetCostM() * 0.5f / pylonDef->GetCostM()))
			: gridLinkMaxPylons;
	if ((pylonLink <= 0.f) || (info.pylons >= maxPylons) || !pylonDef->IsAvailable(frame)) {
		return false;
	}
	// Its grid as the snapshot has it: a live read could be newer than the snapshot after the game renumbers grids.
	// Not in it (just paralysed, or the snapshot predates it): look again on the next read
	const CEnergyGrid::SGridNode* self = energyGrid->GetGridNode(unit->GetId());
	if (self == nullptr) {
		return true;
	}
	const int ourGrid = self->grid;
	const std::vector<CEnergyGrid::SGridNode>& nodes = energyGrid->GetGridNodes();
	// Another consumer in the same grid already has a pylon queued (Big Berthas stand together): that one grows
	// the grid for both, so wait for it instead of laying a second line beside it
	for (const auto& kv : gridLinks) {
		if ((kv.first != unit->GetId()) && utils::is_valid(kv.second.pylonPos) && (kv.second.grid == ourGrid)) {
			return true;
		}
	}
	const float need = energyGrid->GetNeededLink(unit->GetCircuitDef()->GetId()) * gridLinkMargin;

	// Closest pair: a building in its own grid (itself, our earlier pylons, a mex it touches) and one of another grid
	// with enough energy (a producer's: with a mex). Never towards its own grid: pylons can't help a grid that is short of energy
	const CEnergyGrid::SGridNode* from = nullptr;
	const CEnergyGrid::SGridNode* to = nullptr;
	float minGap = std::numeric_limits<float>::max();
	for (const CEnergyGrid::SGridNode& a : nodes) {
		if (a.grid != ourGrid) {
			continue;
		}
		for (const CEnergyGrid::SGridNode& b : nodes) {
			// A producer's target: another grid with a mex, so its energy overdrives them
			if ((b.grid == ourGrid) || (info.isProducer ? (b.mexCount == 0) : (b.capacity < need))) {
				continue;
			}
			const float gap = a.pos.distance2D(b.pos) - a.range - b.range;
			if (gap < minGap) {
				minGap = gap;
				from = &a;
				to = &b;
			}
		}
	}
	if (from == nullptr) {
		return false;
	}
	if (minGap <= 0.f) {
		return true;  // in reach already: the gadget links them on its next update
	}
	const float span = pylonLink * 2.f * 0.85f;
	const int count = (int)std::ceil(minGap / span);
	if (info.pylons + count > maxPylons) {
		return false;
	}

	// On the line to the target: the last pylon goes midway through the overlap of both reaches, any other as far
	// out as still links to its grid. Each step starts from the grown grid, so it re-plans around blocked ground
	const CEnergyGrid::SLinkSite site = {from->pos, to->pos, from->range + pylonLink, to->range + pylonLink, count <= 1};
	const AIFloat3 buildPos = energyGrid->FindLinkSite(pylonDef, site, pylonLink * 0.5f, [](const AIFloat3&) { return true; });
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	if (!utils::is_valid(buildPos) || !terrainMgr->CanBeBuiltAtSafe(pylonDef, buildPos)) {
		return false;
	}

	// Exactly there: CBPylonTask would otherwise search again around it and could miss the link
	// A producer's at NORMAL: unlike a consumer, it works unlinked
	const IBuilderTask::Priority priority = info.isProducer ? IBuilderTask::Priority::NORMAL : IBuilderTask::Priority::HIGH;
	IBuilderTask* task = circuit->GetBuilderManager()->EnqueuePylon(priority, pylonDef, buildPos, nullptr, pylonDef->GetCostM());
	task->SetBuildPos(buildPos);
	info.pylonPos = buildPos;
	info.grid = ourGrid;
	++info.pylons;
	return true;
}

IBuilderTask* CEconomyManager::FindGridPylonTask(const AIFloat3& pos) const
{
	if (!utils::is_valid(pos)) {
		return nullptr;
	}
	for (IBuilderTask* task : circuit->GetBuilderManager()->GetTasks(IBuilderTask::BuildType::PYLON)) {
		if (task->GetTaskPos().SqDistance2D(pos) < SQUARE(SQUARE_SIZE)) {
			return task;
		}
	}
	return nullptr;
}

void CEconomyManager::AddMorphee(CCircuitUnit* unit)
{
	if (!unit->IsUpgradable() || (unit->GetTask() == nullptr)) {
		return;
	}
	morphees.insert(unit);
	if (morph == nullptr) {
		morph = std::make_shared<CGameTask>(&CEconomyManager::UpdateMorph, this);
		circuit->GetScheduler()->RunTaskEvery(morph, FRAMES_PER_SEC * 10);
	}
}

void CEconomyManager::UpdateMorph()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	if (morphees.empty()) {
		circuit->GetScheduler()->RemoveTask(morph);
		morph = nullptr;
		return;
	}

	const float energyIncome = GetAvgEnergyIncome();
	const float metalIncome = std::min(GetAvgMetalIncome(), energyIncome);
	if ((metalIncome * ecoFactor < 10) || !IsExcessed() || !IsMetalFull() || (GetMetalPull() * 0.8f > metalIncome)) {
		return;
	}

	auto it = morphees.begin();
	while (it != morphees.end()) {
		CCircuitUnit* unit = *it;
		if ((unit->GetTask()->GetType() == IUnitTask::Type::PLAYER) ||
			((unit->GetTask()->GetType() == IUnitTask::Type::RETREAT)
				&& static_cast<CRetreatTask*>(unit->GetTask())->IsFlee()) ||  // a health retreat may still morph
			(unit->GetUnit()->GetHealth() < unit->GetUnit()->GetMaxHealth() * 0.8f) ||
			circuit->GetBuilderManager()->IsCommInDanger(unit))  // no metal into a commander that may die mid-morph
		{
			++it;
		} else {
			unit->Upgrade();  // Morph();
			it = morphees.erase(it);
			break;  // one unit at a time
		}
	}
}

void CEconomyManager::StartCommander(ICoreUnit::Id unitId, int retries)
{
	CCircuitUnit* unit = circuit->GetTeamUnit(unitId);
	if (unit == nullptr) {
		return;
	}
	const bool isPlop = (unit->GetUnit()->GetRulesParamFloat("facplop", 0) == 1);
	if (!isPlop && (retries > 0)) {  // tried every frame, then without the plop, as at 1 s before
		circuit->GetScheduler()->RunTaskAfter(std::make_shared<CGameTask>(&CEconomyManager::StartCommander, this,
				unitId, retries - 1), 1);
		return;
	}
	int frame = circuit->GetLastFrame();
	bool isStart = (frame < FRAMES_PER_SEC * 10);
	AIFloat3 buildPos = -RgtVector;
	if (isPlop) {
		// TODO: check factory's customparam ploppable=1
		const AIFloat3& pos = unit->GetPos(frame);
		CCircuitDef* facDef = circuit->GetFactoryManager()->GetFactoryToBuild(pos, isStart);
		if (facDef != nullptr) {
			// Enqueue factory
			CTerrainManager* terrainMgr = circuit->GetTerrainManager();
			const float range = std::max(facDef->GetDef()->GetXSize(), facDef->GetDef()->GetZSize())
					* SQUARE_SIZE / 2 * 1.4f + unit->GetCircuitDef()->GetRadius();
			buildPos = terrainMgr->ShiftPos(facDef, pos, range, true);
			CBuilderManager* builderMgr = circuit->GetBuilderManager();
			IBuilderTask* task = builderMgr->EnqueueFactory(IBuilderTask::Priority::NOW, facDef, buildPos,
															SQUARE_SIZE, true, true, 0);
			static_cast<ITaskManager*>(builderMgr)->AssignTask(unit, task);
			circuit->DLOG("PLOP %s queued at (%.0f, %.0f) on frame %i", facDef->GetDef()->GetName(), buildPos.x, buildPos.z,
					frame);
		} else {
			circuit->DLOG("PLOP none: no factory type fits at (%.0f, %.0f)", pos.x, pos.z);
		}
	} else {
		circuit->DLOG("PLOP none: the commander has no facplop on frame %i", frame);
	}

	if (!isStart) {
		return;
	}
	int morphFrame = circuit->GetSetupManager()->GetMorphFrame(unit->GetCircuitDef());
	if (morphFrame >= 0) {
		circuit->GetScheduler()->RunTaskAt(std::make_shared<CGameTask>([this, unitId]() {
			// Force commander level 0 to morph
			CCircuitUnit* unit = this->circuit->GetTeamUnit(unitId);
			if ((unit != nullptr) && (unit->GetTask() != nullptr) &&
				(unit->GetTask()->GetType() != IUnitTask::Type::PLAYER))
			{
				const std::map<std::string, std::string>& customParams = unit->GetCircuitDef()->GetDef()->GetCustomParams();
				auto it = customParams.find("level");
				if ((it != customParams.end()) && (utils::string_to_int(it->second) <= 1)) {
					unit->Upgrade();  // Morph();
				}
			}
		}), morphFrame);
	}
}

void CEconomyManager::OpenStrategy(const CCircuitDef* facDef, const AIFloat3& pos)
{
	const std::vector<CCircuitDef::RoleT>* opener = circuit->GetSetupManager()->GetOpener(facDef);
	if (opener == nullptr) {
		return;
	}
	CFactoryManager* factoryMgr = circuit->GetFactoryManager();
	for (CCircuitDef::RoleT type : *opener) {
		CCircuitDef* buildDef = factoryMgr->GetRoleDef(facDef, type);
		if ((buildDef == nullptr) || !buildDef->IsAvailable(circuit->GetLastFrame())) {
			continue;
		}
		CRecruitTask::Priority priotiry;
		CRecruitTask::RecruitType recruit;
		if (type == ROLE_TYPE(BUILDER)) {
			priotiry = CRecruitTask::Priority::NORMAL;
			recruit  = CRecruitTask::RecruitType::BUILDPOWER;
			factoryMgr->CountBuilder(CFactoryManager::BuilderWhy::OPENER);
		} else {
			priotiry = CRecruitTask::Priority::HIGH;
			recruit  = CRecruitTask::RecruitType::FIREPOWER;
		}
		factoryMgr->EnqueueTask(priotiry, buildDef, pos, recruit, 128.f);
	}
}

float CEconomyManager::GetPylonIncMult() const
{
	return utils::eval_curve(pylonIncCurve, (float)circuit->GetLastFrame() / FRAMES_PER_SEC);
}

void CEconomyManager::UpdateEcoFactor()
{
	// Allies alive (a resigned AI ally stops counting) and eps_step at this game second
	const float allies = std::max(circuit->GetAllyTeam()->GetAliveSize(), 1);
	ecoFactor = (allies - 1.f) * utils::eval_curve(ecoStepCurve, (float)circuit->GetLastFrame() / FRAMES_PER_SEC, 0.25f) + 1.f;
}

float CEconomyManager::GetMaxBuildSec() const
{
	const int frame = circuit->GetLastFrame();
	return (frame < buildSecFrame) ? MAX_BUILD_SEC
			: MAX_BUILD_SEC * utils::eval_curve(buildSecCurve, (float)frame / FRAMES_PER_SEC);
}

float CEconomyManager::GetEcoMetalIncome() const
{
	Team* team = circuit->GetTeam();
	const float odBase = team->GetRulesParamFloat("OD_metalBase", -1.f);
	return (odBase < 0.f) ? GetAvgMetalIncome()
			: odBase + team->GetRulesParamFloat("OD_metalOverdrive", 0.f) + team->GetRulesParamFloat("OD_metalMisc", 0.f);
}

float CEconomyManager::GetTeamMetalIncome() const
{
	Team* team = circuit->GetTeam();
	const float odBase = team->GetRulesParamFloat("OD_team_metalBase", -1.f);
	return (odBase < 0.f) ? GetAvgMetalIncome() : odBase + team->GetRulesParamFloat("OD_team_metalOverdrive", 0.f)
			+ team->GetRulesParamFloat("OD_team_metalMisc", 0.f);
}

float CEconomyManager::GetStorage(Resource* res)
{
	return economy->GetStorage(res) - HIDDEN_STORAGE;
}

void CEconomyManager::UpdateEconomy()
{
	if (ecoFrame + TEAM_SLOWUPDATE_RATE >= circuit->GetLastFrame()) {
		return;
	}
	ecoFrame = circuit->GetLastFrame();

	const float curMetal = GetMetalCur();
	const float storMetal = GetStorage(metalRes);
	isMetalEmpty = curMetal < storMetal * 0.2f;
	isMetalFull = curMetal > storMetal * 0.8f;
	isEnergyStalling = std::min(GetAvgMetalIncome() - GetMetalPull(), .0f)/* * 0.98f*/ > std::min(GetAvgEnergyIncome() - GetEnergyPull(), .0f);
	const float curEnergy = GetEnergyCur();
	const float storEnergy = GetStorage(energyRes);
	isEnergyEmpty = curEnergy < storEnergy * 0.1f;
	// Stall latches (the builder rule's CBuilderManager::IsStallSpend): on below half the refill level with pull above
	// income x 1.2; off once storage is back at the refill level or income catches up with pull. The gap between
	// the two keeps the rule from flickering, and the income test ends it as soon as constructors stop adding pull.
	auto latch = [](bool isOn, float cur, float stor, float income, float pull) {
		const float refill = stor * STALL_REFILL;
		return isOn ? ((cur < refill) && (income < pull)) : ((cur < refill * 0.5f) && (income * 1.2f < pull));
	};
	isMetalStall = latch(isMetalStall, curMetal, storMetal, GetAvgMetalIncome(), GetMetalPull());
	isEnergyStall = latch(isEnergyStall, curEnergy, storEnergy, GetAvgEnergyIncome(), GetEnergyPull());

	if (ecoFrame <= efInfo.startFrame) {
		energyFactor = efInfo.startFactor;
	} else if (ecoFrame >= efInfo.endFrame) {
		energyFactor = efInfo.endFactor;
	} else {
		energyFactor = efInfo.fraction * (ecoFrame - efInfo.startFrame) + efInfo.startFactor;
	}

	if (ecoFrame <= bdInfo.startFrame) {
		buildDelay = bdInfo.startDelay;
	} else if (ecoFrame >= bdInfo.endFrame) {
		buildDelay = bdInfo.endDelay;
	} else {
		buildDelay = int(bdInfo.fraction * (ecoFrame - bdInfo.startFrame)) + bdInfo.startDelay;
	}

	if (mexCount <= mspInfos.front().mex) {
		pullMtoS = mspInfos.front().pull;
	} else if (mexCount >= mspInfos.back().mex) {
		pullMtoS = mspInfos.back().pull;
	} else {
		auto it = std::lower_bound(mspInfos.cbegin(), mspInfos.cend(), mexCount, SPullMtoS());
		const SPullMtoS& mspInfo = *--it;
		pullMtoS = mspInfo.fraction * (mexCount - mspInfo.mex) + mspInfo.pull;
	}
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	// ms_pull_income: metal income without reclaim, its curve's income points divided by our allied team size (alive
	// players), so each player of a team game reads them as a share of the 1v1 values; ms_pull_army: known enemy army
	// metal value per enemy team over ours (hidden enemies fading), from ms_pull_army.since and while any enemy army is known
	const float ecoIncome = GetEcoMetalIncome();
	const int allySize = std::max(circuit->GetAllyTeam()->GetAliveSize(), 1);
	mspIncomeMult = utils::eval_curve(mspIncomeCurve, ecoIncome * allySize);
	const bool isArmyOn = (ecoFrame >= mspArmyFrame);
	float enemyMetal = 0.f, ourMetal = 0.f;
	const float armyRatio = isArmyOn ? militaryMgr->GetEnemyArmyRatio(enemyMetal, ourMetal) : -1.f;
	mspArmyMult = (armyRatio >= 0.f) ? utils::eval_curve(mspArmyCurve, armyRatio) : 1.f;
	// ms_pull_mex: ally-team finished mexes over all metal spots, every 10 s (MarkAllyMexes walks every spot)
	if (!mspMexCurve.empty() && (ecoFrame >= mspMexFrame)) {
		mspMexFrame = ecoFrame + FRAMES_PER_SEC * 10;
		CMetalManager* mm = circuit->GetMetalManager();
		mm->MarkAllyMexes();
		const size_t spotCount = mm->GetSpots().size();
		mspMexX = (spotCount > 0) ? float(mm->GetMexCount()) / spotCount : 0.f;
		mspMexMult = utils::eval_curve(mspMexCurve, mspMexX);
	}
	const float basePull = pullMtoS;
	pullMtoS *= mspIncomeMult * mspArmyMult * mspMexMult * mspMapMult;
	mspArmyRatio = armyRatio;
	if (ecoFrame >= mspLogFrame) {
		mspLogFrame = ecoFrame + FRAMES_PER_SEC * 30;
		circuit->DLOG("MS_PULL %.2f: base %.2f x income %.2f (%.1f m, points / %i allies) x army %.2f (enemy/ours %.2f metal: %.0f / %.0f%s)"
				" x mex %.2f (ally %.0f%%) x map %.2f (density %.1f)",
				pullMtoS, basePull, mspIncomeMult, ecoIncome, allySize, mspArmyMult, armyRatio, enemyMetal, ourMetal,
				isArmyOn ? "" : ", before since", mspMexMult, mspMexX * 100.f, mspMapMult, mspMapX);
	}
	// Public chat when ms_pull has moved by ms_pull_chat (relative) since the last line, at most every 20 s; the first
	// value is only noted. A float compare, so a value that moved and came back posts nothing
	if (mspChatPull < 0.f) {
		mspChatPull = pullMtoS;
	} else if ((mspChatChange > 0.f) && (ecoFrame >= mspChatFrame)
		&& (std::fabs(pullMtoS - mspChatPull) > mspChatChange * std::max(mspChatPull, 0.01f)))
	{
		mspChatPull = pullMtoS;
		mspChatFrame = ecoFrame + FRAMES_PER_SEC * 20;
		// Each factor with the measure it reads: mex share of all spots, metal income without reclaim, and the two
		// armies' metal value (enemy per enemy team, as GetEnemyArmyRatio)
		const size_t spotCount = circuit->GetMetalManager()->GetSpots().size();
		std::string msg = "/say <CircuitAI> ms_pull: " + utils::float_to_string(pullMtoS, "%.2f")
				+ " = base " + utils::float_to_string(basePull, "%.2f")
				+ utils::int_to_string((spotCount > 0) ? int(100 * mexCount / spotCount) : 0, " (mex %i%%)")
				+ " x income " + utils::float_to_string(mspIncomeMult, "%.2f")
				+ utils::float_to_string(ecoIncome, " (%.1f m/s)")
				+ " x army " + utils::float_to_string(mspArmyMult, "%.2f");
		msg += (armyRatio >= 0.f)
				? " (enemy " + utils::float_to_string(enemyMetal, "%.0f") + " / ours "
					+ utils::float_to_string(ourMetal, "%.0f") + " metal = "
					+ utils::float_to_string(std::min(armyRatio, 99.f), "%.2f") + ")"
				: (isArmyOn ? std::string(" (no enemy army known)") : std::string(" (before since)"));
		msg += " x mex " + utils::float_to_string(mspMexMult, "%.2f")
				+ utils::int_to_string(int(100 * mspMexX), " (ally %i%%)")
				+ " x map " + utils::float_to_string(mspMapMult, "%.2f");
		circuit->GetGame()->SendTextMessage(msg.c_str(), 0);
	}
}

} // namespace circuit
