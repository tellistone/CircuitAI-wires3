/*
 * BuilderManager.cpp
 *
 *  Created on: Dec 1, 2014
 *      Author: rlcevg
 */

#include "module/BuilderManager.h"
#include "module/EconomyManager.h"
#include "module/MilitaryManager.h"
#include "module/RaidDefence.h"
#include "module/Protect.h"
#include "module/SetPiece.h"
#include "module/Strategy.h"
#include "module/SensorPlanner.h"
#include "module/FactoryManager.h"
#include "module/Frontline.h"
#include "module/MexBoard.h"
#include "module/SpotScorer.h"
#include "module/TurretPicker.h"
#include "map/InfluenceMap.h"
#include "map/ThreatMap.h"
#include "map/MapManager.h"
#include "spring/SpringMap.h"
#include "resource/MetalManager.h"
#include "setup/SetupManager.h"
#include "terrain/ChokeMap.h"
#include "terrain/TerrainManager.h"
#include "unit/enemy/EnemyUnit.h"
#include "unit/ally/AllyUnit.h"
#include "unit/action/TravelAction.h"
#include "terrain/path/PathFinder.h"
#include "terrain/path/QueryCostMap.h"
#include "task/NilTask.h"
#include "task/IdleTask.h"
#include "task/RetreatTask.h"
#include "task/builder/GenericTask.h"
#include "task/builder/WaitTask.h"
#include "task/builder/FactoryTask.h"
#include "task/builder/NanoTask.h"
#include "task/builder/StoreTask.h"
#include "task/builder/PylonTask.h"
#include "task/builder/EnergyTask.h"
#include "task/builder/DefenceTask.h"
#include "task/builder/BunkerTask.h"
#include "task/builder/BigGunTask.h"
#include "task/builder/RadarTask.h"
#include "task/builder/SonarTask.h"
#include "task/builder/MexTask.h"
#include "task/builder/TerraformTask.h"
#include "task/builder/RepairTask.h"
#include "task/builder/ReclaimTask.h"
#include "task/builder/RestoreTask.h"
#include "task/builder/PatrolTask.h"
#include "task/builder/StandTask.h"
#include "task/builder/EscortTask.h"
#include "task/fighter/SquadTask.h"
#include "task/fighter/ArtilleryTask.h"
#include "task/fighter/AntiHeavyTask.h"
#include "task/fighter/AttackTask.h"
#include "task/builder/CombatTask.h"
#include "task/builder/BuildChain.h"
#include "CircuitAI.h"
#include "util/Scheduler.h"
#include "util/Utils.h"
#include "json/json.h"

#include "Command.h"
#include "Log.h"

namespace circuit {

using namespace springai;

static constexpr int COMM_FLEE_INTERVAL = FRAMES_PER_SEC / 2;  // commander flee check rate
static constexpr int COMM_FLEE_MIN_FRAMES = FRAMES_PER_SEC * 3;  // a flee lasts at least this long
static constexpr float COMM_ESCAPE_MIN = DEFAULT_SLACK * 4;  // a flee goal nearer than this is no escape: stay and fight
static constexpr float COMM_END_COVER_MOD = 1.25f;  // ending a flee, starting a home fight or a job in a flee zone on cover needs this x the enemy threat covered
static constexpr int COMM_STATE_FRAMES = 4;  // the danger list, cover list and each commander's state are reused this long
static constexpr int COMM_DANGER_MEMORY = FRAMES_PER_SEC * 5;  // jobs and morph starts keep a danger this long after it left radar and LOS
static constexpr int BUILDER_SCAR_FRAMES = FRAMES_PER_SEC * 5;  // other builders all keep jobs off a spot one of them fled from this long
static constexpr int BUILDER_CORNER_TIMEOUT = FRAMES_PER_SEC * 30;  // an unstarted cornered defence nobody builds is dropped after this
static constexpr float CORNER_COST_MAX = 2.f;  // turret.same_radius: a cornered builder's next defence costs at most this x the first that can hit
static constexpr int BUILDER_IDLE_WAIT = FRAMES_PER_SEC * 3;  // other builders idle in a flee zone with no safe job look again after this
static constexpr int TURRET_ASK_FRAMES = FRAMES_PER_SEC * 10;  // an after-flee turret request lasts this long
static constexpr int LINE_PAUSE_FRAMES = FRAMES_PER_SEC * 60;  // an enemy line choke weighs no shield and doesn't go first this long after an order there
static constexpr float SIEGE_OFFSET = 48.f;  // quota.raid_defence: the factory's turret this far past its footprint
static constexpr int SIEGE_STAND_FRAMES = FRAMES_PER_SEC * 10;  // ... a called commander's stand job, renewed while called
// Commander attack (commander.json attack, TryCommAttack)
static constexpr unsigned COMM_ATTACK_TICKS = 4;  // tried on every 4th flee pass (2 s)
static constexpr float COMM_ATTACK_HEALTH_MARGIN = 0.15f;  // and at least its retreat health + this
static constexpr float COMM_ATTACK_KEEP_RADIUS = 1.25f;  // the current target is kept out to this x radius
static constexpr float COMM_ATTACK_STILL = 0.1f;  // a mobile raid target slower than this x its top speed stands still
static constexpr float COMM_ATTACK_REACH = 50.f;  // ... or is within our fitted range + this
static constexpr float COMM_ATTACK_SPOT = 0.9f;  // the firing spot, x our fitted range from the target
static constexpr float COMM_ATTACK_STEP = 200.f;  // walk samples of the cover test this far apart
static constexpr int COMM_ATTACK_SAMPLES = 6;  // at most, the firing spot included
static constexpr int COMM_BAN_FRAMES = FRAMES_PER_SEC * 20;  // a target the task rejected or found no route to
static constexpr int COMM_BAN_LONG_FRAMES = FRAMES_PER_SEC * 60;  // a target that ended an attack by leash or time
static constexpr int COMM_GHOST_FRAMES = FRAMES_PER_SEC * 60;  // a known building out of radar is a target this long
static constexpr float COMM_SHIELD_RADIUS = 150.f;  // an enemy shield this wide covers others (a personal one doesn't)
static constexpr int IDLE_EVENT_LAG = 20;  // frames: an engine idle event this soon after a new job may be the old job's

CBuilderManager::CBuilderManager(CCircuitAI* circuit)
		: IUnitModule(circuit)
		, buildTasksCount(0)
		, buildPower(.0f)
		, workerCost(.0f)
		, buildIterator(0)
		, prioRepairRange(0.f)
		, prioRepairShare(0.f)
		, isPrioRepairSafe(false)
		, isPrioRepairSafeStatic(false)
		, isPrioRepairSafeHeld(true)
		, isRepairHitBuilder(false)
		, isRepairHitTarget(false)
		, repairHitCooldown(0)
		, prioRepairLeash(0.f)
		, prioRepairCooldown(0)
		, repairFleeShare(0.f)
		, repairChaseFrames(0)
		, repairChaseClose(0.f)
		, escort({0.f, 0.f, 0.f, 0.f, 0.f, false, static_cast<int>(IBuilderTask::Priority::HIGH)})
		, isJobChain(false)
{
	commDangerFrame = -1;
	commCoverFrame = -1;
	commThrMod = 1.f;
	isCommHide = false;
	isCommHideAir = false;
	circuit->GetScheduler()->RunOnInit(std::make_shared<CGameTask>(&CBuilderManager::Init, this));

	/*
	 * worker handlers
	 */
	auto workerCreatedHandler = [this](CCircuitUnit* unit, CCircuitUnit* builder) {
		if (unit->GetTask() == nullptr) {
			unit->SetManager(this);
			nilTask->AssignTo(unit);
			this->circuit->AddActionUnit(unit);
			if (isJobChain) {
				StartCostMap(unit);  // its first job is ready when it leaves the factory
			}
		}
	};
	auto workerFinishedHandler = [this](CCircuitUnit* unit) {
		if (unit->GetTask() == nullptr) {
			unit->SetManager(this);
			this->circuit->AddActionUnit(unit);
		}
		idleTask->AssignTo(unit);

		++buildAreas[unit->GetArea()][unit->GetCircuitDef()];

		AddBuildPower(unit);
		workers.insert(unit);
		AddComm(unit);
		if (!unit->GetCircuitDef()->IsRoleComm()) {
			workerCost += unit->GetCircuitDef()->GetCostM();
		}

		AddBuildList(unit);

		CMilitaryManager* militaryMgr = this->circuit->GetMilitaryManager();
		// Flying builders get no slot: ground guards can't follow them, and they dodge danger by flying
		// "guarded" attribute gives any builder a slot, whatever max_workers says
		CCircuitDef* cdef = unit->GetCircuitDef();
		const bool isEarly = (workers.size() < militaryMgr->GetGuardCfg().maxWorkers) && !cdef->IsAttacker();
		if ((isEarly || cdef->IsAttrGuarded()) && !cdef->IsAbleToFly()) {
			militaryMgr->AddGuardTask(unit);
		}

		if (isJobChain) {  // its first job now, not on the idle pass
			StartCostMap(unit);
			AssignNext(unit);
		}
	};
	auto workerIdleHandler = [this](CCircuitUnit* unit) {
		// FIXME: Avoid instant task reassignment, its only valid on build order fail.
		//        Can cause idle builder, but Watchdog should catch it eventually.
		//        Unfortunately can't use EVENT_COMMAND_FINISHED because there is no unique commandId like unitId
		const int frame = this->circuit->GetLastFrame();
		if (frame <= unit->GetTaskFrame()/* + FRAMES_PER_SEC*/) {
			return;
		}
		// economy.builder_jobs.chain: the next job's orders go out as the last job ends, and the engine's idle event
		// for that job can come after them. A builder with orders isn't idle; one without, its order failed
		if (isJobChain && (frame < unit->GetTaskFrame() + IDLE_EVENT_LAG)) {
			auto commands = unit->GetUnit()->GetCurrentCommands();
			const bool isBusy = !commands.empty();
			utils::free_clear(commands);
			if (isBusy) {
				return;
			}
		}
		unit->GetTask()->OnUnitIdle(unit);
	};
	auto workerDamagedHandler = [this](CCircuitUnit* unit, CEnemyInfo* attacker) {
		this->circuit->GetMilitaryManager()->GetProtect()->OnCommDamaged(unit, attacker);  // quota.protect: our commanders only
		unit->GetTask()->OnUnitDamaged(unit, attacker);
	};
	auto workerDestroyedHandler = [this](CCircuitUnit* unit, CEnemyInfo* attacker) {
		comms.erase(unit);
		IUnitTask* task = unit->GetTask();
		task->OnUnitDestroyed(unit, attacker);  // can change task
		unit->GetTask()->RemoveAssignee(unit);  // Remove unit from IdleTask
		costQueries.erase(unit);  // a nanoframe's too (workerCreatedHandler)
		openingStats.erase(unit->GetId());
		mexBoard->OnBuilderDestroyed(unit);

		if (task->GetType() == IUnitTask::Type::NIL) {
			return;
		}
		--buildAreas[unit->GetArea()][unit->GetCircuitDef()];

		DelBuildPower(unit);
		workers.erase(unit);
		if (!unit->GetCircuitDef()->IsRoleComm()) {
			workerCost = std::max(workerCost - unit->GetCircuitDef()->GetCostM(), .0f);
			builderLossFrames.push_back(this->circuit->GetLastFrame());
			++buildersLost;
		}

		RemoveBuildList(unit);

		this->circuit->GetMilitaryManager()->DelGuardTask(unit);
	};

	/*
	 * building handlers
	 */
	auto buildingDamagedHandler = [this](CCircuitUnit* unit, CEnemyInfo* attacker) {
		const bool isPrio = unit->GetCircuitDef()->IsAttrPrioRepair()
				&& (unit->GetHealthPercent() < 0.9f) && !unit->GetUnit()->IsBeingBuilt();
		EnqueueRepair(isPrio ? IBuilderTask::Priority::NOW : IBuilderTask::Priority::HIGH, unit);
	};
	auto buildingDestroyedHandler = [this](CCircuitUnit* unit, CEnemyInfo* attacker) {
		int frame = this->circuit->GetLastFrame();
		int facing = unit->GetUnit()->GetBuildingFacing();
		this->circuit->GetTerrainManager()->DelBlocker(unit->GetCircuitDef(), unit->GetPos(frame), facing);
	};

	/*
	 * heavy handlers
	 */
//	auto heavyCreatedHandler = [this](CCircuitUnit* unit, CCircuitUnit* builder) {
//		CEconomyManager* economyMgr = this->circuit->GetEconomyManager();
//		if (economyMgr->GetAvgMetalIncome() * economyMgr->GetEcoFactor() > 32.0f) {
//			TRY_UNIT(this->circuit, unit,
//				unit->CmdPriority(2);
//			)
////			EnqueueRepair(IBuilderTask::Priority::LOW, unit);
//		}
//	};

	const Json::Value& root = circuit->GetSetupManager()->GetConfig();
	const Json::Value& retreat = root["retreat"]["builder"];
	const float builderRet = retreat.get((unsigned)0, 0.8f).asFloat();
	const float retMod = retreat.get((unsigned)1, 1.0f).asFloat();
	const Json::Value& pull = root["retreat"]["repair_pull"];
	prioRepairRange = pull.get((unsigned)0, 0.f).asFloat();
	prioRepairShare = pull.get((unsigned)1, 0.34f).asFloat();
	isPrioRepairSafe = root["retreat"].get("repair_safe", false).asBool();
	isPrioRepairSafeStatic = root["retreat"].get("repair_safe_static", false).asBool();
	isPrioRepairSafeHeld = root["retreat"].get("repair_safe_held", true).asBool();
	const Json::Value& hitExit = root["retreat"]["repair_hit_exit"];
	isRepairHitBuilder = hitExit.get((unsigned)0, false).asBool();
	isRepairHitTarget = hitExit.get((unsigned)1, false).asBool();
	repairHitCooldown = hitExit.get((unsigned)2, 5.f).asFloat() * FRAMES_PER_SEC;
	const Json::Value& leash = root["retreat"]["repair_leash"];
	prioRepairLeash = leash.get((unsigned)0, 0.f).asFloat();
	prioRepairCooldown = leash.get((unsigned)1, 20.f).asFloat() * FRAMES_PER_SEC;
	const Json::Value& flee = root["retreat"]["repair_flee"];
	repairFleeShare = flee.get((unsigned)0, 0.f).asFloat();
	const Json::Value& chase = root["retreat"]["repair_chase"];
	repairChaseFrames = chase.get((unsigned)0, 0.f).asFloat() * FRAMES_PER_SEC;
	repairChaseClose = chase.get((unsigned)1, 64.f).asFloat();
	commThrMod = root["quota"]["thr_mod"].get("comm", 1.f).asFloat();
	const Json::Value& bflee = root["retreat"]["builder_flee"];
	builderFlee.margin = bflee.get((unsigned)0, -1.f).asFloat();
	builderFlee.allyThreat = bflee.get((unsigned)1, 0.f).asFloat();
	builderFlee.allyRadius = std::max(bflee.get((unsigned)2, 500.f).asFloat(), 0.f);
	isFleeLog = root["retreat"].get("flee_log", false).asBool();
	const Json::Value& escortCfg = root["escort"];
	escort.minPower = escortCfg.get("min_power", 0.f).asFloat();
	escort.share = escortCfg.get("share", 0.2f).asFloat();
	escort.behind = escortCfg.get("behind", 150.f).asFloat();
	escort.follow = escortCfg.get("follow", 600.f).asFloat();
	escort.range = escortCfg.get("range", 600.f).asFloat();
	escort.isComm = escortCfg.get("comm", false).asBool();
	{
		const std::string takeFrom = escortCfg.get("take_from", "high").asString();
		escort.maxPriority = (takeFrom == "idle") ? -1
				: (takeFrom == "low") ? static_cast<int>(IBuilderTask::Priority::LOW)
				: (takeFrom == "normal") ? static_cast<int>(IBuilderTask::Priority::NORMAL)
				: static_cast<int>(IBuilderTask::Priority::HIGH);
		if ((takeFrom != "idle") && (takeFrom != "low") && (takeFrom != "normal") && (takeFrom != "high")) {
			circuit->LOG("CONFIG escort.take_from: unknown value '%s', using 'high'", takeFrom.c_str());
		}
	}

	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	for (CCircuitDef& cdef : circuit->GetCircuitDefs()) {
		CCircuitDef::Id unitDefId = cdef.GetId();
		if (cdef.IsMobile()) {
			if (cdef.GetDef()->IsBuilder() && cdef.IsBuilder()) {
				createdHandler[unitDefId]   = workerCreatedHandler;
				finishedHandler[unitDefId]  = workerFinishedHandler;
				idleHandler[unitDefId]      = workerIdleHandler;
				damagedHandler[unitDefId]   = workerDamagedHandler;
				destroyedHandler[unitDefId] = workerDestroyedHandler;

				int mtId = terrainMgr->GetMobileTypeId(unitDefId);
				if (mtId >= 0) {  // not air
					workerMobileTypes.insert(mtId);
				}
				workerDefs.insert(&cdef);

				if (cdef.GetRetreat() < 0.f) {
					cdef.SetRetreat(builderRet);
				} else {
					cdef.SetRetreat(cdef.GetRetreat() * retMod);
				}
				cdef.SetRetreatShield(circuit->GetSetupManager()->GetRetreatShield(cdef.GetRetreatShield()));
//			} else if (cdef->GetCostM() > 999.0f) {
//				createdHandler[unitDefId] = heavyCreatedHandler;
			}
		} else {
			damagedHandler[unitDefId]   = buildingDamagedHandler;
			destroyedHandler[unitDefId] = buildingDestroyedHandler;
		}
	}

	/*
	 * staticmex handlers;
	 */
	CCircuitDef::Id unitDefId = circuit->GetEconomyManager()->GetMexDef()->GetId();
	destroyedHandler[unitDefId] = [this](CCircuitUnit* unit, CEnemyInfo* attacker) {
		const AIFloat3& pos = unit->GetPos(this->circuit->GetLastFrame());
		CCircuitDef* mexDef = unit->GetCircuitDef();
		const int facing = unit->GetUnit()->GetBuildingFacing();
		this->circuit->GetTerrainManager()->DelBlocker(mexDef, pos, facing);
		int index = this->circuit->GetMetalManager()->FindNearestSpot(pos);
		if (index < 0) {
			return;
		}
		this->circuit->GetMetalManager()->SetOpenSpot(index, true);
		this->circuit->GetEconomyManager()->SetOpenSpot(index, true);
		if (unit->GetUnit()->IsBeingBuilt()) {
			return;
		}
		++mexesLost;
		if (rebuildPullSec > 0.f) {  // economy.mex_rebuild
			// Each loss there doubles the safe time it waits for, so a contested spot isn't fed constructor after
			// constructor; after REBUILD_DOUBLINGS doublings the count starts again (old losses forgotten)
			const int losses = ++rebuildLosses[index];
			if (!IsRebuildSpot(index)) {
				rebuilds.push_back({index, -1, rebuildSafeFrames << ((losses - 1) % (REBUILD_DOUBLINGS + 1)), {}});
			}
			return;
		}
		// Check mex position in 20 seconds. While the mex board is on the spot is just open again: it places it
		this->circuit->GetScheduler()->RunTaskAfter(std::make_shared<CGameTask>([this, mexDef, pos, index]() {
			if (!mexBoard->IsActive() && this->circuit->GetEconomyManager()->IsAllyOpenSpot(index) &&
				this->circuit->GetBuilderManager()->IsBuilderInArea(mexDef, pos) &&
				this->circuit->GetTerrainManager()->CanBeBuiltAtSafe(mexDef, pos))  // hostile environment
			{
				EnqueueTask(IBuilderTask::Priority::HIGH, mexDef, pos, IBuilderTask::BuildType::MEX)->SetBuildPos(pos);
				this->circuit->GetEconomyManager()->SetOpenSpot(index, false);
			}
		}), FRAMES_PER_SEC * 20);
	};

	ReadConfig();
	mexBoard = new CMexBoard(circuit);

	buildTasks.resize(static_cast<IBuilderTask::BT>(IBuilderTask::BuildType::_SIZE_));

	for (auto mtId : workerMobileTypes) {
		for (auto& area : terrainMgr->GetMobileTypeById(mtId)->area) {
			buildAreas[&area] = std::map<CCircuitDef*, int>();
		}
	}
	buildAreas[nullptr] = std::map<CCircuitDef*, int>();  // air
}

CBuilderManager::~CBuilderManager()
{
	for (IUnitTask* task : buildUpdates) {
		task->ClearRelease();
	}
	delete mexBoard;
	for (auto& kv1 : buildChains) {
		for (auto& kv2 : kv1.second) {
			delete kv2.second;
		}
	}
}

void CBuilderManager::ReadConfig()
{
	const Json::Value& root = circuit->GetSetupManager()->GetConfig();
	const std::string& cfgName = circuit->GetSetupManager()->GetConfigName();

	terraDef = circuit->GetCircuitDef(root["economy"].get("terra", "").asCString());
	if (terraDef == nullptr) {
		terraDef = circuit->GetEconomyManager()->GetDefaultDef();
	}

	// Builder job choice: travel cost / weight, lowest wins; travel caps in seconds per priority; switch shares
	const Json::Value& jobs = root["economy"]["builder_jobs"];
	const char* prioNames[] = {"low", "normal", "high"};
	const float defWeight[] = {1.f, 2.f, 4.f};
	const float defTravel[] = {10.f, 20.f, 30.f};
	for (int i = 0; i < 3; ++i) {
		jobRanks[i].invWeight = 1.f / std::max(jobs["weight"].get(prioNames[i], defWeight[i]).asFloat(), 0.01f);
		const float travel = jobs["travel"].get(prioNames[i], defTravel[i]).asFloat();
		jobRanks[i].travelSec = (travel > 0.f) ? travel : std::numeric_limits<float>::max();  // 0 = no cap
	}
	jobRanks[3] = {1.f / 10000.f, std::numeric_limits<float>::max()};  // NOW: wins at any distance, as before
	jobSwitch = utils::clamp(jobs.get("switch", 0.5f).asFloat(), 0.f, 1.f);
	jobSwitchForward = utils::clamp(jobs.get("switch_forward", 0.8f).asFloat(), 0.f, 1.f);
	jobSwitchOther = utils::clamp(jobs.get("switch_other", 0.5f).asFloat(), 0.f, 1.f);
	jobCommitSec = std::max(jobs.get("commit_sec", 4.f).asFloat(), 0.f);
	isJobChain = jobs.get("chain", true).asBool();
	bigAssistCost = std::max(jobs.get("big_assist", 1000.f).asFloat(), 0.f);
	bigAllyRange = std::max(jobs.get("big_assist_ally", 1500.f).asFloat(), 0.f);
	bigEnergyWeight = std::max(jobs.get("big_energy", 1.f).asFloat(), 1.f);  // 1 = off
	stallReleaseFrames = std::max(jobs.get("stall_release_sec", 2.f).asFloat(), 0.f) * FRAMES_PER_SEC;
	stallMexStore = utils::clamp(jobs.get("stall_mex_store", 0.f).asFloat(), 0.f, 1.f);  // 0 = off
	// mex_rebuild: {"safe_sec": 3, "pull_sec": 20}; missing = those; pull_sec 0 = off
	const Json::Value& rebuild = root["economy"]["mex_rebuild"];
	rebuildSafeFrames = std::max(rebuild.get("safe_sec", 3.f).asFloat(), 0.f) * FRAMES_PER_SEC;
	rebuildPullSec = std::max(rebuild.get("pull_sec", 20.f).asFloat(), 0.f);
	const Json::Value& opening = jobs["opening"];
	openingMexRank = {1.f / std::max(opening.get("mex_weight", 6.f).asFloat(), 0.01f), jobRanks[2].travelSec};
	openingReclaimMetal = opening.get("reclaim_metal", 100.f).asFloat();
	// energy_ratio: missing or < 0 = off (mex jobs drop to NORMAL on IsEnergyStalling, as outside the opening)
	openingEnergyRatio = opening.get("energy_ratio", -1.f).asFloat();
	openingCommEnergy = std::max(opening.get("comm_energy", 1.f).asFloat(), 0.01f);  // 1 = off
	openingPatrolFrames = std::max(opening.get("patrol_sec", 2.f).asFloat(), 1.f) * FRAMES_PER_SEC;
	nearMexRange = std::max(jobs.get("near_mex", 0.f).asFloat(), 0.f);
	nearMexRank = {1.f / 1000.f, jobRanks[2].travelSec};  // NOW's weight is 10000; HIGH's travel cap

	const Json::Value& rest = root["economy"]["restore"];
	restore.range = rest.get("range", 0.f).asFloat();
	restore.depth = std::max(rest.get("depth", 24.f).asFloat(), 1.f);
	restore.share = utils::clamp(rest.get("share", 0.12f).asFloat(), 0.01f, 1.f);
	restore.maxTasks = std::max(rest.get("jobs", 2).asInt(), 1);
	restore.maxBuilders = std::max(rest.get("builders", 2).asInt(), 1);
	restore.maxTries = std::max(rest.get("tries", 3).asInt(), 1);
	restore.cooldown = std::max(rest.get("cooldown", 30.f).asFloat(), 1.f) * FRAMES_PER_SEC;
	{
		const std::string prio = rest.get("priority", "high").asString();
		restore.priority = (prio == "low") ? IBuilderTask::Priority::LOW
				: (prio == "normal") ? IBuilderTask::Priority::NORMAL
				: IBuilderTask::Priority::HIGH;
		if ((prio != "low") && (prio != "normal") && (prio != "high")) {
			circuit->LOG("CONFIG economy.restore.priority: unknown value '%s', using 'high'", prio.c_str());
		}
	}
	restore.cover = std::max(rest.get("cover", 2.f).asFloat(), 0.f);
	restore.coverRadius = std::max(rest.get("cover_radius", 500.f).asFloat(), 0.f);
	restore.grace = std::max(rest.get("grace", 2.f).asFloat(), 0.f) * FRAMES_PER_SEC;
	restore.logInterval = std::max(rest.get("log", 0.f).asFloat(), 0.f) * FRAMES_PER_SEC;

	const Json::Value& cond = root["porcupine"]["superweapon"]["condition"];
	super.minIncome = cond.get((unsigned)0, 50.f).asFloat();
	super.maxTime = cond.get((unsigned)1, 300.f).asFloat();
	Json::Value firstDefault;
	firstDefault["energyfusion"] = 2;
	firstDefault["energysingu"] = 1;
	const Json::Value first = root["porcupine"]["superweapon"].get("energy_first", firstDefault);
	for (const std::string& name : first.isObject() ? first.getMemberNames() : Json::Value::Members()) {
		CCircuitDef* cdef = circuit->GetCircuitDef(name.c_str());
		if (cdef == nullptr) {
			circuit->LOG("CONFIG %s: superweapon.energy_first has unknown UnitDef '%s'", cfgName.c_str(), name.c_str());
		} else {
			super.energyFirst.emplace_back(cdef, std::max(first[name].asInt(), 0));
		}
	}

	IBuilderTask::BuildName& buildNames = IBuilderTask::GetBuildNames();
	const Json::Value& build = root["build_chain"];
	for (const std::string& catName : build.getMemberNames()) {
		auto it = buildNames.find(catName);
		if (it == buildNames.end()) {
			circuit->LOG("CONFIG %s: has unknown category '%s'", cfgName.c_str(), catName.c_str());
			continue;
		}

		std::unordered_map<CCircuitDef*, SBuildChain*>& defMap = buildChains[static_cast<IBuilderTask::BT>(it->second)];
		const Json::Value& catChain = build[catName];
		for (const std::string& defName : catChain.getMemberNames()) {
			CCircuitDef* cdef = circuit->GetCircuitDef(defName.c_str());
			if (cdef == nullptr) {
				circuit->LOG("CONFIG %s: has unknown UnitDef '%s'", cfgName.c_str(), defName.c_str());
				continue;
			}

			SBuildChain bc;
			const Json::Value& buildQueue = catChain[defName];
			bc.isPylon = buildQueue.get("pylon", false).asBool();
			bc.isPorc = buildQueue.get("porc", false).asBool();
			bc.isTerra = buildQueue.get("terra", false).asBool();

			const Json::Value& engy = buildQueue["energy"];
			bc.energy = engy.get(unsigned(0), -1.f).asFloat();
			bc.isMexEngy = engy[1].isString();

			const Json::Value& hub = buildQueue["hub"];
			bc.hub.reserve(hub.size());
			for (const Json::Value& que : hub) {
				std::vector<SBuildInfo> queue;
				queue.reserve(que.size());
				for (const Json::Value& part : que) {
					SBuildInfo bi;

					const std::string& partName = part.get("unit", "").asString();
					bi.cdef = circuit->GetCircuitDef(partName.c_str());
					if (bi.cdef == nullptr) {
						circuit->LOG("CONFIG %s: has unknown UnitDef '%s'", cfgName.c_str(), partName.c_str());
						continue;
					}

					const std::string& cat = part.get("category", "").asString();
					auto it = buildNames.find(cat);
					if (it == buildNames.end()) {
						circuit->LOG("CONFIG %s: has unknown category '%s'", cfgName.c_str(), cat.c_str());
						continue;
					}
					bi.buildType = it->second;

					UnitDef* unitDef = cdef->GetDef();
					bi.offset = ZeroVector;
					bi.direction = SBuildInfo::Direction::NONE;
					const Json::Value& off = part["offset"];
					if (off.isArray()) {
						bi.offset = AIFloat3(off.get((unsigned)0, 0.f).asFloat(), 0.f, off.get((unsigned)1, 0.f).asFloat());
						if (bi.offset.x < -1e-3f) {
							bi.offset.x -= unitDef->GetXSize() * SQUARE_SIZE / 2;
						} else if (bi.offset.x > 1e-3f) {
							bi.offset.x += unitDef->GetXSize() * SQUARE_SIZE / 2;
						}
						if (bi.offset.z < -1e-3f) {
							bi.offset.z -= unitDef->GetZSize() * SQUARE_SIZE / 2;
						} else if (bi.offset.z > 1e-3f) {
							bi.offset.z += unitDef->GetZSize() * SQUARE_SIZE / 2;
						}
					} else if (off.isObject() && !off.empty()) {
						float delta = 0.f;
						SBuildInfo::DirName& dirNames = SBuildInfo::GetDirNames();
						std::string dir = off.getMemberNames().front();
						auto it = dirNames.find(dir);
						if (it != dirNames.end()) {
							bi.direction = it->second;
							delta = off[dir].asFloat();
						}
						switch (bi.direction) {
							case DIRECTION(LEFT): {
								bi.offset.x = delta + unitDef->GetXSize() * SQUARE_SIZE / 2;
							} break;
							case DIRECTION(RIGHT): {
								bi.offset.x = -(delta + unitDef->GetXSize() * SQUARE_SIZE / 2);
							} break;
							case DIRECTION(FRONT): {
								bi.offset.z = delta + unitDef->GetZSize() * SQUARE_SIZE / 2;
							} break;
							case DIRECTION(BACK): {
								bi.offset.z = -(delta + unitDef->GetZSize() * SQUARE_SIZE / 2);
							} break;
							default: break;
						}
					}

					bi.condition = SBuildInfo::Condition::ALWAYS;
					const std::string& cond = part.get("condition", "").asString();
					if (!cond.empty()) {
						SBuildInfo::CondName& condNames = SBuildInfo::GetCondNames();
						auto it = condNames.find(cond);
						if (it != condNames.end()) {
							bi.condition = it->second;
						}
					}
					bi.isUpgrade = part.get("upgrade", false).asBool();

					queue.push_back(bi);
				}
				bc.hub.push_back(queue);
			}

			defMap[cdef] = new SBuildChain(bc);
		}
	}
}

void CBuilderManager::Init()
{
	CSetupManager::StartFunc subinit = [this](const AIFloat3& pos) {
		CScheduler* scheduler = circuit->GetScheduler().get();
		const int interval = 8;
		const int offset = circuit->GetSkirmishAIId() % interval;
		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CBuilderManager::UpdateIdle, this), interval, offset + 0);
		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CBuilderManager::UpdateBuild, this), 1/*interval*/, offset + 1);

		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CBuilderManager::Watchdog, this),
								FRAMES_PER_SEC * 60,
								circuit->GetSkirmishAIId() * WATCHDOG_COUNT + 10);
		if (bigAssistCost > 0.f) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CBuilderManager::UpdateBigFrames, this),
									FRAMES_PER_SEC * 3, offset + 4);
		}
		if (escort.minPower > 0.f) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CBuilderManager::UpdateEscort, this),
									FRAMES_PER_SEC * 5, offset + 3);
		}
		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CBuilderManager::UpdateCommFlee, this),
								COMM_FLEE_INTERVAL, offset + 5);
		if (restore.range > 0.f) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CBuilderManager::UpdateRestore, this),
									SRestore::INTERVAL, offset + 6);
		}
		// turret.*: always scheduled, as choke_overlay set may switch a caller on
		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CBuilderManager::UpdateTurrets, this),
								FRAMES_PER_SEC, offset + 7);
		scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CBuilderManager::UpdateOpeningLog, this),
								FRAMES_PER_SEC, offset + 2);
		if (rebuildPullSec > 0.f) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CBuilderManager::UpdateRebuilds, this),
									FRAMES_PER_SEC, offset + 3);
		}
		if (stallReleaseFrames > 0) {
			scheduler->RunTaskEvery(std::make_shared<CGameTask>(&CBuilderManager::UpdateStallRelease, this),
									stallReleaseFrames, offset + 5);
		}
	};

	circuit->GetSetupManager()->ExecOnFindStart(subinit);
}

void CBuilderManager::Release()
{
	// NOTE: Release expected to be called on CCircuit::Release.
	//       It doesn't stop scheduled GameTasks for that reason.
	for (IUnitTask* task : buildUpdates) {
		// Not a task already stopped: it waits here for the update pass to delete it, and stopping it again reads what it
		// pointed to, which can be gone by now (a repair job's target unit, deleted once it died)
		if (!task->IsDead()) {
			AbortTask(task);
		}
		// NOTE: Do not delete task as other AbortTask may ask for it
	}
	for (IUnitTask* task : buildUpdates) {
		// Every task is stopped by now. A unit can still point at one that was already stopped above (it joined after the
		// stop); it is moved to the idle task before the delete, so a later manager's Release that reads its task (a
		// repair job's Cancel reads its target's) finds a live one
		ReleaseDeadTask(task);
	}
	buildUpdates.clear();
	arrivals.clear();
}

int CBuilderManager::UnitCreated(CCircuitUnit* unit, CCircuitUnit* builder)
{
	auto search = createdHandler.find(unit->GetCircuitDef()->GetId());
	if (search != createdHandler.end()) {
		search->second(unit, builder);
	}

	if (builder == nullptr) {
		CTerrainManager* terrainMgr = circuit->GetTerrainManager();
		if (!unit->GetCircuitDef()->IsMobile() && !terrainMgr->ResignAllyBuilding(unit)) {
			// enemy unit captured
			const AIFloat3& pos = unit->GetPos(circuit->GetLastFrame());
			terrainMgr->AddBlocker(unit->GetCircuitDef(), pos, unit->GetUnit()->GetBuildingFacing());
		}
		return 0; //signaling: OK
	}

	IUnitTask* task = builder->GetTask();
	if ((task == nullptr) || task->GetType() != IUnitTask::Type::BUILDER) {
		if (unit->GetUnit()->IsBeingBuilt() && IsBigDef(unit->GetCircuitDef())) {
			LinkSiteJob(unit);  // its builder left the job as it started it (idle, a retreat, a fight)
		}
		return 0; //signaling: OK
	}

	IBuilderTask* taskB = static_cast<IBuilderTask*>(task);
	if (unit->GetUnit()->IsBeingBuilt()) {
		// NOTE: Try to cope with wrong event order, when different units created within same task.
		//       Real example: unit starts building, but hlt kills structure right away. UnitDestroyed invoked and new task assigned to unit.
		//       But for some engine-bugged reason unit is not idle and retries same building. UnitCreated invoked for new task with wrong target.
		//       Next workaround unfortunately doesn't mark bugged building on blocking map.
		if ((taskB->GetTarget() == nullptr) && (taskB->GetBuildDef() != nullptr) &&
			(*taskB->GetBuildDef() == *unit->GetCircuitDef()) && taskB->IsEqualBuildPos(unit))
		{
			// FIXME: DEBUG
//			AIFloat3 bp = taskB->GetBuildPos();
//			circuit->GetDrawer()->AddPoint(bp, "bp");
//			circuit->LOG("bp = %f, %f", bp.x, bp.z);
//			AIFloat3 up = unit->GetPos(circuit->GetLastFrame());
//			circuit->GetDrawer()->AddPoint(up, "up");
//			circuit->LOG("up = %f, %f", up.x, up.z);
			// FIXME: DEBUG
			taskB->UpdateTarget(unit);
			unfinishedUnits[unit] = taskB;
		} else if (IsBigDef(unit->GetCircuitDef())) {
			LinkSiteJob(unit);  // its builder was taken off the job as it started it: not reclaimed
		} else {
			// reclaim lost unit
			AssignTask(builder, EnqueueReclaim(IBuilderTask::Priority::HIGH, unit));
		}
	} else {
		DoneTask(taskB);
	}

	return 0; //signaling: OK
}

int CBuilderManager::UnitFinished(CCircuitUnit* unit)
{
	auto iter = unfinishedUnits.find(unit);
	if (iter != unfinishedUnits.end()) {
		DoneTask(iter->second);
	}
	auto itre = repairedUnits.find(unit->GetId());
	if (itre != repairedUnits.end()) {
		DoneTask(itre->second);
	}
	auto itcl = reclaimedUnits.find(unit);
	if (itcl != reclaimedUnits.end()) {
		AbortTask(itcl->second);
	}

	auto search = finishedHandler.find(unit->GetCircuitDef()->GetId());
	if (search != finishedHandler.end()) {
		search->second(unit);
	}

	return 0; //signaling: OK
}

int CBuilderManager::UnitIdle(CCircuitUnit* unit)
{
	auto search = idleHandler.find(unit->GetCircuitDef()->GetId());
	if (search != idleHandler.end()) {
		search->second(unit);
	}

	return 0; //signaling: OK
}

int CBuilderManager::UnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker)
{
	auto search = damagedHandler.find(unit->GetCircuitDef()->GetId());
	if (search != damagedHandler.end()) {
		search->second(unit, attacker);
	}

	return 0; //signaling: OK
}

int CBuilderManager::UnitDestroyed(CCircuitUnit* unit, CEnemyInfo* attacker)
{
	auto iter = unfinishedUnits.find(unit);
	if (iter != unfinishedUnits.end()) {
		AbortTask(iter->second);
	}
	auto itre = repairedUnits.find(unit->GetId());
	if (itre != repairedUnits.end()) {
		AbortTask(itre->second);
	}
	auto itcl = reclaimedUnits.find(unit);
	if (itcl != reclaimedUnits.end()) {
		DoneTask(itcl->second);
	}

	auto search = destroyedHandler.find(unit->GetCircuitDef()->GetId());
	if (search != destroyedHandler.end()) {
		search->second(unit, attacker);
	}

	return 0; //signaling: OK
}

void CBuilderManager::AddBuildPower(CCircuitUnit* unit)
{
	buildPower += unit->GetBuildSpeed();
	circuit->GetMilitaryManager()->AddResponse(unit);
}

void CBuilderManager::DelBuildPower(CCircuitUnit* unit)
{
	buildPower -= unit->GetBuildSpeed();
	circuit->GetMilitaryManager()->DelResponse(unit);
}

const std::set<IBuilderTask*>& CBuilderManager::GetTasks(IBuilderTask::BuildType type) const
{
	assert(type < IBuilderTask::BuildType::_SIZE_);
	return buildTasks[static_cast<IBuilderTask::BT>(type)];
}

void CBuilderManager::ForEachQueuedTower(const std::function<void (IBuilderTask*)>& fn) const
{
	for (const std::set<IBuilderTask*>& tasks : buildTasks) {
		for (IBuilderTask* task : tasks) {
			for (IBuilderTask* t = task; t != nullptr; t = t->GetNextTask()) {
				const CCircuitDef* cdef = t->GetBuildDef();
				if ((t->GetTarget() == nullptr) && (cdef != nullptr) && !cdef->IsMobile() && cdef->IsAttacker()) {
					fn(t);
				}
			}
		}
	}
}

IBuilderTask* CBuilderManager::GetFrameJob(CCircuitUnit* unit) const
{
	auto it = unfinishedUnits.find(unit);
	if (it != unfinishedUnits.end()) {
		return it->second;
	}
	auto itr = repairedUnits.find(unit->GetId());
	return (itr != repairedUnits.end()) ? itr->second : nullptr;
}

bool CBuilderManager::IsInQueue(const IBuilderTask* task) const
{
	if ((task->GetType() != IUnitTask::Type::BUILDER) || (task->GetBuildType() >= IBuilderTask::BuildType::_SIZE_)) {
		return false;
	}
	const std::set<IBuilderTask*>& tasks = buildTasks[static_cast<IBuilderTask::BT>(task->GetBuildType())];
	return tasks.find(const_cast<IBuilderTask*>(task)) != tasks.end();
}

void CBuilderManager::ActivateTask(IBuilderTask* task)
{
	if (task->IsDead()) {
		// A chained job (a radar's guard tower, a porc or hub chain's next tower) that was stopped while it waited: one
		// that a builder joined before its turn (it is listed by ForEachQueuedTower). It never goes into buildTasks,
		// where the update pass below would leave a deleted pointer for the next job pick (MakeBuilderTask); it goes
		// only into buildUpdates, which deletes it
		circuit->LOG("BUILDER stopped chain job not activated: type %i, %s at (%.0f, %.0f)",
				static_cast<int>(task->GetBuildType()),
				(task->GetBuildDef() != nullptr) ? task->GetBuildDef()->GetDef()->GetName() : "-",
				task->GetPosition().x, task->GetPosition().z);
		buildUpdates.push_back(task);
		return;
	}
	if ((task->GetType() == IUnitTask::Type::BUILDER) && (task->GetBuildType() < IBuilderTask::BuildType::_SIZE_)) {
		buildTasks[static_cast<IBuilderTask::BT>(task->GetBuildType())].insert(task);
		task->SetQueued(true);
		buildTasksCount++;
		NoteRadarJob(task, true);
	}
	buildUpdates.push_back(task);
	task->Activate();
}

void CBuilderManager::NoteRadarJob(const IBuilderTask* task, bool isStart)
{
	// choke.radar.enable: an active radar job's view counts as covered, so no radar goes up beside it
	if (task->GetBuildType() != IBuilderTask::BuildType::RADAR) {
		return;
	}
	CCircuitAI* authority = (circuit->GetChokeMap() != nullptr) ? circuit->GetChokeMap()->GetAuthority() : nullptr;
	if ((authority == nullptr) || (authority->GetMilitaryManager() == nullptr)) {
		return;
	}
	CSensorPlanner* planner = authority->GetMilitaryManager()->GetSensorPlanner();
	if (isStart) {
		planner->NotePending(task);
	} else {
		planner->EndPending(task);
	}
}

IBuilderTask* CBuilderManager::EnqueueTask(IBuilderTask::Priority priority,
										   CCircuitDef* buildDef,
										   const AIFloat3& position,
										   IBuilderTask::BuildType type,
										   float cost,
										   float shake,
										   bool isActive,
										   int timeout)
{
	return AddTask(priority, buildDef, position, type, cost, shake, isActive, timeout);
}

IBuilderTask* CBuilderManager::EnqueueTask(IBuilderTask::Priority priority,
										   CCircuitDef* buildDef,
										   const AIFloat3& position,
										   IBuilderTask::BuildType type,
										   float shake,
										   bool isActive,
										   int timeout)
{
	float cost = buildDef->GetCostM();
	return AddTask(priority, buildDef, position, type, cost, shake, isActive, timeout);
}

IBuilderTask* CBuilderManager::EnqueueFactory(IBuilderTask::Priority priority,
											  CCircuitDef* buildDef,
											  const AIFloat3& position,
											  float shake,
											  bool isPlop,
											  bool isActive,
											  int timeout)
{
	const float cost = isPlop ? 1.f : buildDef->GetCostM();
	IBuilderTask* task = new CBFactoryTask(this, priority, buildDef, position, cost, shake, isPlop, timeout);
	if (isActive) {
		buildTasks[static_cast<IBuilderTask::BT>(IBuilderTask::BuildType::FACTORY)].insert(task);
		task->SetQueued(true);
		buildTasksCount++;
		buildUpdates.push_back(task);
	} else {
		task->Deactivate();
	}
	return task;
}

IBuilderTask* CBuilderManager::EnqueueBigGun(IBuilderTask::Priority priority, CCircuitDef* buildDef, const AIFloat3& site)
{
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	const AIFloat3 spot = militaryMgr->GetSpotScorer()->FindGunSpot(buildDef, site, militaryMgr->GetGunSpotConfig());
	if (!utils::is_valid(spot)) {
		return EnqueueTask(priority, buildDef, site, IBuilderTask::BuildType::BIG_GUN);
	}
	IBuilderTask* task = EnqueueTask(priority, buildDef, spot, IBuilderTask::BuildType::BIG_GUN, buildDef->GetCostM(),
			0.f);
	// Its footprint goes on the blocking map now, as a turret picker job's: no other job takes the spot meanwhile
	task->SetFacing(UNIT_FACING_SOUTH);
	task->SetBuildPos(spot);
	return task;
}

IBuilderTask* CBuilderManager::EnqueuePylon(IBuilderTask::Priority priority,
											CCircuitDef* buildDef,
											const AIFloat3& position,
											IGridLink* link,
											float cost,
											bool isActive,
											int timeout)
{
	IBuilderTask* task = new CBPylonTask(this, priority, buildDef, position, link, cost, timeout);
	if (isActive) {
		buildTasks[static_cast<IBuilderTask::BT>(IBuilderTask::BuildType::PYLON)].insert(task);
		task->SetQueued(true);
		buildTasksCount++;
		buildUpdates.push_back(task);
	} else {
		task->Deactivate();
	}
	return task;
}

IBuilderTask* CBuilderManager::EnqueueRepair(IBuilderTask::Priority priority,
											 CCircuitUnit* target,
											 int timeout)
{
	if (target->IsDead()) {
		return nullptr;  // gone: kept in memory only while its own task lets go of it (CCircuitAI::UnregisterTeamUnit)
	}
	if (priority == IBuilderTask::Priority::NOW) {
		auto itl = leashUntil.find(target->GetId());
		if (itl != leashUntil.end()) {
			if (circuit->GetLastFrame() < itl->second) {
				// Unit drove off mid-repair recently: don't send another builder chasing it
				auto it = repairedUnits.find(target->GetId());
				return (it != repairedUnits.end()) ? it->second : nullptr;
			}
			leashUntil.erase(itl);
		}
		// Unit hit while builders work on it: they are in the fight too, call them off (retreat.repair_hit_exit)
		if (isRepairHitTarget && target->GetCircuitDef()->IsMobile()) {
			auto it = repairedUnits.find(target->GetId());
			if ((it != repairedUnits.end()) && (it->second->GetPriority() == IBuilderTask::Priority::NOW)
				&& !it->second->GetAssignees().empty())
			{
				OnPrioRepairLeash(target->GetId(), repairHitCooldown);
				AbortTask(it->second);
				return nullptr;
			}
		}
	}
	CBRepairTask* task;
	auto it = repairedUnits.find(target->GetId());
	if (it != repairedUnits.end()) {
		task = it->second;
		if (static_cast<int>(priority) > static_cast<int>(task->GetPriority())) {
			task->ChangePriority(priority);  // upgrade, e.g. HIGH left over from retreat
		}
	} else {
		task = new CBRepairTask(this, priority, target, timeout);
		buildTasks[static_cast<IBuilderTask::BT>(IBuilderTask::BuildType::REPAIR)].insert(task);
		buildTasksCount++;
		buildUpdates.push_back(task);
		repairedUnits[target->GetId()] = task;
	}
	if ((task->GetPriority() == IBuilderTask::Priority::NOW) && task->GetAssignees().empty()) {
		PullRepairer(task, target);
	}
	return task;
}

bool CBuilderManager::IsPrioRepairFull(const CCircuitUnit* unit) const
{
	// Builders on priority repair, not counting the asking unit (it would only switch jobs)
	unsigned prioCount = 0;
	for (CCircuitUnit* worker : workers) {
		IUnitTask* curTask = worker->GetTask();
		if ((worker != unit)
			&& (curTask->GetType() == IUnitTask::Type::BUILDER)
			&& (static_cast<IBuilderTask*>(curTask)->GetBuildType() == IBuilderTask::BuildType::REPAIR)
			&& (curTask->GetPriority() == IBuilderTask::Priority::NOW))
		{
			++prioCount;
		}
	}
	return prioCount + 1 > std::max(1.f, workers.size() * prioRepairShare);
}

void CBuilderManager::PullRepairer(IBuilderTask* task, CCircuitUnit* target)
{
	if (prioRepairRange <= 0.f) {
		return;
	}
	// Do not strip the whole economy in a big fight
	if (IsPrioRepairFull(nullptr)) {
		return;
	}

	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = target->GetPos(frame);
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	CCircuitUnit* bestWorker = nullptr;
	float minSqDist = SQUARE(prioRepairRange);
	for (CCircuitUnit* worker : workers) {
		IUnitTask* curTask = worker->GetTask();
		if ((worker == target) || !IsPullable(curTask) || !task->CanAssignTo(worker)
			|| ((curTask->GetType() == IUnitTask::Type::BUILDER)  // keep repairs stable
				&& (static_cast<IBuilderTask*>(curTask)->GetBuildType() == IBuilderTask::BuildType::REPAIR)))
		{
			continue;
		}
		const float sqDist = pos.SqDistance2D(worker->GetPos(frame));
		if ((sqDist < minSqDist) && terrainMgr->CanReachAt(worker, pos, worker->GetCircuitDef()->GetBuildDistance())
			&& !IsUnsafePrioRepair(task, worker, pos)
			&& !IsRepairTargetFleeing(task, worker, worker->GetPos(frame)))
		{
			// Other builders with the flee on (retreat.builder_flee): as their own job picks, not into a flee zone,
			// else each one pulled walks in and flees; and not off the defence they were cornered into
			const SCommState* state = worker->GetCircuitDef()->IsRoleComm() ? nullptr : GetCommState(worker);
			if (IsFinishingDefence(worker, state) || !IsCommJobSafe(state, pos, task)) {
				continue;
			}
			minSqDist = sqDist;
			bestWorker = worker;
		}
	}
	if (bestWorker != nullptr) {
		AssignTask(bestWorker, task);
	}
}

bool CBuilderManager::IsPullable(const IUnitTask* task)
{
	return (task->GetType() == IUnitTask::Type::IDLE)
		|| ((task->GetType() == IUnitTask::Type::BUILDER) && (task->GetPriority() != IBuilderTask::Priority::NOW));
}

void CBuilderManager::OnPrioRepairLeash(ICoreUnit::Id unitId, int cooldown)
{
	leashUntil[unitId] = circuit->GetLastFrame() + ((cooldown < 0) ? prioRepairCooldown : cooldown);
}

bool CBuilderManager::IsRepairTargetFleeing(const IBuilderTask* task, CCircuitUnit* builder, const AIFloat3& pos,
										   const AIFloat3* targetVel) const
{
	if ((repairFleeShare <= 0.f) || (task->GetBuildType() != IBuilderTask::BuildType::REPAIR)) {
		return false;
	}
	CCircuitUnit* target = task->GetTarget();
	if ((target == nullptr) || !target->GetCircuitDef()->IsMobile()
		|| (target->GetTask()->GetType() == IUnitTask::Type::RETREAT))  // heading home to be repaired
	{
		return false;
	}
	const AIFloat3& targetPos = target->GetPos(circuit->GetLastFrame());
	const float dx = targetPos.x - pos.x;
	const float dz = targetPos.z - pos.z;
	const float sqDist = dx * dx + dz * dz;
	const float range = builder->GetCircuitDef()->GetBuildDistance() + SQUARE_SIZE * 8;
	if (sqDist <= SQUARE(range)) {
		return false;  // in reach: repair works even while it moves
	}
	// Speed away from the builder vs target's own max speed
	const AIFloat3 vel = (targetVel != nullptr) ? *targetVel : target->GetUnit()->GetVel();  // elmos per frame
	const float awayDot = vel.x * dx + vel.z * dz;  // awaySpeed * dist
	if (awayDot <= 0.f) {
		return false;
	}
	const float minAway = repairFleeShare * target->GetCircuitDef()->GetSpeed() / FRAMES_PER_SEC;
	return SQUARE(awayDot) > SQUARE(minAway) * sqDist;
}

bool CBuilderManager::IsChaseStalled(SChaseCheck& chase, ICoreUnit::Id targetId, float gap, int frame) const
{
	if ((repairChaseFrames <= 0) || (gap <= 0.f)) {
		chase.Reset();
		return false;
	}
	if ((chase.targetId != targetId) || (chase.frame < 0) || (chase.gap - gap >= repairChaseClose)) {
		// new chase, or closing in: checkpoint
		chase.targetId = targetId;
		chase.gap = gap;
		chase.frame = frame;
		return false;
	}
	return frame - chase.frame >= repairChaseFrames;
}

static constexpr int ENGINE_CMD_REPAIR = 40;  // engine's CMD_REPAIR

bool CBuilderManager::IsEngineChaseStalled(CCircuitUnit* unit, SChaseCheck& chase) const
{
	if (repairChaseFrames <= 0) {
		return false;
	}
	// Repair the engine picks while patrolling: CMD_REPAIR <unitId> <x> <y> <z> <radius> at the queue front
	ICoreUnit::Id targetId = -1;
	auto commands = unit->GetUnit()->GetCurrentCommands();
	if (!commands.empty() && (commands.front()->GetId() == ENGINE_CMD_REPAIR)) {
		const std::vector<float> params = commands.front()->GetParams();
		if (params.size() == 5) {
			targetId = static_cast<ICoreUnit::Id>(params[0]);
		}
	}
	utils::free_clear(commands);
	CAllyUnit* target = (targetId != -1) ? circuit->GetFriendlyUnit(targetId) : nullptr;
	if ((target == nullptr) || !target->GetCircuitDef()->IsMobile()) {
		chase.Reset();
		return false;
	}
	const int frame = circuit->GetLastFrame();
	const float range = unit->GetCircuitDef()->GetBuildDistance() + SQUARE_SIZE * 8;
	const float gap = target->GetPos(frame).distance2D(unit->GetPos(frame)) - range;
	return IsChaseStalled(chase, targetId, gap, frame);
}

void CBuilderManager::OnRetreatEnd(CCircuitUnit* unit)
{
	auto it = repairedUnits.find(unit->GetId());
	if ((it == repairedUnits.end()) || (it->second->GetPriority() == IBuilderTask::Priority::NOW)) {
		return;  // priority repair stays, under the leash and flee checks
	}
	// Back on duty: builders would follow it to the front
	AbortTask(it->second);
}

bool CBuilderManager::IsRepairAssigned(ICoreUnit::Id unitId) const
{
	auto it = repairedUnits.find(unitId);
	return (it != repairedUnits.end()) && !it->second->GetAssignees().empty();
}

bool CBuilderManager::IsUnsafePrioRepair(const IBuilderTask* task, CCircuitUnit* unit, const AIFloat3& pos) const
{
	if (task->GetBuildType() != IBuilderTask::BuildType::REPAIR) {
		return false;
	}
	CCircuitUnit* target = task->GetTarget();
	const bool isStatic = (target != nullptr) && !target->GetCircuitDef()->IsMobile();
	if (!(isStatic ? isPrioRepairSafeStatic : isPrioRepairSafe)) {
		return false;
	}
	// Same rule as regular builder tasks: threat beyond the builder's strength in enemy-held area
	CThreatMap* threatMap = circuit->GetThreatMap();
	threatMap->SetThreatType(unit);
	// retreat.repair_safe_held false: threat alone, our army nearby doesn't make a fight safe
	return (threatMap->GetThreatAt(pos) > threatMap->GetUnitThreat(unit))
		&& (!isPrioRepairSafeHeld || (circuit->GetInflMap()->GetInfluenceAt(pos) < -INFL_EPS));
}

IBuilderTask* CBuilderManager::EnqueueReclaim(IBuilderTask::Priority priority,
											  const AIFloat3& position,
											  float cost,
											  int timeout,
											  float radius,
											  bool isMetal)
{
	IBuilderTask* task = new CBReclaimTask(this, priority, position, cost, timeout, radius, isMetal);
	buildTasks[static_cast<IBuilderTask::BT>(IBuilderTask::BuildType::RECLAIM)].insert(task);
	buildTasksCount++;
	buildUpdates.push_back(task);
	return task;
}

IBuilderTask* CBuilderManager::EnqueueReclaim(IBuilderTask::Priority priority,
											  CCircuitUnit* target,
											  int timeout)
{
	if (target->IsDead()) {
		return nullptr;  // gone (CCircuitAI::UnregisterTeamUnit)
	}
	auto it = reclaimedUnits.find(target);
	if (it != reclaimedUnits.end()) {
		return it->second;
	}
	CBReclaimTask* task = new CBReclaimTask(this, priority, target, timeout);
	buildTasks[static_cast<IBuilderTask::BT>(IBuilderTask::BuildType::RECLAIM)].insert(task);
	buildTasksCount++;
	buildUpdates.push_back(task);
	reclaimedUnits[target] = task;
	return task;
}

IBuilderTask* CBuilderManager::EnqueuePatrol(IBuilderTask::Priority priority,
											 const AIFloat3& position,
											 float cost,
											 int timeout)
{
	IBuilderTask* task = new CBPatrolTask(this, priority, position, cost, timeout);
	buildUpdates.push_back(task);
	return task;
}

IBuilderTask* CBuilderManager::EnqueueTerraform(IBuilderTask::Priority priority,
												CCircuitUnit* target,
												const AIFloat3& position,
												float cost,
												bool isActive,
												int timeout)
{
	IBuilderTask* task;
	if (target == nullptr) {
		task = new CBTerraformTask(this, priority, position, cost, timeout);
	} else {
		task = new CBTerraformTask(this, priority, target, cost, timeout);
	}
	if (isActive) {
		buildTasks[static_cast<IBuilderTask::BT>(IBuilderTask::BuildType::TERRAFORM)].insert(task);
		buildTasksCount++;
		buildUpdates.push_back(task);
	} else {
		task->Deactivate();
	}
	return task;
}

IBuilderTask* CBuilderManager::EnqueueStand(IBuilderTask::Priority priority,
											const AIFloat3& spot,
											int timeout)
{
	IBuilderTask* task = new CBStandTask(this, priority, spot, timeout);
	buildUpdates.push_back(task);
	return task;
}

IUnitTask* CBuilderManager::EnqueueWait(int timeout)
{
	CBWaitTask* task = new CBWaitTask(this, timeout);
	buildUpdates.push_back(task);
	return task;
}

CRetreatTask* CBuilderManager::EnqueueRetreat()
{
	CRetreatTask* task = new CRetreatTask(this);
	buildUpdates.push_back(task);
	return task;
}

CCombatTask* CBuilderManager::EnqueueCombat(float powerMod)
{
	CCombatTask* task = new CCombatTask(this, powerMod);
	buildUpdates.push_back(task);
	return task;
}

IBuilderTask* CBuilderManager::AddTask(IBuilderTask::Priority priority,
									   CCircuitDef* buildDef,
									   const AIFloat3& position,
									   IBuilderTask::BuildType type,
									   float cost,
									   float shake,
									   bool isActive,
									   int timeout)
{
	IBuilderTask* task;
	switch (type) {
		case IBuilderTask::BuildType::NANO: {
			task = new CBNanoTask(this, priority, buildDef, position, cost, shake, timeout);
			break;
		}
		case IBuilderTask::BuildType::STORE: {
			task = new CBStoreTask(this, priority, buildDef, position, cost, shake, timeout);
			break;
		}
		case IBuilderTask::BuildType::ENERGY: {
			task = new CBEnergyTask(this, priority, buildDef, position, cost, shake, timeout);
			break;
		}
		case IBuilderTask::BuildType::DEFENCE: {
			task = new CBDefenceTask(this, priority, buildDef, position, cost, shake, timeout);
			break;
		}
		case IBuilderTask::BuildType::BUNKER: {
			task = new CBBunkerTask(this, priority, buildDef, position, cost, shake, timeout);
			break;
		}
		case IBuilderTask::BuildType::BIG_GUN: {
			task = new CBBigGunTask(this, priority, buildDef, position, cost, shake, timeout);
			break;
		}
		case IBuilderTask::BuildType::RADAR: {
			task = new CBRadarTask(this, priority, buildDef, position, cost, shake, timeout);
			break;
		}
		case IBuilderTask::BuildType::SONAR: {
			task = new CBSonarTask(this, priority, buildDef, position, cost, shake, timeout);
			break;
		}
		case IBuilderTask::BuildType::MEX: {
			task = new CBMexTask(this, priority, buildDef, position, cost, timeout);
			break;
		}
		// NOTE: Tasks created by config "hub"
//		case IBuilderTask::BuildType::FACTORY: {
//			task = new CBFactoryTask(this, priority, buildDef, nullptr, position, cost, shake, false, timeout);
//		} break;
		default: {
			// FIXME: CBGenericTask is a workaround and should be fixed to remain as crash handler.
			//        Currently used by build_chain->hub config.
			//        There's no way for AS to distinguish generic from real BuildType task. Save/Load gets confused.
			task = new CBGenericTask(this, type, priority, buildDef, position, cost, shake, timeout);
		} break;
	}

	if ((type == IBuilderTask::BuildType::DEFENCE) && (circuit->GetMilitaryManager() != nullptr)) {
		circuit->GetMilitaryManager()->ChargeTurret(static_cast<CBDefenceTask*>(task));  // porcupine.budget
	}
	if (isActive) {
		buildTasks[static_cast<IBuilderTask::BT>(type)].insert(task);
		task->SetQueued(true);
		buildTasksCount++;
		buildUpdates.push_back(task);
		NoteRadarJob(task, true);
	} else {
		task->Deactivate();
	}
	return task;
}

void CBuilderManager::DequeueTask(IUnitTask* task, bool done)
{
	escortTasks.erase(task);
	if (task->GetType() == IUnitTask::Type::BUILDER) {
		mexBoard->OnTaskRemoved(static_cast<IBuilderTask*>(task), done);
		escalationTasks.erase(static_cast<IBuilderTask*>(task));
		escIdleSince.erase(static_cast<IBuilderTask*>(task));
		escStarted.erase(static_cast<IBuilderTask*>(task));
	}
	switch (task->GetType()) {
		case IUnitTask::Type::BUILDER: {
			IBuilderTask* taskB = static_cast<IBuilderTask*>(task);
			if (taskB->GetBuildType() >= IBuilderTask::BuildType::_SIZE_) {
				break;
			}
			std::set<IBuilderTask*>& tasks = buildTasks[static_cast<IBuilderTask::BT>(taskB->GetBuildType())];
			auto it = tasks.find(taskB);
			if (it == tasks.end()) {
				break;
			}
			switch (taskB->GetBuildType()) {
				case IBuilderTask::BuildType::REPAIR: {
					repairedUnits.erase(static_cast<CBRepairTask*>(taskB)->GetTargetId());
				} break;
				case IBuilderTask::BuildType::RECLAIM: {
					reclaimedUnits.erase(taskB->GetTarget());
				} break;
				default: {
					unfinishedUnits.erase(taskB->GetTarget());
				} break;
			}
			tasks.erase(it);
			taskB->SetQueued(false);
			buildTasksCount--;
			NoteRadarJob(taskB, false);
		} break;
		default: break;
	}
	for (auto& kv : comms) {
		if (kv.second.cornerTask == task) {
			kv.second.cornerTask = nullptr;  // gone: never matched against a later task at the same address
		}
	}
	task->Dead();
	task->Stop(done);
}

bool CBuilderManager::IsBuilderInArea(CCircuitDef* buildDef, const AIFloat3& position) const
{
	if (!utils::is_valid(position)) {  // any-area task
		return true;
	}
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	for (auto& kv : buildAreas) {
		for (auto& kvw : kv.second) {
			if ((kvw.second > 0) && kvw.first->CanBuild(buildDef) &&
				terrainMgr->CanMobileReachAt(kv.first, position, kvw.first->GetBuildDistance()))
			{
				return true;
			}
		}
	}
	return false;
}

IUnitTask* CBuilderManager::MakeTask(CCircuitUnit* unit)
{
	return DefaultMakeTask(unit);
}

void CBuilderManager::DropTargetJobs(CCircuitUnit* unit)
{
	// UnitDestroyed aborts the jobs found by unfinishedUnits, repairedUnits and reclaimedUnits. A job on this unit
	// that none of them holds (made after that, or its entry taken by another job) would keep a pointer to a deleted
	// unit: drop it too
	std::vector<IBuilderTask*> orphans;
	for (const std::set<IBuilderTask*>& tasks : buildTasks) {
		for (IBuilderTask* task : tasks) {
			if (task->GetTarget() == unit) {
				orphans.push_back(task);
			}
		}
	}
	for (IBuilderTask* task : orphans) {
		if (task->IsDead()) {
			continue;  // already dequeued by an earlier abort in this loop: a second Stop is the repair-crash pattern (#292)
		}
		circuit->DLOG("BUILDER job dropped with its target: type %i, priority %i, target %s #%i, %i builders",
				static_cast<int>(task->GetBuildType()), static_cast<int>(task->GetPriority()),
				unit->GetCircuitDef()->GetDef()->GetName(), unit->GetId(),
				static_cast<int>(task->GetAssignees().size()));
		AbortTask(task);
	}
}

void CBuilderManager::AbortTask(IUnitTask* task)
{
	// NOTE: Don't send Stop command, save some traffic.
	DequeueTask(task, false);
}

void CBuilderManager::DoneTask(IUnitTask* task)
{
	DequeueTask(task, true);
}

void CBuilderManager::FallbackTask(CCircuitUnit* unit)
{
	DequeueTask(unit->GetTask());

	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = unit->GetPos(frame);
	IBuilderTask* task = EnqueuePatrol(IBuilderTask::Priority::LOW, pos, .0f, FRAMES_PER_SEC * 5);
	task->AssignTo(unit);
	task->Start(unit);
}

SBuildChain* CBuilderManager::GetBuildChain(IBuilderTask::BuildType buildType, CCircuitDef* cdef)
{
	auto it1 = buildChains.find(static_cast<IBuilderTask::BT>(buildType));
	if (it1 == buildChains.end()) {
		return nullptr;
	}
	auto it2 = it1->second.find(cdef);
	if (it2 == it1->second.end()) {
		return nullptr;
	}
	return it2->second;
}

// Its current task is a static defence build (MakeCommDefence's, or one it picked up)
static bool IsBuildingDefence(CCircuitUnit* unit)
{
	IUnitTask* task = unit->GetTask();
	return (task != nullptr) && (task->GetType() == IUnitTask::Type::BUILDER)
		&& (static_cast<IBuilderTask*>(task)->GetBuildType() == IBuilderTask::BuildType::DEFENCE);
}

IUnitTask* CBuilderManager::DefaultMakeTask(CCircuitUnit* unit)
{
	CThreatMap* threatMap = circuit->GetThreatMap();
	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = unit->GetPos(frame);

	const CCircuitDef* cdef = unit->GetCircuitDef();
	// Before the cost-map readiness check, as fights at home always were: GetCommState is cached per frame
	SCommState* commState = GetCommState(unit);
	IUnitTask* dangerTask;
	if (MakeDangerTask(unit, commState, dangerTask)) {
		return dangerTask;
	}

	const auto it = costQueries.find(unit);
	std::shared_ptr<IPathQuery> query = (it == costQueries.end()) ? nullptr : it->second;
	if ((query != nullptr) && (query->GetState() != IPathQuery::State::READY)) {  // not ready
		return nullptr;
	}

	CPathFinder* pathfinder = circuit->GetPathfinder();
	std::shared_ptr<IPathQuery> q = pathfinder->CreateCostMapQuery(unit, threatMap, frame, pos);
	costQueries[unit] = q;
	pathfinder->RunQuery(q);

	if (query == nullptr) {
		return EnqueueWait(FRAMES_PER_SEC);  // 1st run
	}

	std::shared_ptr<CQueryCostMap> pQuery = std::static_pointer_cast<CQueryCostMap>(query);
	// economy.mex_board: its spot for this builder first, matched on the cost map this pick rates on
	mexBoard->GetMexJob(unit, pQuery.get());

	const CSetupManager::SCommInfo::SHide* hide = GetCommHide(unit, commState);  // hide commander?
	if (hide != nullptr) {
		return MakeCommTask(unit, pQuery.get(), hide->sqTaskRad);
	}

	IBuilderTask* task = MakeBuilderTask(unit, pQuery.get());
	// A constructor idle with no job while stalling (only reclaim is allowed, and there's none) or in a flee zone with
	// no safe job: look again in a while, not with a new cost map and feature scan every update. Not a commander: it
	// keeps asking, so a fight at home (IsHomeFight above) isn't delayed
	if ((task == nullptr) && (unit->GetTask() == idleTask)
		&& ((!cdef->IsRoleComm() && circuit->GetEconomyManager()->IsStalling())
			|| ((commState != nullptr) && !commState->IsComm() && !IsCommJobSafe(commState, pos))))
	{
		return EnqueueWait(BUILDER_IDLE_WAIT);
	}
	return task;
}

CBuilderManager::SJobRank CBuilderManager::GetJobRank(const IBuilderTask* task, bool isEnergyStalling,
		const AIFloat3* nearPos, bool isOpeningComm) const
{
	if ((bigEnergyWeight > 1.f) && (task->GetBuildType() == IBuilderTask::BuildType::ENERGY)
		&& (task->GetPriority() != IBuilderTask::Priority::NOW) && !isOpeningComm
		&& (task->GetBuildDef() != nullptr) && IsBigDef(task->GetBuildDef())
		&& circuit->GetEconomyManager()->IsEnergyShort())
	{
		return {jobRanks[2].invWeight / bigEnergyWeight, jobRanks[2].travelSec};  // builder_jobs.big_energy
	}
	switch (task->GetPriority()) {
		case IBuilderTask::Priority::LOW:    return jobRanks[0];
		case IBuilderTask::Priority::NORMAL: return jobRanks[1];
		case IBuilderTask::Priority::HIGH: {
			const bool isOpening = circuit->GetEconomyManager()->IsOpening();
			switch (task->GetBuildType()) {
				// Mex jobs still get picked during an energy stall, but rank as NORMAL so energy jobs (HIGH while
				// stalling) go first. isEnergyStalling is IsMexEnergyLow's: in the opening, energy_ratio decides
				case IBuilderTask::BuildType::MEX:
					if ((nearPos != nullptr) && (nearPos->SqDistance2D(task->GetPosition()) <= SQUARE(nearMexRange))) {
						return nearMexRank;  // builder_jobs.near_mex
					}
					return isEnergyStalling ? jobRanks[1] : isOpening ? openingMexRank : jobRanks[2];
				case IBuilderTask::BuildType::RECLAIM:
					return (isOpening && (task->GetCost() < openingReclaimMetal)) ? jobRanks[1] : jobRanks[2];
				case IBuilderTask::BuildType::ENERGY:
					return isOpeningComm ? SJobRank{jobRanks[2].invWeight * openingCommEnergy, jobRanks[2].travelSec}
							: jobRanks[2];
				default:
					return jobRanks[2];
			}
		}
		default:                             return jobRanks[3];  // NOW
	}
}

// Mex jobs rank as NORMAL (GetJobRank): energy worse off than metal (IsEnergyStalling). In the opening with
// builder_jobs.opening.energy_ratio set, only when also energy income is under energy_ratio x metal income or the energy
// store is nearly empty, so mexes and energy take turns instead of energy jobs one after another. Never drops a mex
// that IsEnergyStalling alone would keep
bool CBuilderManager::IsMexEnergyLow() const
{
	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	if (!economyMgr->IsEnergyStalling()) {
		return false;
	}
	if ((openingEnergyRatio < 0.f) || !economyMgr->IsOpening()) {
		return true;
	}
	return economyMgr->IsEnergyEmpty()
		|| (economyMgr->GetAvgEnergyIncome() < openingEnergyRatio * economyMgr->GetAvgMetalIncome());
}

// builder_jobs.opening.comm_energy: the commander's energy jobs (HIGH) rank as if comm_energy times farther in the
// opening, so it takes the mexes and constructors the energy near base; not while the energy store is nearly empty
bool CBuilderManager::IsOpeningComm(const CCircuitUnit* unit) const
{
	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	return (openingCommEnergy != 1.f) && unit->GetCircuitDef()->IsRoleComm() && economyMgr->IsOpening()
		&& !economyMgr->IsEnergyEmpty();
}

// builder_jobs.stall_mex_store: in an energy stall alone (the metal latch off), mex jobs still go ahead while the metal
// store is under stall_mex_store of its size. A full metal store means energy is all that holds spending back, and a
// mex costs energy too; a low one, that more metal helps
bool CBuilderManager::IsMexInEnergyStall() const
{
	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	return (stallMexStore > 0.f) && economyMgr->IsEnergyStall() && !economyMgr->IsMetalStall()
		&& (economyMgr->GetMetalCur() < stallMexStore * economyMgr->GetMetalStorage());
}

// Spending: a building (placed or not), terraform, or repairing an unfinished unit; reclaim and finished-unit repair
// are free (guard and patrol jobs are never candidates)
static bool IsSpendJob(const IBuilderTask* task)
{
	const IBuilderTask::BuildType type = task->GetBuildType();
	const CCircuitUnit* target = task->GetTarget();
	return (task->GetBuildDef() != nullptr) || (type == IBuilderTask::BuildType::TERRAFORM)
		|| ((type == IBuilderTask::BuildType::REPAIR) && (target != nullptr) && target->GetUnit()->IsBeingBuilt());
}

// While stalling (CEconomyManager::IsStalling): would unit add its build power to spending (IsSpendJob)? Its own job
// never counts, nor a stall fix (IsStallFix): it runs at ZK's high build priority (CmdPriority), so it takes the scarce
// resource first and more builders on it do finish it sooner. isOneEach (UpdateStallRelease's rule, while metal
// stalls): a stall fix only with nobody on it, as build power isn't what holds jobs back then. isMexOk
// (IsMexInEnergyStall): a mex job doesn't count either
static bool IsStallSpend(const CEconomyManager* economyMgr, const IBuilderTask* task, const CCircuitUnit* unit,
		bool isOneEach, bool isMexOk)
{
	if ((task == unit->GetTask()) || !IsSpendJob(task)
		|| (isMexOk && (task->GetBuildType() == IBuilderTask::BuildType::MEX)))
	{
		return false;
	}
	return !economyMgr->IsStallFix(task) || (isOneEach && !task->GetAssignees().empty());
}

// Travel cost from pos to a job at buildPos on the builder's cost map, at least COST_BASE; < 0 = path blocked by buildings
static float GetJobTravelCost(const CQueryCostMap* query, const CPathFinder* pathfinder,
							  const AIFloat3& pos, const AIFloat3& buildPos, int buildDistance)
{
	// NOTE: squared distance against a plain one, so only a job right at the builder skips the cost map
	const float rawDist = pos.SqDistance2D(buildPos);
	const float distCost = (rawDist < buildDistance)
			? rawDist / pathfinder->GetSquareSize() * COST_BASE
			: query->GetCostAt(buildPos, buildDistance);
	return (distCost < 0.f) ? distCost : std::max(distCost, COST_BASE);
}

// Job on a unit that already exists (repair, or a building in progress): worth the trip
// while we would arrive before the builders already on it fill most of its missing health
static bool IsWorthTrip(const IBuilderTask* task, float distCost, float maxSpeed)
{
	// BA: float time_to_build = targetDef->GetBuildTime() / workerDef->GetBuildSpeed();
	Unit* tu = task->GetTarget()->GetUnit();
	const float maxHealth = tu->GetMaxHealth();
	const float health = tu->GetHealth() - maxHealth * 0.005f;
	const float healthSpeed = maxHealth * task->GetBuildPower() / task->GetCost();
	return ((maxHealth - health) * 0.6f) * maxSpeed > healthSpeed * distCost;
}

bool CBuilderManager::MakeDangerTask(CCircuitUnit* unit, SCommState* commState, IUnitTask*& outTask)
{
	outTask = nullptr;
	if (IsFinishingDefence(unit, commState)) {
		return true;  // keep at it: a job elsewhere mustn't take it off either (IBuilderTask::Reevaluate)
	}
	if (IsCommCornered(unit, commState)) {  // build cover rather than stand; with none to build it fights at home
		if (IsBuildingDefence(unit)) {
			return true;  // keep at it
		}
		outTask = MakeCommDefence(unit, commState);
		if (outTask != nullptr) {
			return true;
		}
	}
	if (IsSiegeCall(unit)) {
		outTask = MakeSiegeTask(unit);
		if (outTask != nullptr) {
			return true;
		}
	}
	if (IsHomeFight(unit)) {
		outTask = EnqueueCombat(1.5f);
		return true;
	}
	return false;
}

bool CBuilderManager::IsSiegeJob(const IUnitTask* task)
{
	if ((task == nullptr) || (task->GetType() != IUnitTask::Type::BUILDER)) {
		return false;
	}
	const IBuilderTask* bTask = static_cast<const IBuilderTask*>(task);
	return (bTask->GetBuildType() == IBuilderTask::BuildType::DEFENCE)
		&& (static_cast<const CBDefenceTask*>(bTask)->GetSpend() == static_cast<int>(CMilitaryManager::TurretSpend::RAID));
}

bool CBuilderManager::IsAtSiegeJob(CCircuitUnit* unit) const
{
	const IUnitTask* task = unit->GetTask();
	if (!IsSiegeJob(task)) {
		return false;
	}
	const float dist = circuit->GetMilitaryManager()->GetRaidDefence()->GetConfig().siegeZeroDist;
	const AIFloat3& pos = unit->GetPos(circuit->GetLastFrame());
	return static_cast<const IBuilderTask*>(task)->GetTaskPos().SqDistance2D(pos) < SQUARE(dist);
}

bool CBuilderManager::IsSiegeCall(CCircuitUnit* unit) const
{
	return circuit->GetMilitaryManager()->GetRaidDefence()->IsCalled(unit);
}

IUnitTask* CBuilderManager::MakeSiegeTask(CCircuitUnit* unit)
{
	CCircuitUnit* factory;
	const AIFloat3 spot = circuit->GetMilitaryManager()->GetRaidDefence()->GetCallSpot(factory);
	if (!utils::is_valid(spot)) {
		return nullptr;
	}
	// At a factory, its turret job while there is one (ZK builds it as metal comes)
	IBuilderTask* defence = (factory != nullptr) ? FindSiegeDefence(factory) : nullptr;
	if ((defence != nullptr) && ((unit->GetTask() == defence) || defence->CanAssignTo(unit))) {
		return defence;
	}
	if (IsHomeFight(unit)) {
		return nullptr;  // MakeDangerTask's IsHomeFight fights
	}
	if (!circuit->GetTerrainManager()->CanReachAt(unit, spot, unit->GetCircuitDef()->GetBuildDistance())) {
		return nullptr;  // a stand job it can't reach would only be aborted and made again
	}
	// Else it stands at the site's spot, between the site and the raid: a stand job, kept while the spot is
	IUnitTask* task = unit->GetTask();
	const bool isStanding = (task != nullptr) && (task->GetType() == IUnitTask::Type::BUILDER)
			&& (static_cast<IBuilderTask*>(task)->GetBuildType() == IBuilderTask::BuildType::GUARD)
			&& (static_cast<IBuilderTask*>(task)->GetTaskPos().SqDistance2D(spot) < 1.f);
	return isStanding ? task : EnqueueStand(IBuilderTask::Priority::NOW, spot, SIEGE_STAND_FRAMES);
}

// Just past the factory's footprint
static float GetSiegeOffset(CCircuitUnit* factory)
{
	UnitDef* facDef = factory->GetCircuitDef()->GetDef();
	return std::max(facDef->GetXSize(), facDef->GetZSize()) * SQUARE_SIZE / 2 + SIEGE_OFFSET;
}

IBuilderTask* CBuilderManager::FindSiegeDefence(CCircuitUnit* factory) const
{
	const AIFloat3& facPos = factory->GetPos(circuit->GetLastFrame());
	for (IBuilderTask* t : GetTasks(IBuilderTask::BuildType::DEFENCE)) {
		if (IsSiegeJob(t) && (t->GetTaskPos().SqDistance2D(facPos) <= SQUARE(t->GetBuildDef()->GetMaxRange()))) {
			return t;
		}
	}
	return nullptr;
}

CCircuitDef* CBuilderManager::GetSiegeDefenceDef(const AIFloat3& pos) const
{
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	const int frame = circuit->GetLastFrame();
	const bool isWater = circuit->GetTerrainManager()->IsDeepWaterAt(pos);
	for (CCircuitDef* ddef : isWater ? militaryMgr->GetWaterDefenders() : militaryMgr->GetLandDefenders()) {
		if (ddef->IsAvailable(frame) && ddef->IsAttacker() && IsHitFor(ddef, false, isWater)) {
			return ddef;
		}
	}
	return nullptr;
}

IBuilderTask* CBuilderManager::MakeSiegeDefence(CCircuitUnit* factory, CCircuitDef* buildDef, const AIFloat3& sidePos)
{
	// Just past the factory's footprint on that side, else the nearest open site from there within reach: its range
	// less the factory's half diagonal, so it covers every corner. Under threat too (the raid is why it is built), and
	// exactly there (CBDefenceTask::Execute): the usual search would slide it out of threat, away from the factory
	const AIFloat3& facPos = factory->GetPos(circuit->GetLastFrame());
	const float offset = GetSiegeOffset(factory);
	AIFloat3 pos = utils::get_step_2d(facPos, sidePos, offset);
	CTerrainManager::CorrectPosition(pos);
	UnitDef* facDef = factory->GetCircuitDef()->GetDef();
	const float reach = buildDef->GetMaxRange() - std::hypot(facDef->GetXSize(), facDef->GetZSize()) * SQUARE_SIZE / 2;
	CTerrainManager::TerrainPredicate isInReach = [&facPos, reach](const AIFloat3& p) {
		return p.SqDistance2D(facPos) <= SQUARE(reach);
	};
	const AIFloat3 site = circuit->GetTerrainManager()->FindBuildSite(buildDef, pos, reach + offset, UNIT_FACING_SOUTH,
			isInReach, false);
	if (!utils::is_valid(site)) {
		return nullptr;
	}
	CMilitaryManager::TurretScope scope(circuit->GetMilitaryManager(), CMilitaryManager::TurretSpend::RAID);
	IBuilderTask* task = EnqueueTask(IBuilderTask::Priority::NOW, buildDef, site, IBuilderTask::BuildType::DEFENCE,
			buildDef->GetCostM(), 0.f, true, BUILDER_CORNER_TIMEOUT);
	task->SetFacing(UNIT_FACING_SOUTH);  // before SetBuildPos: the blocker uses it
	task->SetBuildPos(site);
	static_cast<CBDefenceTask*>(task)->SetOffPoints();  // no defence point counts it
	circuit->DLOG("RAIDDEF fortify: %s queued at factory %i, at %+.0f %+.0f from it (reach %.0f)",
			buildDef->GetDef()->GetName(), factory->GetId(), site.x - facPos.x, site.z - facPos.z, reach);
	return task;
}

void CBuilderManager::PullSiegeBuilders(IBuilderTask* task, const std::function<bool (CCircuitUnit*)>& isInTime)
{
	// Past the usual cap on one job's build power (IBuilderTask::CanAssignTo's MIN_BUILD_SEC); the commander comes by
	// its call (IsSiegeCall)
	const float buildSec = circuit->GetMilitaryManager()->GetRaidDefence()->GetConfig().buildSec;
	if (buildSec <= 0.f) {
		return;
	}
	const float needPower = task->GetBuildDef()->GetBuildTime() / buildSec;
	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = task->GetTaskPos();
	std::vector<std::pair<float, CCircuitUnit*>> candidates;
	for (CCircuitUnit* worker : workers) {
		IUnitTask* curTask = worker->GetTask();
		if ((curTask == task) || worker->GetCircuitDef()->IsRoleComm() || !IsPullable(curTask)
			|| ((task->GetTarget() == nullptr) && !worker->GetCircuitDef()->CanBuild(task->GetBuildDef()))
			|| !isInTime(worker))
		{
			continue;
		}
		candidates.push_back(std::make_pair(pos.SqDistance2D(worker->GetPos(frame)), worker));
	}
	std::sort(candidates.begin(), candidates.end());
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	for (const auto& c : candidates) {
		CCircuitUnit* worker = c.second;
		if (task->GetBuildPower() >= needPower) {
			break;
		}
		if (IsCommJobSafe(GetCommState(worker), pos, task)
			&& terrainMgr->CanReachAt(worker, pos, worker->GetCircuitDef()->GetBuildDistance()))
		{
			AssignTask(worker, task);
		}
	}
}

bool CBuilderManager::IsRebuildSpot(int spot) const
{
	return std::any_of(rebuilds.begin(), rebuilds.end(), [spot](const SRebuild& r) { return r.spot == spot; });
}

void CBuilderManager::UpdateRebuilds()
{
	// A lost mex's spot: done once it is closed with no mex job on it (rebuilt, or someone else's); safe (no surface
	// threat) for its safe time: its job, and the nearest free constructor within pull_sec for a job with nobody on it
	const int frame = circuit->GetLastFrame();
	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	CThreatMap* threatMap = circuit->GetThreatMap();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	CCircuitDef* mexDef = economyMgr->GetMexDef();
	const CMetalData::Metals& spots = circuit->GetMetalManager()->GetSpots();
	// Free: idle, waiting, or on a job below HIGH (no commander). Wider (any task but a mex, the commander too) lost
	// more to raiders in tests: 590 m median over 58 games against 462 m over 40
	auto isFree = [](const IUnitTask* task) {
		return (task->GetType() == IUnitTask::Type::IDLE) || (task->GetType() == IUnitTask::Type::WAIT)
			|| ((task->GetType() == IUnitTask::Type::BUILDER) && (task->GetPriority() < IUnitTask::Priority::HIGH));
	};
	std::erase_if(rebuilds, [&](SRebuild& r) {
		const AIFloat3& pos = spots[r.spot].position;
		const std::set<IBuilderTask*>& mexJobs = GetTasks(IBuilderTask::BuildType::MEX);
		auto it = std::find_if(mexJobs.begin(), mexJobs.end(), [&pos](const IBuilderTask* t) {
			return t->GetPosition().SqDistance2D(pos) < SQUARE(SQUARE_SIZE * 8);
		});
		IBuilderTask* job = (it != mexJobs.end()) ? *it : nullptr;
		if ((job == nullptr) && !economyMgr->IsAllyOpenSpot(r.spot)) {
			return true;
		}
		// Surface threat: GetThreatAt reads whichever layer was set last (GetMexJobTest below sets it per worker)
		r.safeFrame = (threatMap->GetAllThreatAt(pos) > 0.f) ? -1 : (r.safeFrame < 0) ? frame : r.safeFrame;
		if ((r.safeFrame < 0) || (frame - r.safeFrame < r.safeFrames) || !mexDef->IsAvailable(frame)
			|| ((job != nullptr) && !job->GetAssignees().empty()))
		{
			return false;
		}
		CCircuitUnit* best = nullptr;
		float bestSec = rebuildPullSec;
		for (CCircuitUnit* worker : workers) {
			const CCircuitDef* cdef = worker->GetCircuitDef();
			const float sec = worker->GetPos(frame).distance2D(pos) / std::max(cdef->GetSpeed(), 1.f);
			if ((std::find(r.pulledIds.begin(), r.pulledIds.end(), worker->GetId()) != r.pulledIds.end())
				|| cdef->IsRoleComm() || !isFree(worker->GetTask()) || !cdef->CanBuild(mexDef) || (sec >= bestSec)
				|| !terrainMgr->CanReachAtSafe(worker, pos, cdef->GetBuildDistance()))
			{
				continue;
			}
			const std::function<bool (const AIFloat3& pos)> isJobOk = GetMexJobTest(worker);  // a commander's own rules
			if (isJobOk && isJobOk(pos)) {
				best = worker;
				bestSec = sec;
			}
		}
		job = (job != nullptr) ? job : economyMgr->EnqueueMex(r.spot);
		if (best != nullptr) {
			const IUnitTask* from = best->GetTask();
			circuit->DLOG("MEX_REBUILD: %s %i to spot %i, %.0f s away, off task type %i (build type %i)",
					best->GetCircuitDef()->GetDef()->GetName(), best->GetId(), r.spot, bestSec, (int)from->GetType(),
					(from->GetType() == IUnitTask::Type::BUILDER) ? (int)static_cast<const IBuilderTask*>(from)->GetBuildType() : -1);
			r.pulledIds.push_back(best->GetId());
			AssignTask(best, job);
		}
		return false;
	});
}

bool CBuilderManager::IsStallOneEach()
{
	return (stallReleaseFrames > 0) && circuit->GetEconomyManager()->IsMetalStall();
}

void CBuilderManager::UpdateStallRelease()
{
	// The spending job with the most builders (escalation's aside, as the stall rule leaves them) gives one up
	if (!IsStallOneEach()) {
		return;
	}
	IBuilderTask* crowded = nullptr;
	for (const std::set<IBuilderTask*>& tasks : buildTasks) {
		for (IBuilderTask* task : tasks) {
			if ((task->GetAssignees().size() > ((crowded == nullptr) ? 1 : crowded->GetAssignees().size()))
				&& IsSpendJob(task) && !IsEscalationTask(task))
			{
				crowded = task;
			}
		}
	}
	if (crowded == nullptr) {
		return;
	}
	// The farthest goes (one still walking there first), a commander last
	const int frame = circuit->GetLastFrame();
	const AIFloat3& jobPos = crowded->GetPosition();
	CCircuitUnit* leaver = nullptr;
	float leaverKey = -2.f;
	for (CCircuitUnit* unit : crowded->GetAssignees()) {
		const float key = unit->GetCircuitDef()->IsRoleComm() ? -1.f : unit->GetPos(frame).SqDistance2D(jobPos);
		if (key > leaverKey) {
			leaver = unit;
			leaverKey = key;
		}
	}
	circuit->DLOG("STALL_RELEASE: %s %i off job type %i (%s), %i builders left on it",
			leaver->GetCircuitDef()->GetDef()->GetName(), leaver->GetId(), static_cast<int>(crowded->GetBuildType()),
			(crowded->GetBuildDef() != nullptr) ? crowded->GetBuildDef()->GetDef()->GetName() : "-",
			static_cast<int>(crowded->GetAssignees().size()) - 1);
	// It stops, and the idle pass picks again: a stall fix with nobody on it, reclaim, or a wait (IsStallSpend)
	TRY_UNIT(circuit, leaver,
		leaver->GetUnit()->Stop();
	)
	crowded->RemoveAssignee(leaver);
}

IUnitTask* CBuilderManager::MakeUrgentTask(CCircuitUnit* unit, const IBuilderTask* current)
{
	IUnitTask* task;
	if (MakeDangerTask(unit, GetCommState(unit), task)) {
		return (task == current) ? nullptr : task;
	}
	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	economyMgr->IsStalling();  // the latches IsStallFix reads
	// Not a mex: IsStallFix counts every one in a metal stall, most of an opening, and the board places them
	auto isUrgent = [economyMgr](const IBuilderTask* t) {
		return (t->GetPriority() == IBuilderTask::Priority::NOW)
			|| ((t->GetBuildType() != IBuilderTask::BuildType::MEX) && economyMgr->IsStallFix(t));
	};
	// No pick (nor its cost map) while nothing urgent it could take waits: the board moves its mex spots
	const bool isWaiting = std::any_of(buildTasks.begin(), buildTasks.end(), [&](const std::set<IBuilderTask*>& tasks) {
		return std::any_of(tasks.begin(), tasks.end(), [&](const IBuilderTask* t) {
			return (t != current) && isUrgent(t) && t->CanAssignTo(unit);
		});
	});
	if (!isWaiting) {
		return nullptr;
	}
	task = DefaultMakeTask(unit);
	return ((task != nullptr) && (task != current) && (task->GetType() == IUnitTask::Type::BUILDER)
			&& isUrgent(static_cast<IBuilderTask*>(task))) ? task : nullptr;
}

bool CBuilderManager::IsJobForward(CCircuitUnit* unit, const AIFloat3& jobPos) const
{
	const AIFloat3& basePos = circuit->GetSetupManager()->GetBasePos();
	const AIFloat3& pos = unit->GetPos(circuit->GetLastFrame());
	return jobPos.distance2D(basePos) >= pos.distance2D(basePos) - unit->GetCircuitDef()->GetBuildDistance();
}

bool CBuilderManager::IsBigUnderWay(CCircuitDef* cdef, IBuilderTask::BuildType type)
{
	if (!IsBigDef(cdef)) {
		return false;
	}
	for (IBuilderTask* task : buildTasks[static_cast<IBuilderTask::BT>(type)]) {
		if ((task->GetBuildDef() == cdef) && !IsBigLost(task, task->GetPosition())) {
			return true;
		}
	}
	// An allied AI's escalation singu, placed or not (a superweapon claim is for any of them)
	const int frame = circuit->GetLastFrame();
	if ((cdef == circuit->GetMilitaryManager()->GetEscalationSingu())
		&& circuit->GetAllyTeam()->IsEscalationClaimed(1, frame, circuit->GetSkirmishAIId()))
	{
		return true;
	}
	// A frame of it: ours, or an ally's within big_assist_ally of our base (anywhere with the big_assist_any attribute)
	// or with our builders on it. Its job (ours) or repair job (UpdateBigFrames makes one) is where our builders help
	const AIFloat3& basePos = circuit->GetSetupManager()->GetBasePos();
	circuit->UpdateFriendlyUnits();
	for (const auto& kv : circuit->GetFriendlyUnits()) {
		CAllyUnit* au = kv.second;
		const CCircuitDef* udef = au->GetCircuitDef();
		if ((udef == nullptr) || (udef->GetId() != cdef->GetId()) || !au->GetUnit()->IsBeingBuilt()) {
			continue;
		}
		CCircuitUnit* own = circuit->GetTeamUnit(au->GetId());
		if ((own != nullptr) && (reclaimedUnits.find(own) != reclaimedUnits.end())) {
			continue;
		}
		auto itu = (own != nullptr) ? unfinishedUnits.find(own) : unfinishedUnits.end();
		auto itr = repairedUnits.find(au->GetId());
		const IBuilderTask* job = (itu != unfinishedUnits.end()) ? itu->second
				: (itr != repairedUnits.end()) ? itr->second : nullptr;
		const AIFloat3& pos = au->GetPos(frame);
		if ((own == nullptr) && ((job == nullptr) || job->GetAssignees().empty())
			&& (basePos.SqDistance2D(pos) > SQUARE(bigAllyRange)) && !udef->IsAttrBigAny())
		{
			continue;  // an ally's, beyond our builders' walk
		}
		if (!IsBigLost(job, pos)) {
			return true;
		}
	}
	return false;
}

bool CBuilderManager::IsBigLost(const IBuilderTask* job, const AIFloat3& pos) const
{
	return ((job == nullptr) || job->GetAssignees().empty())
		&& (circuit->GetInflMap()->GetInfluenceAt(pos) < -INFL_EPS)
		&& (circuit->GetThreatMap()->GetAllThreatAt(pos) > THREAT_MIN);
}

bool CBuilderManager::IsAtBigWork(CCircuitUnit* unit) const
{
	const IUnitTask* task = unit->GetTask();
	if ((task == nullptr) || (task->GetType() != IUnitTask::Type::BUILDER)) {
		return false;
	}
	const IBuilderTask* taskB = static_cast<const IBuilderTask*>(task);
	CCircuitDef* bdef = taskB->GetBuildDef();
	if ((bdef == nullptr) || !IsBigDef(bdef)) {
		return false;
	}
	const float range = unit->GetCircuitDef()->GetBuildDistance() + bdef->GetRadius();
	return unit->GetPos(circuit->GetLastFrame()).SqDistance2D(taskB->GetPosition()) <= SQUARE(range);
}

void CBuilderManager::LinkSiteJob(CCircuitUnit* frame)
{
	for (const std::set<IBuilderTask*>& tasks : buildTasks) {
		for (IBuilderTask* task : tasks) {
			if ((task->GetTarget() == nullptr) && (task->GetBuildType() != IBuilderTask::BuildType::REPAIR)
				&& (task->GetBuildDef() != nullptr) && (*task->GetBuildDef() == *frame->GetCircuitDef())
				&& task->IsEqualBuildPos(frame))
			{
				circuit->DLOG("BIG_ASSIST: %s #%i started off its job, the job on its site takes it", frame->GetCircuitDef()->GetDef()->GetName(), frame->GetId());
				task->UpdateTarget(frame);
				unfinishedUnits[frame] = task;
				return;
			}
		}
	}
	circuit->DLOG("BIG_ASSIST: %s #%i started off its job, no job on its site: a repair job comes", frame->GetCircuitDef()->GetDef()->GetName(), frame->GetId());
}

void CBuilderManager::UpdateBigFrames()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	// builder_jobs.big_assist: a frame of a big static not lost to the enemy (IsBigLost) with no job of ours gets a
	// repair job, which our builders pick: ours (NORMAL: its builders died, its job timed out, its builder was taken off
	// it as it started it and no job holds its site), or an ally's within big_assist_ally of our base, or anywhere for a
	// type with the big_assist_any attribute (HIGH, raised to it if lower, as when escalation ends; NORMAL while a
	// frame of ours of its type stands too, so the builders of two allies don't cross over to each other's)
	const int frame = circuit->GetLastFrame();
	const AIFloat3& basePos = circuit->GetSetupManager()->GetBasePos();
	std::set<CCircuitDef::Id> ownDefs;  // a frame of ours stands
	std::set<CCircuitDef::Id> frameDefs;  // a frame of ours or an ally's that counts stands
	std::vector<CAllyUnit*> allyFrames;
	circuit->UpdateFriendlyUnits();
	for (const auto& kv : circuit->GetFriendlyUnits()) {
		CAllyUnit* au = kv.second;
		const CCircuitDef* udef = au->GetCircuitDef();
		if ((udef == nullptr) || !IsBigDef(udef) || !au->GetUnit()->IsBeingBuilt()) {
			continue;
		}
		const AIFloat3& pos = au->GetPos(frame);
		CCircuitUnit* own = circuit->GetTeamUnit(au->GetId());
		if (own != nullptr) {
			if (reclaimedUnits.find(own) != reclaimedUnits.end()) {
				continue;
			}
			auto itu = unfinishedUnits.find(own);
			auto itr = repairedUnits.find(au->GetId());
			const IBuilderTask* job = (itu != unfinishedUnits.end()) ? itu->second
					: (itr != repairedUnits.end()) ? itr->second : nullptr;
			if (IsBigLost(job, pos)) {
				continue;
			}
			ownDefs.insert(udef->GetId());
			frameDefs.insert(udef->GetId());
			if (job == nullptr) {
				EnqueueRepair(IBuilderTask::Priority::NORMAL, own);
			}
		} else if (((basePos.SqDistance2D(pos) <= SQUARE(bigAllyRange)) || udef->IsAttrBigAny())
			&& !IsBigLost(nullptr, pos))
		{
			frameDefs.insert(udef->GetId());
			allyFrames.push_back(au);
		}
	}
	for (CAllyUnit* au : allyFrames) {
		const bool isOursToo = ownDefs.find(au->GetCircuitDef()->GetId()) != ownDefs.end();
		IBuilderTask* task = GetFrameRepair(au, isOursToo ? IBuilderTask::Priority::NORMAL
				: IBuilderTask::Priority::HIGH);
		if (isOursToo && (task->GetPriority() == IBuilderTask::Priority::HIGH)) {
			task->ChangePriority(IBuilderTask::Priority::NORMAL);  // ours went up after it
		}
	}
	// A job of ours not placed yet, queued before the frame stood (an ally's, or ours that lost its job), would start a
	// second one beside it: dropped, its builders help the frame
	std::vector<IBuilderTask*> dropJobs;
	for (IBuilderTask::BuildType type : {IBuilderTask::BuildType::ENERGY, IBuilderTask::BuildType::BIG_GUN}) {
		for (IBuilderTask* task : GetTasks(type)) {
			if ((task->GetTarget() == nullptr) && (task->GetBuildDef() != nullptr)
				&& (frameDefs.find(task->GetBuildDef()->GetId()) != frameDefs.end()))
			{
				dropJobs.push_back(task);
			}
		}
	}
	for (IBuilderTask* task : dropJobs) {
		circuit->DLOG("BIG_ASSIST: drop the %s job at (%.0f, %.0f), %i builders: a frame of it stands",
				task->GetBuildDef()->GetDef()->GetName(), task->GetPosition().x, task->GetPosition().z,
				static_cast<int>(task->GetAssignees().size()));
		AbortTask(task);
	}
}

IBuilderTask* CBuilderManager::GetFrameRepair(CAllyUnit* frame, IBuilderTask::Priority priority)
{
	// The repair job follows it by id: ally units are re-made on every friendly update
	auto it = repairedUnits.find(frame->GetId());
	if (it != repairedUnits.end()) {
		if (static_cast<int>(priority) > static_cast<int>(it->second->GetPriority())) {
			it->second->ChangePriority(priority);
		}
		return it->second;
	}
	CBRepairTask* task = new CBRepairTask(this, priority, frame);
	buildTasks[static_cast<IBuilderTask::BT>(IBuilderTask::BuildType::REPAIR)].insert(task);
	buildTasksCount++;
	buildUpdates.push_back(task);
	repairedUnits[frame->GetId()] = task;
	return task;
}

IUnitTask* CBuilderManager::MakeSwitchTask(CCircuitUnit* unit, IBuilderTask* current)
{
	if (mexBoard->IsActive()) {
		return MakeUrgentTask(unit, current);
	}
	// The cost map the pick rates on (it starts the next one)
	const auto it = costQueries.find(unit);
	const std::shared_ptr<IPathQuery> query = ((it != costQueries.end())
			&& (it->second->GetState() == IPathQuery::State::READY)) ? it->second : nullptr;
	IUnitTask* task = MakeTask(unit);
	if ((task == nullptr) || (task == current) || (task->GetType() != IUnitTask::Type::BUILDER)) {
		return (task == current) ? nullptr : task;  // a fight, a wait: always
	}
	IBuilderTask* next = static_cast<IBuilderTask*>(task);
	// builder_jobs.big_assist: never from a big frame (ours or an ally's) to another job of its def: finish one first
	if ((next->GetBuildDef() != nullptr) && (next->GetBuildDef() == current->GetBuildDef()) && IsBigDef(next->GetBuildDef())
		&& ((current->GetTarget() != nullptr) || (current->GetBuildType() == IBuilderTask::BuildType::REPAIR)))
	{
		return nullptr;
	}
	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	const bool isUrgent = (next->GetPriority() == IBuilderTask::Priority::NOW) || economyMgr->IsStallFix(next);
	const bool isForward = IsJobForward(unit, next->GetPosition());
	const bool isSameKind = (next->GetBuildType() == current->GetBuildType());
	if (!isSameKind && !isForward) {
		return isUrgent ? next : nullptr;
	}
	// The walk left, from where it stands (a straight line without the cost map)
	CPathFinder* pathfinder = circuit->GetPathfinder();
	const CCircuitDef* cdef = unit->GetCircuitDef();
	const int buildDistance = std::max<int>(cdef->GetBuildDistance(), pathfinder->GetSquareSize());
	const AIFloat3& pos = unit->GetPos(circuit->GetLastFrame());
	auto walkCost = [&](const AIFloat3& p) {
		return (query != nullptr)
				? GetJobTravelCost(static_cast<const CQueryCostMap*>(query.get()), pathfinder, pos, p, buildDistance)
				: std::max(pos.distance2D(p) / pathfinder->GetSquareSize() * COST_BASE, COST_BASE);
	};
	const float newCost = walkCost(next->GetPosition());
	const float curCost = walkCost(current->GetPosition());
	if ((newCost < 0.f) || (curCost < 0.f)) {
		return (newCost < 0.f) ? nullptr : next;  // buildings block the way: never there, always away
	}
	if (!isSameKind) {  // forward, another kind: as the picker rates them, a mex near the builder too (near_mex)
		const bool isEnergyStalling = IsMexEnergyLow();
		const AIFloat3* nearPos = IsNearMexOn() ? &pos : nullptr;
		const bool isOpeningComm = IsOpeningComm(unit);
		return (newCost * GetJobRank(next, isEnergyStalling, nearPos, isOpeningComm).invWeight
				< jobSwitchOther * curCost * GetJobRank(current, isEnergyStalling, nearPos, isOpeningComm).invWeight)
				? next : nullptr;
	}
	const float maxSpeed = cdef->GetSpeed() / pathfinder->GetSquareSize() * COST_BASE;
	const bool isCommitted = !isForward && (curCost <= jobCommitSec * maxSpeed);
	return ((current->GetPriority() != IBuilderTask::Priority::NOW) && !isCommitted
			&& (newCost < (isForward ? jobSwitchForward : jobSwitch) * curCost)) ? next : nullptr;
}

const CSetupManager::SCommInfo::SHide* CBuilderManager::GetCommHide(CCircuitUnit* unit, const SCommState* commState)
{
	const CCircuitDef* cdef = unit->GetCircuitDef();
	if (!cdef->IsRoleComm()) {
		return nullptr;
	}
	const CSetupManager::SCommInfo::SHide* hide = (commState != nullptr) ? commState->hide
			: circuit->GetSetupManager()->GetHide(cdef);
	if ((hide == nullptr) || (circuit->GetLastFrame() < hide->frame) || (GetWorkerCount() <= 2)) {
		return nullptr;
	}
	// hide.latch: the threat trigger stays on once tripped (the threat per ally jumps around in trades and when
	// an ally dies). The air trigger is live: one scout plane must not keep the commander home all game
	CEnemyManager* enemyMgr = circuit->GetEnemyManager();
	const bool isThreat = (enemyMgr->GetMobileThreat() / circuit->GetAllyTeam()->GetAliveSize() >= hide->threat);
	if (isThreat && hide->isLatch) {
		isCommHide = true;
	}
	isCommHideAir = hide->isAir && (enemyMgr->GetEnemyCost(ROLE_TYPE(AIR)) > 1.f);
	return (isCommHideAir || isThreat || isCommHide) ? hide : nullptr;
}

std::function<bool (const AIFloat3& pos)> CBuilderManager::GetMexJobTest(CCircuitUnit* unit)
{
	if (IsCommKindOff(unit, IBuilderTask::BuildType::MEX)) {
		return nullptr;
	}
	CThreatMap* threatMap = circuit->GetThreatMap();
	threatMap->SetThreatType(unit);
	const float maxThreat = threatMap->GetUnitThreat(unit);
	CInfluenceMap* inflMap = circuit->GetInflMap();
	const SCommState* state = GetCommState(unit);
	const CSetupManager::SCommInfo::SHide* hide = GetCommHide(unit, state);
	const AIFloat3 basePos = circuit->GetSetupManager()->GetBasePos();
	return [this, unit, threatMap, maxThreat, inflMap, state, hide, basePos](const AIFloat3& pos) {
		return IsCommJobSafe(state, pos)
			&& !((threatMap->GetThreatAt(pos) > maxThreat) && (inflMap->GetInfluenceAt(pos) < -INFL_EPS))
			&& ((hide == nullptr)
				|| (((hide->sqTaskRad <= 0.f) || (basePos.SqDistance2D(pos) <= hide->sqTaskRad))
					&& ((state == nullptr) || IsCommTerritory(unit, pos))));
	};
}

bool CBuilderManager::IsNearMexOn() const
{
	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	return (nearMexRange > 0.f) && !economyMgr->IsOpening() && !economyMgr->IsEnergyShort();  // energy first
}

bool CBuilderManager::PrepareNearMex(CCircuitUnit* unit, const AIFloat3& pos, bool isQueue)
{
	// Between jobs only: a walker's job keeps the near rank by MakeSwitchTask's rules
	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	if ((unit->GetTask() != idleTask) || !IsNearMexOn() || !economyMgr->GetMexDef()->IsAvailable(circuit->GetLastFrame())) {
		return false;
	}
	const std::function<bool (const AIFloat3& pos)> isJobOk = GetMexJobTest(unit);  // sets its threat type
	if (!isJobOk) {
		return false;  // commander.json jobs: no mex
	}
	if (!isQueue) {
		return true;
	}
	const float sqRange = SQUARE(nearMexRange);
	for (const IBuilderTask* t : GetTasks(IBuilderTask::BuildType::MEX)) {
		const AIFloat3& jobPos = t->GetPosition();
		if ((pos.SqDistance2D(jobPos) <= sqRange) && t->CanAssignTo(unit) && isJobOk(jobPos)) {
			return true;  // one it would take is queued there already
		}
	}
	// The nearest spot in range the mex search would take (open, no threat, reachable) and the builder's own danger
	// rule allows; not a lost mex's while mex_rebuild waits for it to stay safe (its job gets the near rank then)
	CMetalManager* metalMgr = circuit->GetMetalManager();
	const CMetalData::Metals& spots = metalMgr->GetSpots();
	const std::function<bool (int spot)> isSpotOk = economyMgr->GetMexSpotTest(unit);
	CMetalData::PointPredicate isNearOk = [&](int spot) {
		const AIFloat3& spotPos = spots[spot].position;
		return (pos.SqDistance2D(spotPos) <= sqRange) && !IsRebuildSpot(spot) && isSpotOk(spot) && isJobOk(spotPos);
	};
	const int spot = metalMgr->FindNearestSpot(pos, isNearOk);
	if (spot >= 0) {
		economyMgr->EnqueueMex(spot);
	}
	return true;
}

const CArrivalMap* CBuilderManager::GetCommJobMap(CCircuitUnit* unit) const
{
	if (!unit->GetCircuitDef()->IsRoleComm()) {
		return nullptr;
	}
	const CArrivalMap* map = circuit->GetMilitaryManager()->GetStrategy()->GetRunnerMap(unit);
	return ((map != nullptr) && (map->GetConfig().commJobs > 0.f)) ? map : nullptr;
}

float CBuilderManager::GetCommLateMod(const CArrivalMap* map, CCircuitUnit* unit, const AIFloat3& pos) const
{
	// No route to it on the map (a spot on a cliff it builds at from below): nothing known against it
	return (map->GetLead(unit, pos) == CArrivalMap::NO_LEAD) ? 1.f
			: 1.f + map->GetConfig().commJobs * map->GetLateness(unit, pos);
}

IBuilderTask* CBuilderManager::MakeCommTask(CCircuitUnit* unit, const CQueryCostMap* query, float sqMaxBaseRange)
{
	CThreatMap* threatMap = circuit->GetThreatMap();
	threatMap->SetThreatType(unit);
	const int frame = circuit->GetLastFrame();
	AIFloat3 pos = unit->GetPos(frame);

	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	economyMgr->MakeEconomyTasks(pos, unit);
	const bool isNotReady = !economyMgr->IsExcessed();

	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	CInfluenceMap* inflMap = circuit->GetInflMap();
	CPathFinder* pathfinder = circuit->GetPathfinder();
//	CTerrainManager::CorrectPosition(pos);

	CCircuitDef* cdef = unit->GetCircuitDef();
	const float maxSpeed = cdef->GetSpeed() / pathfinder->GetSquareSize() * COST_BASE;
	const int buildDistance = std::max<int>(cdef->GetBuildDistance(), pathfinder->GetSquareSize());
	const AIFloat3& basePos = circuit->GetSetupManager()->GetBasePos();
	// Same cap as the pull: idle builders would otherwise all pick priority repairs (NOW outweighs everything)
	const bool isPrioRepairFull = IsPrioRepairFull(unit);
	const bool isEnergyStalling = IsMexEnergyLow();
	const bool isOpeningComm = IsOpeningComm(unit);  // builder_jobs.opening.comm_energy
	// While metal or energy stalls, no new spending (urgent jobs included): more build power only spreads the stall
	const bool isStalling = economyMgr->IsStalling();
	const bool isOneEach = isStalling && IsStallOneEach();
	const bool isMexOk = isStalling && IsMexInEnergyStall();  // builder_jobs.stall_mex_store
	// Never send the commander into a flee zone, measured at the line the flee stops at; nullptr = flee off.
	// Hide mode's territory test goes with the flee
	const SCommState* commState = GetCommState(unit);
	const CArrivalMap* arrivalMap = GetCommJobMap(unit);
	// A job's metric (travel cost / priority weight) if hide mode allows it and it beats best, else -1
	auto rateJob = [&](const IBuilderTask* candidate, float best) -> float {
		const bool isNow = (candidate->GetPriority() == IBuilderTask::Priority::NOW);
		if ((isNow && !circuit->GetMilitaryManager()->IsEscalationComm() && IsEscalationTask(candidate))  // hiding
			|| (isNow && isPrioRepairFull && (candidate->GetBuildType() == IBuilderTask::BuildType::REPAIR))
			|| !candidate->CanAssignTo(unit)
			|| (isNotReady && !isNow && (candidate->GetBuildDef() != nullptr))
			|| (isStalling && IsStallSpend(economyMgr, candidate, unit, isOneEach, isMexOk)))
		{
			return -1.f;
		}

		// Check time-distance to target first: it's cheaper than the reach and safety tests below
		const AIFloat3& bp = candidate->GetPosition();
		const AIFloat3& buildPos = utils::is_valid(bp) ? bp : pos;
		const float distCost = GetJobTravelCost(query, pathfinder, pos, buildPos, buildDistance);
		if (distCost < 0.f) {
			return -1.f;
		}
		const SJobRank rank = GetJobRank(candidate, isEnergyStalling, nullptr, isOpeningComm);
		float jobMetric = distCost * rank.invWeight;
		if ((arrivalMap != nullptr) && !isNow) {
			jobMetric *= GetCommLateMod(arrivalMap, unit, buildPos);
		}
		CCircuitUnit* target = candidate->GetTarget();
		if ((jobMetric >= best)
			|| ((target == nullptr)  // no far fallback here: jobs beyond the travel caps are skipped
				&& ((distCost >= MAX_TRAVEL_SEC * maxSpeed) || (distCost >= rank.travelSec * maxSpeed))))
		{
			return -1.f;
		}

		// Don't start a chase: the target is driving away from this builder; cheaper than the reach and safety tests below
		if (IsRepairTargetFleeing(candidate, unit, pos) || !IsCommJobSafe(commState, buildPos, candidate)) {
			return -1.f;
		}

		if (isNow) {
			// Disregard safety (unless configured for priority repair)
			if (!terrainMgr->CanReachAt(unit, buildPos, cdef->GetBuildDistance())  // ensure that path always exists
				|| IsUnsafePrioRepair(candidate, unit, buildPos))
			{
				return -1.f;
			}

		} else {

			if (((sqMaxBaseRange > 0.f) && (basePos.SqDistance2D(buildPos) > sqMaxBaseRange))  // optional cap
				|| ((commState != nullptr) && !IsCommTerritory(unit, buildPos))  // allied strength outweighs the enemy's there
				|| !terrainMgr->CanReachAtSafe(unit, buildPos, cdef->GetBuildDistance())  // ensure that path always exists
				|| (inflMap->GetInfluenceAt(buildPos) < -INFL_EPS))  // safety check
			{
				return -1.f;
			}
		}

		return ((target == nullptr) || IsWorthTrip(candidate, distCost, maxSpeed)) ? jobMetric : -1.f;
	};
	auto pickJob = [&]() {
		const IBuilderTask* pick = nullptr;
		float metric = std::numeric_limits<float>::max();
		for (const std::set<IBuilderTask*>& tasks : buildTasks) {
			for (const IBuilderTask* candidate : tasks) {
				const float jobMetric = rateJob(candidate, metric);
				if (jobMetric >= 0.f) {
					pick = candidate;
					metric = jobMetric;
				}
			}
		}
		return pick;
	};
	const IBuilderTask* task = pickJob();
	if ((arrivalMap != nullptr) && (task != nullptr) && circuit->IsDebugLog()) {  // for the log: the pick without it
		const CArrivalMap* map = std::exchange(arrivalMap, nullptr);
		circuit->GetMilitaryManager()->NoteCommJob(pickJob() != task);
		arrivalMap = map;
	}

	if ((task == nullptr) &&
		((unit->GetTask()->GetType() != IUnitTask::Type::BUILDER) || (static_cast<IBuilderTask*>(unit->GetTask())->GetBuildType() != IBuilderTask::BuildType::GUARD)))
	{
		// No factory guard (it held the commander there for a minute). A mex search of its own first (the economy's
		// search above runs once a second per cluster, so it may not have been this one's turn), taken only as the
		// loop above takes a job; one it won't take stays queued for constructors. Then reclaim nearby, safe and
		// inside the hide range, else patrol where it stands, which helps any frame in reach and asks again in 5 s
		IBuilderTask* mex = economyMgr->UpdateMexTasks(pos, unit);
		if ((mex != nullptr) && (rateJob(mex, std::numeric_limits<float>::max()) >= 0.f)) {
			return mex;
		}
		task = economyMgr->UpdateReclaimTasks(pos, unit, true);
		if ((task != nullptr) && (!IsCommJobSafe(commState, task->GetPosition())
			|| ((sqMaxBaseRange > 0.f) && (basePos.SqDistance2D(task->GetPosition()) > sqMaxBaseRange))))
		{
			task = nullptr;  // left queued for constructors
		}
		if (task == nullptr) {
			task = EnqueuePatrol(IBuilderTask::Priority::LOW, pos, .0f, FRAMES_PER_SEC * 5);
		}
	}

	return const_cast<IBuilderTask*>(task);
}

const IBuilderTask* CBuilderManager::PickBuilderJob(CCircuitUnit* unit, const CQueryCostMap* query, const IBuilderTask* ecoTask,
		bool isByArrival)
{
	CThreatMap* threatMap = circuit->GetThreatMap();
	const IBuilderTask* task = ecoTask;
	const int frame = circuit->GetLastFrame();
	const AIFloat3 pos = unit->GetPos(frame);

	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	const bool isNotReady = !economyMgr->IsExcessed();  // rarely true with excess -1 (economy.json); stalls are below
	// While metal or energy stalls, no new spending (urgent jobs included): more build power only spreads the stall
	const bool isStalling = economyMgr->IsStalling();
	const bool isOneEach = isStalling && IsStallOneEach();
	const bool isMexOk = isStalling && IsMexInEnergyStall();  // builder_jobs.stall_mex_store

	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	CInfluenceMap* inflMap = circuit->GetInflMap();
	CPathFinder* pathfinder = circuit->GetPathfinder();
//	CTerrainManager::CorrectPosition(pos);

	CCircuitDef* cdef = unit->GetCircuitDef();
	const float maxSpeed = cdef->GetSpeed() / pathfinder->GetSquareSize() * COST_BASE;
	const float maxThreat = threatMap->GetUnitThreat(unit);
	const int buildDistance = std::max<int>(cdef->GetBuildDistance(), pathfinder->GetSquareSize());
	float metric = std::numeric_limits<float>::max();
	// Jobs beyond their priority's travel cap (economy.builder_jobs.travel) only count when nothing is within its cap,
	// so a far mex still gets built when it is the only work, but never beats nearby work
	const IBuilderTask* farTask = nullptr;
	float farMetric = std::numeric_limits<float>::max();
	// Same cap as the pull: idle builders would otherwise all pick priority repairs (NOW outweighs everything)
	const bool isPrioRepairFull = IsPrioRepairFull(unit);
	const bool isEnergyStalling = IsMexEnergyLow();
	const bool isOpeningComm = IsOpeningComm(unit);  // builder_jobs.opening.comm_energy
	// Never send the commander into a flee zone, measured at the line the flee stops at; nullptr = flee off
	const SCommState* commState = GetCommState(unit);
	const CArrivalMap* arrivalMap = isByArrival ? GetCommJobMap(unit) : nullptr;
	// Escalation jobs: up to escalation.builder_share of our build power (the rest keeps the economy going), no
	// commander unless escalation.comm. One already on such a job (hidden from its power now) may stay
	const bool isEscalationFree = escalationTasks.empty() || (unit->GetTask()->GetType() == IUnitTask::Type::BUILDER
			&& IsEscalationTask(static_cast<IBuilderTask*>(unit->GetTask())));
	const bool isEscalationOff = !isEscalationFree
			&& ((cdef->IsRoleComm() && !circuit->GetMilitaryManager()->IsEscalationComm()) || IsEscalationFull(unit, false));
	// Singus within singu_share of that: they sit closer to base workers and would fill the share first
	const bool isEscSinguOff = !isEscalationFree && !isEscalationOff && IsEscalationFull(unit, true);
	// builder_jobs.near_mex: a mex job this near outranks all but NOW jobs
	const AIFloat3* nearMexPos = PrepareNearMex(unit, pos, isByArrival) ? &pos : nullptr;
	for (const std::set<IBuilderTask*>& tasks : buildTasks) {
		for (const IBuilderTask* candidate : tasks) {
			const bool isNow = (candidate->GetPriority() == IBuilderTask::Priority::NOW);
			// Escalation jobs are free of the stall rule and the priority repair cap: the factories are idle for them
			const bool isEscalation = isNow && IsEscalationTask(candidate);
			if (isEscalation && (isEscalationOff || (isEscSinguOff && IsEscalationSingu(candidate)))) {
				continue;
			}
			if ((isNow && !isEscalation && isPrioRepairFull && (candidate->GetBuildType() == IBuilderTask::BuildType::REPAIR))
				|| !candidate->CanAssignTo(unit)
				|| (isNotReady && !isNow
					&& (candidate->GetBuildDef() != nullptr)
					&& !economyMgr->IsIgnoreStallingPull(candidate))
				|| (isStalling && !isEscalation && IsStallSpend(economyMgr, candidate, unit, isOneEach, isMexOk)))
			{
				continue;
			}

			// Check time-distance to target first: it's cheaper than the reach and safety tests below
			const AIFloat3& bp = candidate->GetPosition();
			const AIFloat3& buildPos = utils::is_valid(bp) ? bp : pos;
			const float distCost = GetJobTravelCost(query, pathfinder, pos, buildPos, buildDistance);
			if (distCost < 0.f) {
				continue;
			}
			const SJobRank rank = GetJobRank(candidate, isEnergyStalling, nearMexPos, isOpeningComm);
			float jobMetric = distCost * rank.invWeight;
			if ((arrivalMap != nullptr) && !isNow) {
				jobMetric *= GetCommLateMod(arrivalMap, unit, buildPos);
			}
			const bool isFar = !isNow && (distCost >= rank.travelSec * maxSpeed);
			if (jobMetric >= (isFar ? farMetric : metric)) {
				continue;  // can't beat the best job so far
			}

			// Don't start a chase: the target is driving away from this builder; cheaper than the reach and safety tests below
			if (IsRepairTargetFleeing(candidate, unit, pos)) {
				continue;
			}
			if (!IsCommJobSafe(commState, buildPos, candidate)) {
				continue;
			}

			if (isNow) {
				// Disregard safety (unless configured for priority repair). Escalation jobs keep it, armed or not:
				// a superweapon frame doesn't defend its builders
				if (!terrainMgr->CanReachAt(unit, buildPos, cdef->GetBuildDistance())  // ensure that path always exists
					|| IsUnsafePrioRepair(candidate, unit, buildPos)
					|| (isEscalation && (threatMap->GetThreatAt(buildPos) > maxThreat)
						&& (inflMap->GetInfluenceAt(buildPos) < -INFL_EPS)))
				{
					continue;
				}

			} else {

				CCircuitDef* buildDef = candidate->GetBuildDef();
				const float buildThreat = (buildDef != nullptr) ? buildDef->GetPower() : 0.f;
				if (!terrainMgr->CanReachAt(unit, buildPos, cdef->GetBuildDistance())  // ensure that path always exists
					|| (((buildThreat < THREAT_MIN) && (threatMap->GetThreatAt(buildPos) > maxThreat))
						&& (inflMap->GetInfluenceAt(buildPos) < -INFL_EPS)))  // safety check
				{
					continue;
				}
			}

			if (isFar) {
				farTask = candidate;
				farMetric = jobMetric;
			} else if ((candidate->GetTarget() == nullptr) || IsWorthTrip(candidate, distCost, maxSpeed)) {
				task = candidate;
				metric = jobMetric;
			}
		}
	}

	if (task == nullptr) {
		task = farTask;
	}
	return task;
}

IBuilderTask* CBuilderManager::MakeBuilderTask(CCircuitUnit* unit, const CQueryCostMap* query)
{
	circuit->GetThreatMap()->SetThreatType(unit);
	const AIFloat3 pos = unit->GetPos(circuit->GetLastFrame());
	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	const IBuilderTask* ecoTask = economyMgr->MakeEconomyTasks(pos, unit);
	const bool isNotReady = !economyMgr->IsExcessed();
	const bool isStalling = economyMgr->IsStalling();
	const IBuilderTask* task = PickBuilderJob(unit, query, ecoTask, true);
	if (circuit->IsDebugLog() && (task != nullptr) && (GetCommJobMap(unit) != nullptr)) {  // the pick without it
		circuit->GetMilitaryManager()->NoteCommJob(PickBuilderJob(unit, query, ecoTask, false) != task);
	}
	const SCommState* commState = GetCommState(unit);
	// choke.radar.enable: a builder between jobs builds a radar nearby first, unless a NOW job waits for it
	if ((unit->GetTask() == idleTask) && ((task == nullptr) || (task->GetPriority() != IBuilderTask::Priority::NOW))) {
		IBuilderTask* radar = circuit->GetMilitaryManager()->GetSensorPlanner()->MakeRadarTask(unit,
				[this, commState](const AIFloat3& spot) { return IsCommJobSafe(commState, spot); });
		// A HIGH one (the opening's) waits in the queue and ranks by walk like any job, unless there's nothing else to do
		if ((radar != nullptr) && ((task == nullptr) || (radar->GetPriority() == IBuilderTask::Priority::NOW))) {
			return radar;
		}
	}
	if (task == nullptr) {
		if ((unit->GetTask() != idleTask) || isNotReady) {
			return nullptr;  // current task is in danger or unreachable
		}
		if (!IsCommJobSafe(commState, pos)) {
			return nullptr;  // a builder with the flee on makes no job where it stands inside a flee zone
		}
		// Stalling: no new building from an idle constructor, only reclaim anywhere on the map
		task = isStalling ? economyMgr->UpdateReclaimTasks(pos, unit, false) : CreateBuilderTask(pos, unit);
	}

	return const_cast<IBuilderTask*>(task);
}

IBuilderTask* CBuilderManager::CreateBuilderTask(const AIFloat3& position, CCircuitUnit* unit)
{
	CEconomyManager* ecoMgr = circuit->GetEconomyManager();
	// With nothing to do it patrols, and looks again after that (economy.builder_jobs.opening.patrol_sec in the opening)
	const int patrolFrames = ecoMgr->IsOpening() ? openingPatrolFrames : FRAMES_PER_SEC * 20;
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	if (terrainMgr->IsZoneAlly(position)) {
		return EnqueuePatrol(IBuilderTask::Priority::LOW, position, .0f, patrolFrames);
	}

	// A commander past jobs.time queues no energy it won't take (a vent it may still build). Never a stall fix here:
	// a stalling builder reclaims instead (MakeBuilderTask)
	const bool isEnergyOff = IsCommKindOff(unit, IBuilderTask::BuildType::ENERGY);
	IBuilderTask* task = isEnergyOff ? ecoMgr->UpdateGeoTasks(position, unit) : ecoMgr->UpdateEnergyTasks(position, unit);
	if (task != nullptr) {
		return task;
	}
	task = ecoMgr->UpdateReclaimTasks(position, unit, isEnergyOff);  // a commander: near only (travel by metal left)
//	if (task != nullptr) {
//		return task;
//	}

	// FIXME: Eco rules. It should never get here
	CCircuitDef* buildDef/* = nullptr*/;
	const float metalIncome = std::min(ecoMgr->GetAvgMetalIncome(), ecoMgr->GetAvgEnergyIncome()) * ecoMgr->GetEcoFactor();
	if (metalIncome < super.minIncome) {
		if (isEnergyOff) {  // no cheap energy either: nothing dedups it, it would be queued anew every idle pass
			// The reclaim job instead, outside flee zones as MakeCommTask's; an unsafe one stays for constructors
			const bool isSafe = (task != nullptr) && IsCommJobSafe(GetCommState(unit), task->GetPosition());
			return isSafe ? task : EnqueuePatrol(IBuilderTask::Priority::LOW, position, .0f, patrolFrames);
		}
		float energyMake;
		buildDef = ecoMgr->GetLowEnergy(position, energyMake);
		if (buildDef == nullptr) {  // position can be in danger
			buildDef = ecoMgr->GetDefaultDef();
		}
		if ((buildDef != nullptr) && (buildDef->GetCount() < 10) && buildDef->IsAvailable(circuit->GetLastFrame())) {
			task = ecoMgr->EnqueueCheapEnergy(buildDef, position, unit, IBuilderTask::Priority::NORMAL, SQUARE_SIZE * 32.0f);
			if (task != nullptr) {
				return task;
			}
		}
	} else {
		CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
		buildDef = militaryMgr->GetBigGunDef();
		const std::set<IBuilderTask*>& tasks = GetTasks(IBuilderTask::BuildType::BIG_GUN);
		// A gun with no grid of enough energy in reach would stand unpowered: draw again among the ones that can be
		// powered, and keep that choice. A queued gun is never dropped for it
		if (tasks.empty() && (buildDef != nullptr) && !militaryMgr->IsBigGunPowerable(buildDef)) {
			militaryMgr->DiceBigGun();
			buildDef = militaryMgr->GetBigGunDef();
			if ((buildDef != nullptr) && !militaryMgr->IsBigGunPowerable(buildDef)) {
				buildDef = nullptr;
			}
		}
		if ((buildDef != nullptr) && (buildDef->GetCostM() < super.maxTime * metalIncome)) {
			if (tasks.empty()) {
				// Big energy first (porcupine.superweapon.energy_first): only a new one waits, one under way is finished
				// builder_jobs.big_assist: not while a frame of one stands, ours or an ally's near
				if (buildDef->IsAvailable(circuit->GetLastFrame()) && IsSuperEnergyReady() && militaryMgr->IsNeedBigGun(buildDef)
					&& !IsBigUnderWay(buildDef, IBuilderTask::BuildType::BIG_GUN))
				{
					return EnqueueBigGun(IBuilderTask::Priority::NORMAL, buildDef, militaryMgr->GetBigGunPos(buildDef));
				}
			} else {
				return *tasks.begin();
			}
		}
	}

	return EnqueuePatrol(IBuilderTask::Priority::LOW, position, .0f, patrolFrames);
}

bool CBuilderManager::IsSuperEnergyReady() const
{
	// Big energy first, up to the def's energy limit: one the planner never builds (not in this map type's list,
	// limit 0) or we can't build yet (tech, unit limit) doesn't hold superweapons back
	const int frame = circuit->GetLastFrame();
	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	for (const auto& kv : super.energyFirst) {
		const int count = std::min(kv.second, economyMgr->GetEnergyLimit(kv.first));
		if ((kv.first->GetCount() < count) && kv.first->IsAvailable(frame)) {
			return false;
		}
	}
	return true;
}

void CBuilderManager::PromoteEscalation(IBuilderTask* task)
{
	if (task->GetPriority() != IBuilderTask::Priority::NOW) {
		task->ChangePriority(IBuilderTask::Priority::NOW);
	}
	escalationTasks.insert(task);
}

IBuilderTask* CBuilderManager::AssistEscalationFrame(CAllyUnit* frame)
{
	// Ours with a job of ours on it: raise that job
	CCircuitUnit* own = circuit->GetTeamUnit(frame->GetId());
	if (own != nullptr) {
		auto it = unfinishedUnits.find(own);
		if (it != unfinishedUnits.end()) {
			PromoteEscalation(it->second);
			return it->second;
		}
	}
	// An ally's frame (or ours that no job builds): assist it
	IBuilderTask* task = GetFrameRepair(frame, IBuilderTask::Priority::NOW);
	PromoteEscalation(task);
	return task;
}

bool CBuilderManager::IsEscalationSingu(const IBuilderTask* task) const
{
	const CCircuitDef* singuDef = circuit->GetMilitaryManager()->GetEscalationSingu();
	return (singuDef != nullptr) && (task->GetBuildDef() != nullptr) && (task->GetBuildDef()->GetId() == singuDef->GetId());
}

bool CBuilderManager::IsEscalationFull(CCircuitUnit* unit, bool isSingu) const
{
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	float share = militaryMgr->GetEscalationBuilderShare();
	if (isSingu) {
		share *= militaryMgr->GetEscalationSinguShare();
	} else if (circuit->GetEconomyManager()->IsMetalFull()) {
		// Metal overflowing: the rest of the builders can't spend it, more on the superweapon can (factories stay
		// paused). One that joined may stay on after it drains (isEscalationFree), so this doesn't flicker
		share = 1.f;
	}
	float power = 0.f;
	for (const IBuilderTask* task : escalationTasks) {
		if (!isSingu || IsEscalationSingu(task)) {
			power += task->GetBuildPower();
		}
	}
	// The first builder always may: a job nobody takes would only wait out its timeout
	return (power > 0.f) && (power + unit->GetBuildSpeed() > buildPower * share);
}

IBuilderTask* CBuilderManager::StartEscalation(int kind)
{
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	if (kind == 0) {
		if (!IsSuperEnergyReady()) {  // big energy first (porcupine.superweapon.energy_first); its singus go ahead
			return nullptr;
		}
		SEscProject& project = escProjects[kind];
		const bool isFrontOk = !project.isFrontStale;
		CCircuitDef* superDef = militaryMgr->DiceEscalationSuper(isFrontOk);
		if (superDef == nullptr) {
			return nullptr;
		}
		if (IsBigUnderWay(superDef, IBuilderTask::BuildType::BIG_GUN)) {
			return nullptr;  // builder_jobs.big_assist: one stuck here (not lost) still counts; the next update dices again
		}
		if (militaryMgr->IsEscalationFront(superDef)) {
			project.isFrontStale = false;  // retried once as the rest
		}
		return EnqueueBigGun(IBuilderTask::Priority::NOW, superDef, militaryMgr->GetEscalationSuperPos(superDef, isFrontOk));
	}
	CCircuitDef* singuDef = militaryMgr->GetEscalationSingu();
	return ((singuDef == nullptr) || !singuDef->IsAvailable(circuit->GetLastFrame())
			|| IsBigUnderWay(singuDef, IBuilderTask::BuildType::ENERGY)) ? nullptr
			: circuit->GetEconomyManager()->EnqueueEscalationEnergy(singuDef);
}

void CBuilderManager::UpdateEscalation(bool isOn)
{
	CAllyTeam* allyTeam = circuit->GetAllyTeam();
	const int aiId = circuit->GetSkirmishAIId();
	if (!isOn) {
		for (IBuilderTask* task : escalationTasks) {
			task->ChangePriority(IBuilderTask::Priority::NORMAL);
		}
		escalationTasks.clear();
		escIdleSince.clear();
		for (int kind = 0; kind < ESC_KINDS; ++kind) {
			allyTeam->ReleaseEscalation(kind, aiId);
		}
		isEscalationBusy = false;
		return;  // start timers kept: back on soon, a timer that ran out starts at once
	}

	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	CCircuitDef* singuDef = militaryMgr->GetEscalationSingu();
	const int frame = circuit->GetLastFrame();
	// Kind of an escalation def: 0 superweapon, 1 singu, -1 neither
	auto getKind = [militaryMgr, singuDef](const CCircuitDef* cdef) {
		if (cdef == nullptr) {
			return -1;
		}
		if (militaryMgr->IsEscalationSuper(cdef)) {
			return 0;
		}
		return ((singuDef != nullptr) && (cdef->GetId() == singuDef->GetId())) ? 1 : -1;
	};

	// Per kind: held = something of it exists (no new start); live = work is going on (factories pause, claim)
	const int staleFrames = militaryMgr->GetEscalationStaleFrames();
	std::array<bool, ESC_KINDS> isHeld = {false, false};
	std::array<bool, ESC_KINDS> isLive = {false, false};
	std::array<bool, ESC_KINDS> isOwnLive = {false, false};  // a job of ours not placed yet: the claim covers it

	// Allied (ours included) frames being built: raise our job on it, or assist it. Live while its progress went up in
	// the last escalation.stale s, or our builders are on it: ZK frames don't decay, an abandoned one (under fire,
	// out of reach, given up) would pause factories for good. Still assisted: builders go back once it's safe
	std::map<int, SEscFrame> frames;
	circuit->UpdateFriendlyUnits();
	for (const auto& kv : circuit->GetFriendlyUnits()) {
		CAllyUnit* au = kv.second;
		const int kind = getKind(au->GetCircuitDef());
		if ((kind < 0) || !au->GetUnit()->IsBeingBuilt()) {
			continue;
		}
		IBuilderTask* task = AssistEscalationFrame(au);
		const float progress = au->GetUnit()->GetBuildProgress();
		auto it = escFrames.find(au->GetId());
		SEscFrame info = (it != escFrames.end()) ? it->second : SEscFrame{progress, frame};  // new: live for a while
		if (progress > info.progress) {
			info = {progress, frame};
		}
		frames[au->GetId()] = info;
		const bool isAssisted = !task->GetAssignees().empty();
		if ((frame - info.riseFrame < staleFrames) || isAssisted) {
			isLive[kind] = true;
		}
		// Stuck this long, it no longer blocks a new start (behaviour.json limit still counts it)
		if ((frame - info.riseFrame < staleFrames * ESC_STUCK_STALES) || isAssisted) {
			isHeld[kind] = true;
			escProjects[kind].staleCount = 0;  // a frame stands: the spot works
		}
	}
	escFrames.swap(frames);  // frames finished or gone drop out

	// Our own jobs not placed yet, of either kind (the normal paths can queue them too); a placed one is its frame,
	// above. Live with builders, or for escalation.stale s: escalation jobs keep the threat check, so one in a
	// threatened spot (a front Bertha) would otherwise pause factories until its 300 s timeout. Past that, one
	// escalation started is dropped; one of the normal paths (they often wait for an idle builder) stays, and only
	// blocks a new start until its own timeout
	std::vector<std::pair<IBuilderTask*, int>> staleJobs;
	for (IBuilderTask::BuildType type : {IBuilderTask::BuildType::BIG_GUN, IBuilderTask::BuildType::ENERGY}) {
		for (IBuilderTask* task : GetTasks(type)) {
			const int kind = getKind(task->GetBuildDef());
			if (kind < 0) {
				continue;
			}
			if (task->GetTarget() != nullptr) {
				escIdleSince.erase(task);  // placed: its frame tells (above)
				PromoteEscalation(task);
				continue;
			}
			bool isJobLive = true;
			if (task->GetAssignees().empty()) {
				auto it = escIdleSince.emplace(task, frame).first;
				if (frame - it->second >= staleFrames) {
					if (escStarted.find(task) != escStarted.end()) {
						staleJobs.push_back({task, kind});
						continue;
					}
					isJobLive = false;
				}
			} else {
				escIdleSince.erase(task);
			}
			PromoteEscalation(task);
			isHeld[kind] = true;
			if (isJobLive) {
				isLive[kind] = isOwnLive[kind] = true;
			}
		}
	}
	for (const auto& job : staleJobs) {
		circuit->DLOG("ESCALATION: drop %s, no builder took it", job.first->GetBuildDef()->GetDef()->GetName());
		if ((job.second == 0) && militaryMgr->IsEscalationFront(job.first->GetBuildDef())) {
			escProjects[0].isFrontStale = true;
		}
		++escProjects[job.second].staleCount;
		AbortTask(job.first);  // DequeueTask forgets it in escalationTasks, escIdleSince and escStarted
	}

	isEscalationBusy = false;
	for (int kind = 0; kind < ESC_KINDS; ++kind) {
		SEscProject& project = escProjects[kind];
		// The claim tells allied AIs we hold a live job before its frame shows (a builder may walk a minute to the site)
		if (isOwnLive[kind]) {
			allyTeam->ClaimEscalation(kind, frame, frame + ESC_CLAIM_FRAMES, aiId);
		} else {
			allyTeam->ReleaseEscalation(kind, aiId);
		}
		const bool isClaimed = allyTeam->IsEscalationClaimed(kind, frame, aiId);
		if ((kind == 0) && (isLive[kind] || isClaimed)) {
			isEscalationBusy = true;
		}
		if (isHeld[kind] || isClaimed) {
			project.startFrame = -1;
			project.isLogged = false;
			continue;
		}
		// None under way: start our own after a random wait, longer after jobs that went stale
		if (project.startFrame < 0) {
			const int delay = militaryMgr->RollEscalationDelay() << std::min(project.staleCount, 3);
			project.startFrame = frame + std::min(delay, FRAMES_PER_SEC * 120);
			continue;
		}
		if (frame < project.startFrame) {
			continue;
		}
		IBuilderTask* task = StartEscalation(kind);
		if (task != nullptr) {
			if (kind == 0) {
				isEscalationBusy = true;
			}
			escStarted.insert(task);
			PromoteEscalation(task);
			allyTeam->ClaimEscalation(kind, frame, frame + ESC_CLAIM_FRAMES, aiId);
			circuit->DLOG("ESCALATION: start %s", task->GetBuildDef()->GetDef()->GetName());
			project.startFrame = -1;
			project.isLogged = false;
		} else if (!project.isLogged) {
			circuit->DLOG("ESCALATION: no %s to start (limits, big energy first, or no site or grid)", (kind == 0) ? "superweapon" : "singu");
			project.isLogged = true;
		}
	}
}

void CBuilderManager::AddBuildList(CCircuitUnit* unit)
{
	CCircuitDef* cDef = unit->GetCircuitDef();
	if (cDef->GetCount() > 1) {
		return;
	}

	const std::unordered_set<CCircuitDef::Id>& buildOptions = cDef->GetBuildOptions();
	std::set<CCircuitDef*> buildDefs;
	for (CCircuitDef::Id build : buildOptions) {
		CCircuitDef* cdef = circuit->GetCircuitDef(build);
		if (cdef->GetBuildCount() == 0) {
			buildDefs.insert(cdef);
		}
		cdef->IncBuild();
	}

	if (!buildDefs.empty()) {
		circuit->GetEconomyManager()->AddEnergyDefs(buildDefs);
	}

	// TODO: Same thing with factory, etc.
}

void CBuilderManager::RemoveBuildList(CCircuitUnit* unit)
{
	CCircuitDef* cDef = unit->GetCircuitDef();
	if (cDef->GetCount() > 1) {
		return;
	}

	const std::unordered_set<CCircuitDef::Id>& buildOptions = cDef->GetBuildOptions();
	std::set<CCircuitDef*> buildDefs;
	for (CCircuitDef::Id build : buildOptions) {
		CCircuitDef* cdef = circuit->GetCircuitDef(build);
		cdef->DecBuild();
		if (cdef->GetBuildCount() == 0) {
			buildDefs.insert(cdef);
		}
	}

	if (!buildDefs.empty()) {  // throws exception on set::erase otherwise
		circuit->GetEconomyManager()->RemoveEnergyDefs(buildDefs);
	}

	// TODO: Same thing with factory, etc.
}

void CBuilderManager::Watchdog()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	Resource* metalRes = economyMgr->GetMetalRes();
	// somehow workers get stuck
	for (CCircuitUnit* worker : workers) {
		if (worker->GetTask()->GetType() == IUnitTask::Type::PLAYER) {
			continue;
		}
		Unit* u = worker->GetUnit();
		auto commands = u->GetCurrentCommands();
		// TODO: Ignore workers with idle and wait task? (.. && worker->GetTask()->IsBusy())
		if (commands.empty() && (u->GetResourceUse(metalRes) == .0f) && (u->GetVel() == ZeroVector)) {
			worker->GetTask()->OnUnitMoveFailed(worker);
		}
		utils::free_clear(commands);
	}

	// find unfinished abandoned buildings
	float maxCost = economyMgr->GetMaxBuildSec() * std::min(economyMgr->GetAvgMetalIncome(), buildPower);
	// TODO: Include special units
	for (auto& kv : circuit->GetTeamUnits()) {
		CCircuitUnit* unit = kv.second;
		if (!unit->GetCircuitDef()->IsMobile() &&
			(unfinishedUnits.find(unit) == unfinishedUnits.end()) &&
			(repairedUnits.find(unit->GetId()) == repairedUnits.end()) &&
			(reclaimedUnits.find(unit) == reclaimedUnits.end()))
		{
			Unit* u = unit->GetUnit();
			if (u->IsBeingBuilt()) {
				float maxHealth = u->GetMaxHealth();
				float buildPercent = (maxHealth - u->GetHealth()) / maxHealth;
				CCircuitDef* cdef = unit->GetCircuitDef();
				// builder_jobs.big_assist: a big one is finished, it holds new ones back (IsBigUnderWay)
				if ((cdef->GetBuildTime() * buildPercent < maxCost) || (*cdef == *terraDef) || IsBigDef(cdef)) {
					EnqueueRepair(IBuilderTask::Priority::NORMAL, unit);
				} else {
					EnqueueReclaim(IBuilderTask::Priority::NORMAL, unit);
				}
//			} else if (u->GetHealth() < u->GetMaxHealth()) {
//				EnqueueRepair(IBuilderTask::Priority::NORMAL, unit);
			}
		}
	}
}

void CBuilderManager::UpdateEscort()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	const unsigned maxEscorts = workers.size() * escort.share;
	if (escortTasks.size() >= maxEscorts) {
		return;
	}

	std::set<ISquadTask*> escorted;
	for (IUnitTask* task : escortTasks) {
		escorted.insert(static_cast<CBEscortTask*>(task)->GetSquad());
	}

	const int frame = circuit->GetLastFrame();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	for (IFighterTask::FightType type : IFighterTask::ARMY_TYPES) {
		for (IFighterTask* candy : circuit->GetMilitaryManager()->GetTasks(type)) {
			ISquadTask* squad = static_cast<ISquadTask*>(candy);
			CCircuitUnit* leader = squad->GetLeader();
			if ((leader == nullptr) || (squad->GetAttackPower() < escort.minPower) || (escorted.find(squad) != escorted.end())) {
				continue;
			}

			// Nearest builder that is not busy with urgent or escort work, within range of any group member
			const AIFloat3& pos = leader->GetPos(frame);
			const std::set<CCircuitUnit*>& members = squad->GetAssignees();
			CCircuitUnit* bestWorker = nullptr;
			float minSqDist = SQUARE(escort.range);
			for (CCircuitUnit* worker : workers) {
				IUnitTask* curTask = worker->GetTask();
				if ((!escort.isComm && worker->GetCircuitDef()->IsRoleComm())
					|| !worker->GetCircuitDef()->IsAbleToRepair()
					|| ((curTask->GetType() != IUnitTask::Type::BUILDER) && (curTask->GetType() != IUnitTask::Type::IDLE)))
				{
					continue;
				}
				if (curTask->GetType() == IUnitTask::Type::BUILDER) {
					IBuilderTask* taskB = static_cast<IBuilderTask*>(curTask);
					if ((curTask->GetPriority() == IBuilderTask::Priority::NOW)
						|| (static_cast<int>(curTask->GetPriority()) > escort.maxPriority)
						|| (taskB->GetBuildType() == IBuilderTask::BuildType::REPAIR)
						|| (taskB->GetBuildType() == IBuilderTask::BuildType::GUARD)
						|| IsAtBigWork(worker))
					{
						continue;
					}
				}
				const AIFloat3& workerPos = worker->GetPos(frame);
				float sqDist = pos.SqDistance2D(workerPos);
				for (CCircuitUnit* member : members) {
					sqDist = std::min(sqDist, member->GetPos(frame).SqDistance2D(workerPos));
				}
				if ((sqDist < minSqDist) && terrainMgr->CanReachAt(worker, pos, worker->GetCircuitDef()->GetBuildDistance())) {
					minSqDist = sqDist;
					bestWorker = worker;
				}
			}
			if (bestWorker == nullptr) {
				continue;
			}

			CBEscortTask* task = new CBEscortTask(this, squad);
			buildUpdates.push_back(task);
			escortTasks.insert(task);
			AssignTask(bestWorker, task);
			return;  // one per update
		}
	}
}

/*
 * Commander flee and hide
 */
bool CBuilderManager::IsHomeFight(CCircuitUnit* unit)
{
	// An armed builder near base with a weaker enemy group close by fights. A commander only where it wouldn't flee,
	// with the flee's end margin (1.25x covered; hurt, by itself alone) so a fight it starts doesn't turn into a flee at
	// the first hit; with nowhere better to go it fights anyway
	const AIFloat3& pos = unit->GetPos(circuit->GetLastFrame());
	if ((unit->GetCircuitDef()->GetPower() <= THREAT_MIN)
		|| (pos.SqDistance2D(circuit->GetSetupManager()->GetBasePos()) >= SQUARE(circuit->GetMilitaryManager()->GetBaseDefRange()))
		|| !circuit->GetEnemyManager()->IsEnemyNear(pos, circuit->GetThreatMap()->GetUnitThreat(unit) * 1.5f))
	{
		return false;
	}
	SCommState* state = GetCommState(unit);
	return (state == nullptr) || !state->IsExposed(state->wideZone, COMM_END_COVER_MOD) || !HasCommEscape(unit, state);
}

const CSetupManager::SCommInfo::SJobs* CBuilderManager::GetCommJobs(const CCircuitDef* cdef) const
{
	if (!cdef->IsRoleComm()) {
		return nullptr;
	}
	auto it = commJobs.find(cdef->GetId());
	if (it == commJobs.end()) {
		it = commJobs.emplace(cdef->GetId(), circuit->GetSetupManager()->GetCommJobs(cdef)).first;
	}
	return it->second;
}

bool CBuilderManager::IsWorkerRetreat(CCircuitUnit* unit)
{
	CCircuitDef* cdef = unit->GetCircuitDef();
	const float healthPerc = unit->GetHealthPercent();
	if ((healthPerc <= cdef->GetRetreat()) || unit->IsDisarmed(circuit->GetLastFrame())) {
		return true;
	}
	if ((cdef->IsRoleHeavy() || cdef->IsAttrPrioRepair()) && (healthPerc < 0.9f)) {
		EnqueueRepair(IBuilderTask::Priority::NOW, unit);
	}
	return false;
}

void CBuilderManager::SetWorkerJump(CCircuitUnit* unit) const
{
	CCircuitDef* cdef = unit->GetCircuitDef();
	const CSetupManager::SCommInfo::SJobs* jobs = GetCommJobs(cdef);
	unit->SetAllowedToJump(cdef->IsAbleToJump() && (cdef->IsAttrJump() || ((jobs != nullptr) && (jobs->jumpMinDist >= 0.f))));
}

bool CBuilderManager::IsCommKindOff(const CCircuitUnit* unit, IBuilderTask::BuildType type) const
{
	const CSetupManager::SCommInfo::SJobs* jobs = GetCommJobs(unit->GetCircuitDef());
	return (jobs != nullptr) && (jobs->skipMask & (1u << static_cast<IBuilderTask::BT>(type)))
		&& (circuit->GetLastFrame() >= jobs->frame) && (GetWorkerCount() > 2);
}

bool CBuilderManager::IsCommJobOff(const CCircuitUnit* unit, const IBuilderTask* task) const
{
	const CEconomyManager* economyMgr = circuit->GetEconomyManager();
	return IsCommKindOff(unit, task->GetBuildType()) && !economyMgr->IsStallFix(task)
		&& !economyMgr->IsGeoDef(task->GetBuildDef());
}

bool CBuilderManager::IsCommInDanger(CCircuitUnit* unit)
{
	// Morph start: no uncovered danger (recently seen ones included) within the wide line
	SCommState* state = GetCommState(unit);
	return (state != nullptr) && state->IsExposed(state->allZone, 1.f);
}

void CBuilderManager::AddComm(CCircuitUnit* unit)
{
	// Only builders with the flee on get a state, with their settings looked up once (GetHide reads the def name):
	// a commander's from commander.json hide, other builders' from retreat.builder_flee and builder_flee_margin.
	// Flying builders get none: the dangers and flee spots are for ground units, and they dodge by flying
	CCircuitDef* cdef = unit->GetCircuitDef();
	SCommState state;
	if (cdef->IsRoleComm()) {
		state.hide = circuit->GetSetupManager()->GetHide(cdef);
		if (state.hide == nullptr) {
			return;
		}
		state.cfg = {state.hide->fleeMargin, state.hide->fleeAllyThreat, state.hide->fleeAllyRadius};
		state.attack = circuit->GetSetupManager()->GetCommAttack(cdef);  // commander.json attack (TryCommAttack)
	} else {
		if (cdef->IsAbleToFly()) {
			return;
		}
		state.cfg = builderFlee;
		state.cfg.margin = cdef->GetBuilderFleeMargin(builderFlee.margin);
	}
	if (state.cfg.margin < 0.f) {
		return;
	}
	state.id = unit->GetId();
	state.wideMargin = GetCommWideMargin(state.cfg.margin);
	comms[unit] = state;
}

void CBuilderManager::UpdateCommDangers()
{
	// As ISquadTask::FindFleeDanger: enemies that can act and hit ground or water units (IFighterTask::IsGroundDanger,
	// gunships included), unidentified blips while they move and sit low. Seen: in radar or LOS now; the flee only
	// counts those (the threat map keeps last-known ghosts, which would hold it back for long). Jobs and morph starts
	// also count known enemies gone from radar and LOS within COMM_DANGER_MEMORY, at their last spot, so an enemy at
	// the edge of sight doesn't pull the commander to a job and back; and only jobs count the armed enemy buildings
	// we know of, seen or not (isStatic: no flee runs from them). Rebuilt every COMM_STATE_FRAMES
	const int frame = circuit->GetLastFrame();
	if ((commDangerFrame >= 0) && (frame - commDangerFrame < COMM_STATE_FRAMES)) {
		return;
	}
	commDangerFrame = frame;
	commDangers.clear();
	const CMilitaryManager::SGuardCfg& guard = circuit->GetMilitaryManager()->GetGuardCfg();
	const float minThreat = guard.isSummon ? guard.minThreat : 0.f;
	fleeScars.erase(std::remove_if(fleeScars.begin(), fleeScars.end(),
			[frame](const SFleeScar& scar) { return scar.endFrame <= frame; }), fleeScars.end());
	CMap* map = circuit->GetMap();
	commShields.clear();
	for (auto& kv : circuit->GetEnemyInfos()) {
		CEnemyInfo* enemy = kv.second;
		CCircuitDef* edef = enemy->GetCircuitDef();
		// Commander attack: an area shield we know of, a building's or a mobile one in radar or LOS
		if ((edef != nullptr) && (edef->GetShieldRadius() >= COMM_SHIELD_RADIUS) && !enemy->IsHidden()
			&& (!edef->IsMobile() || enemy->IsInRadarOrLOS()))
		{
			commShields.push_back({enemy->GetId(), enemy->GetPos(), SQUARE(edef->GetShieldRadius())});
		}
		float range;
		bool isSeen = true;
		bool isStatic = false;
		if (IFighterTask::IsGroundDanger(enemy, true, range)) {
			if ((edef == nullptr) && ISquadTask::IsHighBlip(map, enemy->GetPos())) {
				continue;  // a plane
			}
		} else if ((edef != nullptr) && !edef->IsMobile() && edef->IsAttacker() && !enemy->IsHidden()
			&& !enemy->IsBeingBuilt() && (edef->HasAntiLand() || edef->HasAntiWater()))
		{
			range = edef->GetGroundRange();
			isSeen = false;
			isStatic = true;
		} else {
			const int lastSeen = enemy->GetData()->GetLastSeen();
			if (enemy->IsHidden() || enemy->IsInRadarOrLOS() || (enemy->GetCircuitDef() == nullptr)
				|| (lastSeen < 0) || (frame - lastSeen > COMM_DANGER_MEMORY)
				|| !IFighterTask::IsGroundDangerDef(enemy->GetCircuitDef(), true, range))
			{
				continue;
			}
			isSeen = false;
		}
		if ((edef != nullptr) && (edef->GetRawThreat() < minThreat)) {
			continue;  // guard.summon.min_threat: a scout passing by doesn't chase builders off their jobs
		}
		float threat = enemy->GetThreat();
		if ((edef != nullptr) && edef->IsRoleComm() && (commThrMod > 0.f)) {
			threat /= commThrMod;  // quota.thr_mod.comm scales every commander down, ours is the one at risk
		}
		const bool isAir = (edef != nullptr) && edef->IsAbleToFly();
		const bool isComm = (edef != nullptr) && edef->IsRoleComm();
		commDangers.push_back({enemy->GetPos(), range, threat, isAir, isSeen, isStatic, enemy->GetId(), isComm,
				GetEnemyDps(enemy)});
	}
	// Where an unseen mobile attacker hit one of ours from (CCircuitAI::CreateFakeEnemy: by its weapon's range along
	// the hit, for a minute, gone once that spot is in LOS): seen, so the flee, its spots and the jobs keep off it
	// (id -1: no enemy)
	for (CEnemyFake* fake : circuit->GetMapManager()->GetEnemyFakes()) {
		CCircuitDef* edef = fake->GetCircuitDef();
		float range;
		if ((frame < fake->GetTimeout()) && IFighterTask::IsGroundDangerDef(edef, true, range)
			&& (edef->GetRawThreat() >= minThreat))
		{
			commDangers.push_back({fake->GetPos(), range, fake->GetThreat(), edef->IsAbleToFly(), true, false, -1,
					false, 0.f});
		}
	}
}

bool CBuilderManager::IsCommSafe(const AIFloat3& pos, float margin)
{
	UpdateCommDangers();
	for (const SCommDanger& danger : commDangers) {
		if (danger.isSeen && (pos.SqDistance2D(danger.pos) <= SQUARE(danger.range + margin))) {
			return false;
		}
	}
	return true;
}

void CBuilderManager::UpdateCommCovers()
{
	// Mobile armed units that can hit ground or water (not aircraft) and static defences, as ISquadTask::IsFleeCovered,
	// with their cover power, so a cover sum is a plain scan. The list is the one the influence map last refreshed
	// (every few frames): no forced refresh here, which would re-create every allied unit's entry. Rebuilt on demand,
	// at most every COMM_STATE_FRAMES
	const int frame = circuit->GetLastFrame();
	if ((commCoverFrame >= 0) && (frame - commCoverFrame < COMM_STATE_FRAMES)) {
		return;
	}
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	commCoverFrame = frame;
	commCovers.clear();
	for (auto& kv : circuit->GetFriendlyUnits()) {
		CAllyUnit* ally = kv.second;
		CCircuitDef* adef = ally->GetCircuitDef();
		if ((adef == nullptr) || !adef->IsAttacker() || adef->IsAbleToFly()
			|| (adef->IsMobile() ? !(adef->HasAntiLand() || adef->HasAntiWater()) : !IFighterTask::IsStaticDefence(adef)))
		{
			continue;
		}
		const AIFloat3& allyPos = ally->GetPos(frame);
		if (!utils::is_valid(allyPos)) {
			continue;
		}
		const float power = IFighterTask::GetCoverPower(ally);  // 0 for a nanoframe or a unit that died since
		if (power > 0.f) {
			commCovers.push_back({ally->GetId(), allyPos, power, adef});
		}
	}
}

float CBuilderManager::GetCommCover(const AIFloat3& pos, float radius, ICoreUnit::Id skipId, float enough,
		const std::function<bool (const CCircuitDef*)>& isCounted)
{
	UpdateCommCovers();
	const float sqRadius = SQUARE(radius);
	float cover = 0.f;
	for (const SCommCover& ally : commCovers) {
		if ((ally.id != skipId) && (ally.pos.SqDistance2D(pos) <= sqRadius) && (!isCounted || isCounted(ally.def))) {
			cover += ally.power;
			if (cover >= enough) {
				break;
			}
		}
	}
	return cover;
}

CBuilderManager::SCommState* CBuilderManager::GetCommState(CCircuitUnit* unit)
{
	// Every flee, fight, job and morph decision reads the same numbers, refreshed every COMM_STATE_FRAMES
	auto it = comms.find(unit);
	if (it == comms.end()) {
		return nullptr;  // a flying builder, or its flee is off
	}
	SCommState& state = it->second;
	const int frame = circuit->GetLastFrame();
	if ((state.frame >= 0) && (frame - state.frame < COMM_STATE_FRAMES)) {
		return &state;
	}
	state.frame = frame;
	state.nearZone = state.wideZone = state.allZone = state.attackZone = SCommZone();
	state.cover = 0.f;  // dangerPos and isAir stay from the last refresh that saw a danger (see SCommState)
	state.own = IFighterTask::GetCoverPower(unit);
	state.isHurt = state.IsComm() && ((unit->GetHealthPercent() <= unit->GetCircuitDef()->GetRetreat())
			|| unit->IsDisarmed(frame));
	const float margin = state.cfg.margin;
	const AIFloat3& pos = unit->GetPos(frame);
	UpdateCommDangers();
	float minSqDist = std::numeric_limits<float>::max();
	for (const SCommDanger& danger : commDangers) {
		const float sqDist = pos.SqDistance2D(danger.pos);
		if (danger.isStatic || (sqDist > SQUARE(danger.range + state.wideMargin))) {
			continue;  // an enemy building counts for jobs only (IsCommJobSafe)
		}
		state.allZone.Add(danger.threat);
		if (!danger.isSeen) {
			continue;
		}
		state.wideZone.Add(danger.threat);
		if (!danger.isComm) {
			state.attackZone.Add(danger.threat);
		}
		if (sqDist <= SQUARE(danger.range + margin)) {
			state.nearZone.Add(danger.threat);
		}
		if (sqDist < minSqDist) {
			minSqDist = sqDist;
			state.dangerPos = danger.pos;
			state.dangerRange = danger.range;
			state.isAir = danger.isAir;
		}
	}
	if (!state.IsComm()) {
		// guard.summon: with its guard on the job, a builder stays where it is covered at all, as a commander does
		const CMilitaryManager::SGuardCfg& guard = circuit->GetMilitaryManager()->GetGuardCfg();
		state.cfg.allyThreat = (guard.isSummon && circuit->GetMilitaryManager()->IsEscorted(unit))
				? guard.escortedAllyThreat : builderFlee.allyThreat;
	}
	if ((state.allZone.count > 0) && (state.cfg.allyThreat >= 0.f)) {
		// The builder itself included. Enough once it passes the highest bar any check sets. Hurt: itself alone (allies
		// don't stop a focus on it); at its retreat health a flee turns into a retreat for repair (ContinueCommFlee)
		const float enough = state.allZone.threat * COMM_END_COVER_MOD + state.cfg.allyThreat;
		state.cover = state.isHurt ? state.own : GetCommCover(pos, state.cfg.allyRadius, -1, enough);
	}
	return &state;
}

bool CBuilderManager::HasCommEscape(CCircuitUnit* unit, SCommState* state)
{
	// A flee spot (FindCommFleeGoal) outside every seen flee zone and not at its feet; once per state
	if (state->escapeFrame != state->frame) {
		state->escapeFrame = state->frame;
		state->isEscape = FindCommFleeGoal(unit, state->dangerPos, state->isAir, state->wideMargin, state->escapeGoal);
	}
	return state->isEscape;
}

bool CBuilderManager::IsCommCornered(CCircuitUnit* unit, SCommState* state)
{
	return (state != nullptr) && state->IsExposed(state->wideZone, 1.f) && !HasCommEscape(unit, state);
}

bool CBuilderManager::GetCommView(CCircuitUnit* unit, float radius, SCommView& out)
{
	SCommState* state = GetCommState(unit);
	if (state == nullptr) {
		return false;
	}
	out = SCommView();
	out.own = state->own;
	const AIFloat3& pos = unit->GetPos(circuit->GetLastFrame());
	const float sqRadius = SQUARE(radius);
	float minSqDist = std::numeric_limits<float>::max();
	// quota.set_piece: the target of the set piece it is in is no danger for its protect ward (the set piece answers it)
	const CSetPiece* setPiece = circuit->GetMilitaryManager()->GetSetPiece();
	const bool isSetPiece = setPiece->Has(CAttackTask::GetCommAttackOf(unit));
	UpdateCommDangers();
	for (const SCommDanger& danger : commDangers) {
		const float sqDist = pos.SqDistance2D(danger.pos);
		// Not an unseen attacker's mark (id -1): the protect answers what it sees
		if (!danger.isSeen || (danger.id < 0) || (sqDist > sqRadius) || (isSetPiece && setPiece->IsMember(danger.id))) {
			continue;
		}
		out.danger += danger.threat;
		if (danger.isAir) {
			out.airDanger += danger.threat;
		}
		if (sqDist < minSqDist) {
			minSqDist = sqDist;
			out.dangerPos = danger.pos;
			out.dangerRange = danger.range;
		}
	}
	out.isCornered = IsCommCornered(unit, state);
	return true;
}

bool CBuilderManager::IsCommFleeSpot(CCircuitUnit* unit, const AIFloat3& pos)
{
	SCommState* state = GetCommState(unit);
	return (state != nullptr) && circuit->GetTerrainManager()->CanMoveToPos(unit->GetArea(), pos)
			&& IsCommSafe(pos, state->wideMargin);
}

bool CBuilderManager::GetProtectMeet(CCircuitUnit* unit, AIFloat3& outPos) const
{
	// Checked by the protect once a second: picked strong enough with the commander, reached in time, away from the
	// danger and a safe flee spot; kept while it holds 1 / quota.attack_keep_threat of the danger and is reachable
	outPos = circuit->GetMilitaryManager()->GetProtect()->GetMeetingPoint(unit);
	return utils::is_valid(outPos);  // invalid whenever its ward is off, has no turret point, or it is no commander
}

bool CBuilderManager::IsFinishingDefence(CCircuitUnit* unit, const SCommState* state) const
{
	// No metal-stall release: the economy stalls nearly always, and the tower is the builder's cover
	return (state != nullptr) && (state->cornerTask != nullptr) && (unit->GetTask() == state->cornerTask);
}

bool CBuilderManager::IsMetalStalling() const
{
	// Low metal (IsMetalEmpty: under 20% of storage) alone is the usual state of an economy that spends its income
	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	return economyMgr->IsMetalEmpty()
		&& (economyMgr->GetAvgMetalIncome() * 1.2f < economyMgr->GetMetalPull())
		&& (metalPull > economyMgr->GetPullMtoS() * circuit->GetFactoryManager()->GetMetalPull());
}

bool CBuilderManager::IsCommJobSafe(const SCommState* state, const AIFloat3& pos, const IBuilderTask* task)
{
	// Any job for a builder with the flee off (no state). Else outside every flee zone at the wide line (recently
	// seen dangers included), or covered there as a flee would end: allies within flee_ally_radius of the job plus
	// the builder itself reach 1.25x the threat that reaches it.
	// Other builders: a fight-back job is measured at the start line instead, as the old builder safety check let
	// armed builds into threat (the turret or the repaired unit is what makes the spot safe); and a danger any of
	// them fled from in the last BUILDER_SCAR_FRAMES still counts at its spot (fleeScars), at the wide line for
	// every job (so fight-back jobs get the start/stop gap back there), as threatening as then, even unseen
	if (state == nullptr) {
		return true;
	}
	const bool isBuilder = !state->IsComm();
	const bool isFightBack = isBuilder && (task != nullptr) && task->IsFightBack();
	const float line = isFightBack ? state->cfg.margin : state->wideMargin;
	UpdateCommDangers();
	SCommZone zone;
	// A besieged factory's defence (MakeSiegeDefence): into the danger, as a cornered builder's; the scars still count
	const bool isSiege = IsSiegeJob(task);
	for (const SCommDanger& danger : commDangers) {
		if (!isSiege && (pos.SqDistance2D(danger.pos) <= SQUARE(danger.range + line))) {
			zone.Add(danger.threat);
		}
	}
	if (isBuilder) {
		for (const SFleeScar& scar : fleeScars) {
			if (pos.SqDistance2D(scar.pos) <= SQUARE(scar.range + state->wideMargin)) {
				++zone.count;
				zone.threat = std::max(zone.threat, scar.threat);  // not added: its danger is often still in the list
			}
		}
	}
	if (zone.count == 0) {
		return true;
	}
	if (state->isHurt || (state->cfg.allyThreat < 0.f)) {
		return false;  // a hurt commander: no job a danger reaches, whatever its cover
	}
	const float need = zone.threat * COMM_END_COVER_MOD + state->cfg.allyThreat;
	return (state->own >= need)
		|| (state->own + GetCommCover(pos, state->cfg.allyRadius, state->id, need - state->own) >= need);
}

IBuilderTask* CBuilderManager::MakeCommDefence(CCircuitUnit* unit, SCommState* state)
{
	// The defence adds the cover (GetCommCover counts finished static defences) that lets the builder stay.
	// A commander shoots while it builds. One at a time: an unfinished one nearby is helped rather than a new one
	// queued. Not held back while metal is short: the economy stalls nearly always, and the tower is the builder's
	// cover.
	// Other builders also help one started in the danger's flee zone on their side of it (no nearer the danger than
	// they are, and nearer them than the danger), only help or build one that can hit the danger and outranges it
	// from behind them (else none), and keep it as cornerTask, to finish it (StartCommFlee)
	const bool isBuilder = !state->IsComm();
	if (IsBuildingDefence(unit)) {
		return nullptr;
	}
	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = unit->GetPos(frame);
	CCircuitDef* cdef = unit->GetCircuitDef();
	const float buildDist = cdef->GetBuildDistance();
	const AIFloat3& dangerPos = state->dangerPos;
	const bool isAir = state->isAir;
	const bool isWater = circuit->GetTerrainManager()->IsDeepWaterAt(pos);  // MakeDefence's test
	const CCircuitDef::RangeType rangeType = isAir ? CCircuitDef::RangeType::AIR
			: (isWater ? CCircuitDef::RangeType::WATER : CCircuitDef::RangeType::LAND);
	const float minRange = isBuilder ? (state->dangerRange + buildDist * 0.5f) : 0.f;  // placed that far back
	// Shoots the danger: against gunships one that hits air
	auto canHit = [isAir, isWater, rangeType, minRange](const CCircuitDef* ddef) {
		return (ddef != nullptr) && ddef->IsAttacker() && IsHitFor(ddef, isAir, isWater)
			&& (ddef->GetMaxRange(rangeType) >= minRange);
	};
	const float sqDangerDist = pos.SqDistance2D(dangerPos);
	const float sqReach = SQUARE(state->dangerRange + state->cfg.margin);

	IBuilderTask* task = nullptr;
	for (IBuilderTask* t : GetTasks(IBuilderTask::BuildType::DEFENCE)) {
		const float sqTaskDist = t->GetTaskPos().SqDistance2D(pos);
		const float sqTaskDanger = t->GetTaskPos().SqDistance2D(dangerPos);
		const bool isNear = sqTaskDist < SQUARE(buildDist + DEFAULT_SLACK * 2);
		const bool isOnSide = isBuilder && (sqTaskDanger <= sqReach) && (sqTaskDanger >= sqDangerDist)
				&& (sqTaskDist < sqDangerDist);
		if ((isNear || isOnSide) && (!isBuilder || canHit(t->GetBuildDef())) && t->CanAssignTo(unit)) {
			task = t;
			break;
		}
	}

	if (task == nullptr) {
		// Behind the builder, away from the danger, within its build range
		AIFloat3 buildPos = pos;
		AIFloat3 away = pos - dangerPos;
		away.y = 0.f;
		const float len = away.Length2D();
		if (len > 1.f) {
			buildPos += away / len * (buildDist * 0.5f);
		}
		CTerrainManager::CorrectPosition(buildPos);

		// The first one porcupine.land/water lists (its build order) that can hit the danger. turret.same_radius: with
		// one of its type within it of the spot, the next that costs at most CORNER_COST_MAX x the first, so it isn't
		// stuck nanolathing a dear one under fire; with none such, it helps an unfinished one of ours that stood in the
		// way, no nearer the danger than it is; else none
		CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
		CCircuitDef* buildDef = nullptr;
		IBuilderTask* blockJob = nullptr;
		float maxCost = -1.f;
		std::vector<const CCircuitDef*> refused;  // the list repeats defs: each is asked (and logged) once
		for (CCircuitDef* ddef : isWater ? militaryMgr->GetWaterDefenders() : militaryMgr->GetLandDefenders()) {
			if (!ddef->IsAvailable(frame) || !cdef->CanBuild(ddef) || !canHit(ddef)
				|| (std::find(refused.begin(), refused.end(), ddef) != refused.end()))
			{
				continue;
			}
			if (maxCost < 0.f) {
				maxCost = ddef->GetCostM() * CORNER_COST_MAX;
			} else if (ddef->GetCostM() > maxCost) {
				continue;
			}
			const auto same = militaryMgr->RefuseSameTurret(ddef, buildPos, "cornered");
			if (!same) {
				buildDef = ddef;
				break;
			}
			refused.push_back(ddef);
			// Only a job in the queue: ForEachQueuedTower lists chained jobs too, not active yet (a radar's guard
			// tower), and a builder put on one leaves it outside buildTasks and buildUpdates. Stopped there, it was
			// marked dead and later activated into buildTasks, then deleted: the next job pick crashed on it
			if ((blockJob == nullptr) && (same->job != nullptr) && IsInQueue(same->job) && same->job->CanAssignTo(unit)
				&& (same->pos.SqDistance2D(dangerPos) >= sqDangerDist)
				&& circuit->GetTerrainManager()->CanReachAt(unit, same->pos, buildDist))
			{
				blockJob = same->job;
			}
		}
		if (buildDef != nullptr) {
			// Other builders: an unstarted one is dropped soon after the last builder leaves it, not left as a job
			const int timeout = isBuilder ? BUILDER_CORNER_TIMEOUT : ASSIGN_TIMEOUT;
			CMilitaryManager::TurretScope scope(militaryMgr, CMilitaryManager::TurretSpend::CORNERED);
			task = EnqueueTask(IBuilderTask::Priority::HIGH, buildDef, buildPos, IBuilderTask::BuildType::DEFENCE,
							   buildDef->GetCostM(), SQUARE_SIZE * 8.f, true, timeout);
			static_cast<CBDefenceTask*>(task)->SetOffPoints();  // no defence point counts it
		} else if (blockJob != nullptr) {
			task = blockJob;
		} else {
			return nullptr;
		}
	}
	if (isBuilder) {
		state->cornerTask = task;
	}
	return task;
}

bool CBuilderManager::IsCommTerritory(CCircuitUnit* unit, const AIFloat3& pos) const
{
	// The influence map spreads strength about 4x further than weapon reach: a territory test, not a range test.
	// Our ground: allied armed units (the commander's own influence left out) or our buildings and static defence
	// there; with enemy air seen, only the buildings', since bombers never set off the flee
	CInfluenceMap* inflMap = circuit->GetInflMap();
	const float ally = inflMap->GetAllyInflAt(pos) - inflMap->GetMobileArmedInflAt(unit, pos);
	const float enemy = inflMap->GetEnemyInflAt(pos);
	const float defend = inflMap->GetAllyDefendInflAt(pos);
	const bool isOurs = isCommHideAir ? (defend > INFL_EPS) : ((ally > INFL_EPS) || (defend > INFL_EPS));
	return isOurs && (ally >= enemy);
}

bool CBuilderManager::FindCommFleeGoal(CCircuitUnit* unit, const AIFloat3& dangerPos, bool isAir, float margin,
									   AIFloat3& outGoal)
{
	// As ISquadTask::FindFleeGoal (attack/defend groups, else defended clusters; then the base) plus the closest
	// factory and quota.raid_defence's posts that hold defence groups (the raiders chasing it meet the defenders),
	// leaving out spots inside a seen flee zone. Gunships: factory and base only, where anti-air
	// is likely. Other builders skip the groups: one heads on to the front, and the builder would follow it there.
	// false: no such spot, or only one at its feet (cornered)
	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = unit->GetPos(frame);
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	STerrainMapArea* area = unit->GetArea();
	commFleeSpots.clear();
	if (!isAir) {
		CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
		if (unit->GetCircuitDef()->IsRoleComm()) {
			militaryMgr->FillSafePos(unit, commFleeSpots);
		} else {
			militaryMgr->FillStaticSafePos(unit, commFleeSpots);
		}
		militaryMgr->GetRaidDefence()->FillFleeSpots(commFleeSpots);
	}
	CCircuitUnit* factory = circuit->GetFactoryManager()->GetClosestFactory(pos);
	if (factory != nullptr) {
		commFleeSpots.push_back(factory->GetPos(frame));
	}
	commFleeSpots.push_back(circuit->GetSetupManager()->GetBasePos());
	auto it = std::remove_if(commFleeSpots.begin(), commFleeSpots.end(), [&](const AIFloat3& spot) {
		return !terrainMgr->CanMoveToPos(area, spot) || !IsCommSafe(spot, margin);
	});
	commFleeSpots.erase(it, commFleeSpots.end());
	const AIFloat3* goal = IFighterTask::PickFleeSpot(pos, dangerPos, commFleeSpots);
	if ((goal == nullptr) || (pos.SqDistance2D(*goal) < SQUARE(COMM_ESCAPE_MIN))) {
		return false;
	}
	outGoal = *goal;
	// quota.arrival_map.comm_escape: a commander's, if a matching enemy gets there first, the nearest of the others that it
	// gets to before one, the base last. All of them are farther than goal, so none is at its feet
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	const CArrivalMap* map = unit->GetCircuitDef()->IsRoleComm() ? militaryMgr->GetStrategy()->GetRunnerMap(unit) : nullptr;
	if ((map != nullptr) && map->GetConfig().isCommEscape) {
		outGoal = map->PreferFirst(unit, pos, dangerPos, circuit->GetSetupManager()->GetBasePos(), *goal, commFleeSpots,
				true);
		militaryMgr->NoteCommEscape(outGoal != *goal);
	}
	return true;
}

void CBuilderManager::UpdateCommFlee()
{
	// Flee (always on): a seen ground danger within its weapon range + flee_margin and the builder with the allies
	// around can't take it (flee_ally_threat). A health retreat wins
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	for (auto& kv : comms) {
		CCircuitUnit* unit = kv.first;
		if ((unit->GetTask() != nullptr) && kv.second.IsComm()) {
			CheckCommRoute(unit);  // the commander attack's hand-over between the managers
		}
		IUnitTask* task = unit->GetTask();
		if (task == nullptr) {
			continue;
		}
		const IUnitTask::Type type = task->GetType();
		if ((type == IUnitTask::Type::PLAYER) || (type == IUnitTask::Type::NIL)) {
			continue;
		}
		if (type != IUnitTask::Type::RETREAT) {
			SCommState* state = GetCommState(unit);
			StartCommFlee(unit, state);
			// The flee declined (the task stands): a commander may attack (commander.json attack), every 2 s
			if (state->IsComm() && (unit->GetTask() == task) && (++state->attackTick % COMM_ATTACK_TICKS == 0)) {
				TryCommAttack(unit, state);
			}
		} else if (static_cast<CRetreatTask*>(task)->IsFlee()) {
			ContinueCommFlee(unit, static_cast<CRetreatTask*>(task), GetCommState(unit));
		}  // else a health retreat
	}
}

void CBuilderManager::StartCommFlee(CCircuitUnit* unit, SCommState* state)
{
	// Flee once an uncovered seen danger reaches it. Cornered (nowhere better to go): it builds a static defence,
	// else stays at it (IsHomeFight lets it fight at home).
	// Other builders finish the defence they were cornered into rather than leave it half-built when the danger
	// moves and opens an escape: only a health retreat takes them off it (metal stalls no longer do)
	// A commander attack's winning duel doesn't (IsCommDuelHeld), nor a besieged factory's defence once at it
	if (!state->IsExposed(state->nearZone, 1.f) || IsCommDuelHeld(unit, false) || IsAtSiegeJob(unit)) {
		return;
	}
	if (IsFinishingDefence(unit, state)) {
		return;
	}
	const int frame = circuit->GetLastFrame();
	// quota.protect: our commander flees to the meeting point (turrets that hold the danger with it); standing at it
	// already, it stays and fights there with them, and cornered there it still builds its defence, beside them
	AIFloat3 meetPos;
	const bool isMeet = GetProtectMeet(unit, meetPos);
	const bool isAtMeet = isMeet && circuit->GetMilitaryManager()->GetProtect()->IsAtMeetingPoint(unit, unit->GetPos(frame));
	if ((!isMeet || isAtMeet) && !HasCommEscape(unit, state)) {
		IBuilderTask* defence = MakeCommDefence(unit, state);
		if (defence != nullptr) {
			CAttackTask* attack = CAttackTask::GetCommAttackOf(unit);
			if (attack != nullptr) {
				attack->EndComm(CommEnd::FLEE);  // cornered: its defence
			}
			AssignTask(unit, defence);
		}
		return;
	}
	if (isAtMeet) {
		return;
	}
	// A commander upgrade is a combat morph in Zero-K: it goes on while the commander moves, so it isn't stopped
	// (stopping refunds only 2/3 of the metal spent)
	CRetreatTask* flee = EnqueueRetreat();
	flee->SetFlee(isMeet ? meetPos : state->escapeGoal, frame);
	CAttackTask* attack = CAttackTask::GetCommAttackOf(unit);
	if (attack != nullptr) {
		attack->EndComm(CommEnd::FLEE);  // the commander attack ends: its log line and cooldown say why
	}
	AssignTask(unit, flee);
	state->fleeFrom = unit->GetPos(frame);  // turret.after_flee: the turret goes where it was raided
	state->isFleeAir = state->isAir;
	state->turretAskFrame = -1;
	if (!state->IsComm()) {
		fleeScars.push_back({state->dangerPos, state->dangerRange, state->nearZone.threat, frame + BUILDER_SCAR_FRAMES});
	}
	LogFlee(unit, "start", state);
}

void CBuilderManager::ContinueCommFlee(CCircuitUnit* unit, CRetreatTask* retreat, SCommState* state)
{
	// Keeps going for COMM_FLEE_MIN_FRAMES at least, till nothing seen within COMM_DANGER_MEMORY is within the wide
	// line or it is covered 1.25x at the flee goal. Hurt on the way: a plain retreat for repair from there
	if (unit->GetHealthPercent() < unit->GetCircuitDef()->GetRetreat()) {
		retreat->StopFlee(unit);
		LogFlee(unit, "end: hurt", state);
		return;
	}
	if (circuit->GetLastFrame() < retreat->GetFleeFrame() + COMM_FLEE_MIN_FRAMES) {
		return;
	}
	// Ends on recently seen dangers too, as jobs: an enemy stepping out of sight doesn't end it mid-way
	if ((state->allZone.count == 0) || (retreat->IsArrived() && state->IsCovered(state->allZone.threat, COMM_END_COVER_MOD))) {
		retreat->EndFlee(unit);  // back to work: jobs stay out of uncovered flee zones
		LogFlee(unit, (state->allZone.count == 0) ? "end: clear" : "end: covered", state);
		state->turretAskFrame = circuit->GetLastFrame();  // turret.after_flee: UpdateTurrets takes it up
		return;
	}
	const AIFloat3& goal = retreat->GetFleeGoal();
	// quota.protect: on to the meeting point while there is one (the protect keeps it). Arrived there with no escape
	// left: the flee ends, so UpdateCommFlee's next pass builds the emergency defence beside the turrets
	AIFloat3 meetPos;
	if (GetProtectMeet(unit, meetPos)) {
		if (meetPos.SqDistance2D(goal) > SQUARE(DEFAULT_SLACK)) {
			retreat->Redirect(unit, meetPos);
		} else if (retreat->IsArrived() && !HasCommEscape(unit, state)) {
			retreat->EndFlee(unit);
			LogFlee(unit, "end: cornered at the meeting point", state);
		}
		return;
	}
	if (IsCommSafe(goal, state->wideMargin)) {
		return;
	}
	if (!HasCommEscape(unit, state)) {
		if (retreat->IsArrived()) {
			retreat->EndFlee(unit);  // nowhere better to go (e.g. a turret reaches every spot): build or fight here
			LogFlee(unit, "end: cornered", state);
		}
	} else if (state->escapeGoal.SqDistance2D(goal) > SQUARE(DEFAULT_SLACK)) {
		retreat->Redirect(unit, state->escapeGoal);
	}
}

bool CBuilderManager::IsTurretJobSafe(CCircuitUnit* unit, const AIFloat3& pos, const IBuilderTask* task)
{
	return IsCommJobSafe(GetCommState(unit), pos, task);
}

void CBuilderManager::UpdateTurrets()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	circuit->GetMilitaryManager()->UpdateTurretBudget();  // porcupine.budget: accrues, and logs once a minute
	CTurretPicker* picker = circuit->GetMilitaryManager()->GetTurretPicker();
	const CTurretPicker::SConfig& cfg = picker->GetConfig();
	if (!picker->IsAnyCaller()) {
		return;  // switched off live (choke_overlay set)
	}
	const int frame = circuit->GetLastFrame();
	for (auto it = turretCooldowns.begin(); it != turretCooldowns.end();) {
		it = (it->second <= frame) ? turretCooldowns.erase(it) : std::next(it);
	}
	auto isCooling = [this](const CCircuitUnit* unit) {
		return turretCooldowns.find(unit->GetId()) != turretCooldowns.end();
	};
	// No metal-stall skip: an economy that spends its income stalls nearly always, and the turret account
	// (porcupine.budget) already holds the picker to its share of income
	bool isOrdered = false;  // one order a second: a group arriving together orders once, the rest help

	// After a flee that ended clear or covered: centred where it started, only defs that hit what it fled from
	for (auto& kv : comms) {
		SCommState& state = kv.second;
		if (state.turretAskFrame < 0) {
			continue;
		}
		if (!cfg.isAfterFlee || (frame < cfg.afterFleeSince * FRAMES_PER_SEC)
			|| (frame - state.turretAskFrame > TURRET_ASK_FRAMES) || !utils::is_valid(state.fleeFrom))
		{
			state.turretAskFrame = -1;
			continue;
		}
		CCircuitUnit* unit = kv.first;
		if (!IsTurretFree(unit) || isCooling(unit)) {
			continue;  // the request waits
		}
		// MakeCommDefence's canHit, without its outrange part: after gunships, only one that hits air
		const bool isAir = state.isFleeAir;
		const bool isWater = circuit->GetTerrainManager()->IsDeepWaterAt(state.fleeFrom);
		auto canHit = [isAir, isWater](const CCircuitDef* d) {
			return IsHitFor(d, isAir, isWater);
		};
		if (TryTurret(unit, state.fleeFrom, canHit, true, "after flee", isOrdered)) {
			state.turretAskFrame = -1;
		}
	}

	UpdateHeavyTurret(isOrdered);  // turret.heavy
	UpdateSweep(CAllyTeam::BigKind::ARTY, isOrdered);  // turret.arty
	UpdateSweep(CAllyTeam::BigKind::SILO, isOrdered);  // turret.silo

	// In the field, the first that holds for a constructor orders. Away from it (a choke, our artillery), it only helps
	// a job near itself too
	if (!(cfg.isNearEnemy || cfg.isShortChoke || cfg.isEnemyLine || cfg.isArtillery)) {
		return;
	}
	std::vector<CCircuitUnit*> builders;
	for (CCircuitUnit* unit : workers) {
		const CCircuitDef* cdef = unit->GetCircuitDef();
		if (cdef->IsMobile() && !cdef->IsAbleToFly() && IsTurretFree(unit) && !isCooling(unit)) {
			builders.push_back(unit);
		}
	}
	if (builders.empty()) {
		return;
	}
	// Near enemy: a known enemy building seen lately within enemy_reach, with no armed ally around; centred on itself
	std::vector<AIFloat3> enemyBuildings;
	if (cfg.isNearEnemy) {
		for (const auto& kv : circuit->GetEnemyInfos()) {
			if (picker->IsEnemyBuilding(kv.second, true)) {
				enemyBuildings.push_back(kv.second->GetPos());
			}
		}
	}
	const float sqReach = SQUARE(cfg.enemyReach);
	auto isCover = [picker](const CCircuitDef* d) {  // mobiles, and statics that defend the field
		return d->IsMobile() || picker->IsDefence(d);
	};
	// Short choke: one of our current line our ground-hitting towers don't cover all of, or that are short of the
	// enemy army outside it (CFrontline, every 10 s). Enemy line: any of it. Each live (settled, no enemy artillery on
	// it: as the picker's C) and defensible (towers can close it), within its reach of the line; centred on its gap
	CChokeMap* chokeMap = circuit->GetChokeMap();
	const CRegionGraph& graph = chokeMap->GetGraph();
	std::vector<int> shortChokes, lineChokes;
	std::vector<bool> isOnEnemyLine;  // enemy_line_budget and no A for a choke on it, whichever caller takes it
	const bool isEarly = circuit->GetMilitaryManager()->IsTurretEarly();  // porcupine.budget.since: near enemy only
	if ((cfg.isShortChoke || cfg.isEnemyLine) && !isEarly) {
		if (chokeMap->IsReady()) {
			isOnEnemyLine.assign(graph.GetChokes().size(), false);
			for (int c : chokeMap->GetEnemyLine()) {
				isOnEnemyLine[c] = true;
			}
			auto isUsable = [&](int c) {
				return (c >= 0) && graph.GetChokes()[c].isDefensible && chokeMap->IsChokeLive(c, frame);
			};
			if (cfg.isShortChoke) {
				for (const CFrontline::SFront& f : circuit->GetMilitaryManager()->GetFrontline()->GetFront()) {
					const int c = graph.FindChoke(f.chokeId);
					if (f.IsShort() && isUsable(c)) {
						shortChokes.push_back(c);
					}
				}
			}
			if (cfg.isEnemyLine) {
				const std::vector<int>& line = chokeMap->GetEnemyLine();
				std::copy_if(line.begin(), line.end(), std::back_inserter(lineChokes), isUsable);
			}
		} else {
			chokeMap->Request();
		}
	}
	// turret.choke_shield: the one in reach that shields the most of our line (an enemy line choke), else the nearest.
	// One that a ground defence of ours or an ally's (finished, being built or queued) holds weighs no shield: within
	// defended_radius of its middle, or with it in range and a clear line. Nor for a while after an order there: for
	// all if it was placed (its builder may die on the way, its turret stand back from the gap), for the builder that
	// asked if it found nothing. So builders aren't all drawn to it past open ones nearer them
	for (auto it = linePauses.begin(); it != linePauses.end();) {
		it = (it->second <= frame) ? linePauses.erase(it) : std::next(it);
	}
	auto isPaused = [&](int c, ICoreUnit::Id unitId) {
		return linePauses.find({graph.GetChokes()[c].id, unitId}) != linePauses.end();
	};
	const CSpotScorer* spotScorer = circuit->GetMilitaryManager()->GetSpotScorer();
	std::optional<std::vector<CSpotScorer::STower>> towers;
	auto isHeld = [&](const AIFloat3& gapPos) {
		AIFloat3 heldPos;
		if (HasTurretDefence(gapPos, cfg.defendedRadius, [](const CCircuitDef* d) { return d->HasAntiLand(); }, heldPos)) {
			return true;
		}
		if (!towers.has_value()) {
			towers = spotScorer->GetTowers();
		}
		return std::any_of(towers->begin(), towers->end(), [&](const CSpotScorer::STower& t) {
			return picker->IsGroundGun(t.def)
				&& (t.pos.SqDistance2D(gapPos) <= SQUARE(t.def->GetMaxRange(CCircuitDef::RangeType::LAND)))
				&& (t.isHighArc || spotScorer->IsClearLine(t.pos, t.emit, gapPos));
		});
	};
	std::map<int, bool> heldAt;  // choke -> held this second
	auto isOpen = [&](int c, const CCircuitUnit* unit) {
		if (isPaused(c, -1) || isPaused(c, unit->GetId())) {
			return false;
		}
		auto it = heldAt.find(c);
		if (it == heldAt.end()) {
			it = heldAt.emplace(c, isHeld(chokeMap->GetCellPos(graph.GetChokes()[c].centre))).first;
		}
		return !it->second;
	};
	auto shieldOf = [&](int c, const CCircuitUnit* unit) {
		const float share = picker->GetShieldShare(c);
		return ((share > 0.f) && isOpen(c, unit)) ? share : 0.f;
	};
	auto nearChoke = [&](const std::vector<int>& list, const CCircuitUnit* unit, const AIFloat3& pos, float reach,
			bool isOpenOnly, bool isAsked) {
		int best = -1;
		float bestShield = 0.f, bestDist = reach;
		for (int c : list) {
			const float dist = graph.GetLineDist(graph.GetChokes()[c], pos.x, pos.z);
			if ((dist > reach) || (isOpenOnly && !isOpen(c, unit)) || (!isAsked && isPaused(c, unit->GetId()))) {
				continue;
			}
			const float shield = shieldOf(c, unit);
			if ((best < 0) || (shield > bestShield) || ((shield == bestShield) && (dist < bestDist))) {
				best = c;
				bestShield = shield;
				bestDist = dist;
			}
		}
		return best;
	};
	// turret.enemy_line_first: the enemy line's open chokes (not held, no order there lately) before the short ones, so a
	// pass we hold, or can't build at, doesn't keep builders from our own line. The rest of the enemy line comes last
	struct SLineCaller {
		const std::vector<int>* chokes;
		float reach;
		const char* caller;
		bool isOpenOnly;
		bool isAsked;  // false: not a choke that this builder found nothing at, or left, lately
	};
	std::vector<SLineCaller> lines;
	if (cfg.isEnemyLineFirst) {
		lines.push_back({&lineChokes, cfg.enemyLineReach, "enemy line", true, false});
	}
	lines.push_back({&shortChokes, cfg.shortChokeReach, "short choke", false, true});
	lines.push_back({&lineChokes, cfg.enemyLineReach, "enemy line", false, !cfg.isEnemyLineFirst});
	const float lineBudget = utils::clamp(cfg.enemyLineBudget, 0.f, 1.f);  // x the balance the account must hold
	// An enemy line choke's budget: lineBudget / (1 + its shield share of turret.choke_cap, at most 1), so a pass that
	// shields a cap's worth of our line asks the account for half as much, and is charged half. Not one held already
	auto lineBudgetAt = [&](int c, const CCircuitUnit* unit) {
		return lineBudget / (1.f + shieldOf(c, unit));
	};
	// Artillery: ours shooting a target in range (an artillery unit; an engaged anti-heavy squad with a unit in range,
	// not mines or aircraft), only a building in anti-heavy mode; centred on it (a squad: its leader), unless a turret
	// that hits ground (ours or an ally's, being built or queued too) stands within defended_radius of it
	std::vector<AIFloat3> artillery;
	if (cfg.isArtillery && !isEarly) {
		CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
		auto isBuilding = [](const CEnemyInfo* e) {
			return (e != nullptr) && (e->GetCircuitDef() != nullptr) && !e->GetCircuitDef()->IsMobile();
		};
		for (const IFighterTask* t : militaryMgr->GetTasks(IFighterTask::FightType::ARTY)) {
			const CArtilleryTask* arty = static_cast<const CArtilleryTask*>(t);
			if (!t->GetAssignees().empty() && (arty->GetAhActivity() == CMilitaryManager::AhNote::ENGAGE)
				&& (!arty->IsAntiHeavy() || isBuilding(arty->GetTarget())))
			{
				artillery.push_back((*t->GetAssignees().begin())->GetPos(frame));
			}
		}
		for (const IFighterTask* t : militaryMgr->GetTasks(IFighterTask::FightType::AH)) {
			const CAntiHeavyTask* ah = static_cast<const CAntiHeavyTask*>(t);
			if (ah->IsAttacking() && isBuilding(ah->GetTarget())) {
				artillery.push_back(ah->GetLeader()->GetPos(frame));
			}
		}
	}
	const float sqArtilleryReach = SQUARE(cfg.artilleryReach);
	auto isGround = [](const CCircuitDef* d) { return d->HasAntiLand(); };

	for (CCircuitUnit* unit : builders) {
		const AIFloat3& pos = unit->GetPos(frame);
		if (std::any_of(enemyBuildings.begin(), enemyBuildings.end(), [&](const AIFloat3& b) {
				return b.SqDistance2D(pos) <= sqReach;
			})
			// allied power around (a finished picker turret counts; a Claw minefield or an Antinuke doesn't)
			&& (GetCommCover(pos, cfg.allyRadius, unit->GetId(), INFL_EPS, isCover) <= 0.f))
		{
			TryTurret(unit, pos, nullptr, false, "near enemy", isOrdered, 1.f, false);  // no A: it goes for the enemy
			continue;
		}
		if (isEarly) {
			continue;
		}
		auto tryLines = [&]() {
			const bool isHidden = unit->GetCircuitDef()->IsRoleComm() && IsCommHiding();
			const bool wasOrdered = isOrdered;
			bool isInReach = false, isSearched = false;
			for (const SLineCaller& l : lines) {
				if (l.isOpenOnly && isHidden) {
					continue;  // a commander in hide mode isn't sent past our own line first, as the creep's
				}
				const int c = nearChoke(*l.chokes, unit, pos, l.reach, l.isOpenOnly, l.isAsked);
				if (c < 0) {
					continue;
				}
				isInReach = true;
				isOrdered = wasOrdered;  // after a search that found nothing it may still order, the only one this second
				TurretRefusal refusal = TurretRefusal::NONE;
				const bool isDone = TryTurret(unit, chokeMap->GetCellPos(graph.GetChokes()[c].centre), nullptr, false,
						l.caller, isOrdered, isOnEnemyLine[c] ? lineBudgetAt(c, unit) : 1.f, !isOnEnemyLine[c],
						&refusal, cfg.isEnemyLineFirst && isOnEnemyLine[c]);  // on the enemy line: no A
				const bool isRefused = (refusal != TurretRefusal::NONE);
				if ((isRefused || (isOrdered && !wasOrdered)) && isOnEnemyLine[c]) {
					linePauses[{graph.GetChokes()[c].id, isRefused ? unit->GetId() : -1}] = frame + LINE_PAUSE_FRAMES;
				}
				isSearched |= isOrdered;
				if (!l.isOpenOnly || (isDone && (refusal != TurretRefusal::NOTHING))) {
					break;
				}
				// Nothing there, or not yet (the budget): it may still help or order at a short choke
			}
			isOrdered |= isSearched;
			return isInReach;
		};
		if (tryLines()) {
			continue;
		}
		AIFloat3 defencePos;
		auto arty = std::find_if(artillery.begin(), artillery.end(), [&](const AIFloat3& a) {
			return (a.SqDistance2D(pos) <= sqArtilleryReach) && !HasTurretDefence(a, cfg.defendedRadius, isGround, defencePos);
		});
		if (arty != artillery.end()) {
			TryTurret(unit, *arty, nullptr, false, "artillery", isOrdered);
		}
	}
}

void CBuilderManager::UpdateHeavyTurret(bool& isOrdered)
{
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	CTurretPicker* picker = militaryMgr->GetTurretPicker();
	const CTurretPicker::SConfig& cfg = picker->GetConfig();
	const int frame = circuit->GetLastFrame();
	if (cfg.heavy.empty() || isOrdered || (frame < cfg.heavySince * FRAMES_PER_SEC) || (frame < heavyFrame)
		|| militaryMgr->IsTurretEarly())
	{
		return;
	}
	heavyFrame = frame + int(cfg.heavyInterval * FRAMES_PER_SEC);
	if (HoldBigTurret(CAllyTeam::BigKind::HEAVY)) {
		return;
	}
	// turret.heavy_energy: the grid must be able to feed one
	if (circuit->GetEconomyManager()->GetAvgEnergyIncome() < cfg.heavyEnergy) {
		return;
	}
	CChokeMap* chokeMap = circuit->GetChokeMap();
	if (!chokeMap->IsReady()) {
		chokeMap->Request();
		return;
	}
	// The shortest choke: the biggest shortfall among the live (settled, no enemy artillery) defensible chokes of our
	// current line
	const CRegionGraph& graph = chokeMap->GetGraph();
	const CFrontline::SFront* best = nullptr;
	int bestChoke = -1;
	for (const CFrontline::SFront& f : militaryMgr->GetFrontline()->GetFront()) {
		const int c = graph.FindChoke(f.chokeId);
		if ((c < 0) || !graph.GetChokes()[c].isDefensible || !chokeMap->IsChokeLive(c, frame)) {
			continue;
		}
		if ((best == nullptr) || (f.GetShortfall() > best->GetShortfall())) {
			best = &f;
			bestChoke = c;
		}
	}
	if (best == nullptr) {
		return;
	}
	const float shortfall = best->GetShortfall();
	const AIFloat3 centre = chokeMap->GetCellPos(graph.GetChokes()[bestChoke].centre);
	// The choke is short enough for a heavy turret once its shortfall covers heavy_short x the threat of the weakest
	// available one; then every available one may go there, in the list's order (a stronger one is never held back)
	std::vector<CCircuitDef*> wanted;
	float minThreat = std::numeric_limits<float>::max();
	for (CCircuitDef* d : cfg.heavy) {
		if (d->IsAvailable(frame)) {
			wanted.push_back(d);
			minThreat = std::min(minThreat, d->GetThreat());
		}
	}
	if (wanted.empty() || (shortfall < cfg.heavyShort * minThreat)) {
		return;
	}
	// Searched for our nearest free mobile ground constructor to the gap that builds one of them
	CCircuitUnit* builder = FindBigBuilder(centre, wanted);
	if (builder == nullptr) {
		return;
	}
	// porcupine.budget: heavy_budget x a def's cost to order it, the full cost charged (TurretScope). In the list's
	// order (turret.heavy: of preference). With none affordable, the account is asked for the cheapest only
	std::vector<CCircuitDef*> defs;
	float minCost = std::numeric_limits<float>::max();
	const float balance = militaryMgr->GetTurretBalance();
	for (CCircuitDef* d : wanted) {
		if (builder->GetCircuitDef()->CanBuild(d)) {
			minCost = std::min(minCost, d->GetCostM());
			if (balance >= d->GetCostM() * cfg.heavyBudget) {
				defs.push_back(d);
			}
		}
	}
	if (defs.empty()) {
		militaryMgr->CanAffordTurret(minCost * cfg.heavyBudget);  // the ask: the account may fill past its cap for it
		circuit->DLOG("TURRET heavy: waiting for the account to hold %.0f, for choke %i (shortfall %.0f)",
				minCost * cfg.heavyBudget, best->chokeId, shortfall);
		return;
	}
	isOrdered = true;
	STurretOrder order;
	order.builder = builder;
	order.centre = centre;
	order.defs = defs;
	order.priority = IBuilderTask::Priority::HIGH;
	order.caller = "heavy";
	order.shortChoke = best->chokeId;  // turret.heavy_short_value
	order.isListOrder = true;  // turret.heavy: in order of preference
	CMilitaryManager::TurretScope scope(militaryMgr, CMilitaryManager::TurretSpend::HEAVY);
	IBuilderTask* task = picker->Order(order);
	if (task == nullptr) {
		circuit->DLOG("TURRET heavy: nothing at choke %i (shortfall %.0f)", best->chokeId, shortfall);
	} else if (!task->IsDead()) {  // its builder's first update may have dropped it already
		ClaimBigTurret(CAllyTeam::BigKind::HEAVY, task);
	}
}

void CBuilderManager::UpdateSweep(CAllyTeam::BigKind kind, bool& isOrdered)
{
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	CTurretPicker* picker = militaryMgr->GetTurretPicker();
	const bool isSilo = (kind == CAllyTeam::BigKind::SILO);
	const CTurretPicker::SConfig::SSweepKind& cfg = isSilo ? picker->GetConfig().silo : picker->GetConfig().arty;
	const char* name = GetBigName(kind);
	SSweep& state = sweeps[static_cast<int>(kind)];
	int& nextFrame = sweepFrames[static_cast<int>(kind)];
	const int frame = circuit->GetLastFrame();
	if (cfg.defs.empty() || (frame < cfg.since * FRAMES_PER_SEC) || militaryMgr->IsTurretEarly()) {
		state = SSweep();
		return;
	}
	CChokeMap* chokeMap = circuit->GetChokeMap();
	// A sweep starts every arty_interval (silo_interval) s: every choke of our current line, one searched a tick (a dry
	// run about its gap, turret.radius, for its nearest free mobile ground constructor that reaches it), so no tick
	// holds many searches; the tick after the last, the best spot is ordered
	if (state.chokeIds.empty()) {
		if (frame < nextFrame) {
			return;
		}
		nextFrame = frame + int(cfg.interval * FRAMES_PER_SEC);
		if (HoldBigTurret(kind)) {
			return;
		}
		// turret.arty_energy, turret.silo_energy
		if (circuit->GetEconomyManager()->GetAvgEnergyIncome() < cfg.energy) {
			return;
		}
		if (!chokeMap->IsReady()) {
			chokeMap->Request();
			return;
		}
		state = SSweep();
		for (const CFrontline::SFront& f : militaryMgr->GetFrontline()->GetFront()) {
			state.chokeIds.push_back(f.chokeId);
		}
		if (state.chokeIds.empty()) {
			return;
		}
	}
	if (isOrdered || !chokeMap->IsReady()) {
		return;  // one search a tick: the sweep waits for a free one
	}
	std::vector<CCircuitDef*> available;
	for (CCircuitDef* d : cfg.defs) {
		if (d->IsAvailable(frame)) {
			available.push_back(d);
		}
	}
	if (available.empty()) {
		state = SSweep();
		return;
	}
	const CRegionGraph& graph = chokeMap->GetGraph();
	if (state.next < state.chokeIds.size()) {
		// The next choke worth a search; those where even every known enemy building within reach, at full weight,
		// falls short of the bar are skipped in the same tick (no search)
		int chokeId = -1;
		AIFloat3 centre;
		while (state.next < state.chokeIds.size()) {
			const int id = state.chokeIds[state.next++];
			const int c = graph.FindChoke(id);
			if (c < 0) {
				continue;
			}
			const AIFloat3 pos = chokeMap->GetCellPos(graph.GetChokes()[c].centre);
			float ratio;
			if (!picker->CanSweepBeWorth(pos, available, ratio)) {
				++state.skipped;
				circuit->DLOG("TURRET %s: choke %i skipped, known enemy buildings within reach %.2f x the bar", name, id, ratio);
				continue;
			}
			chokeId = id;
			centre = pos;
			break;
		}
		if (chokeId < 0) {
			return;  // the sweep is done: the tick after orders its best
		}
		CCircuitUnit* builder = FindBigBuilder(centre, available);
		if (builder == nullptr) {
			return;
		}
		isOrdered = true;
		STurretOrder order;
		order.builder = builder;
		order.centre = centre;
		order.defs = available;
		order.caller = name;
		order.isListOrder = true;
		order.isDryRun = true;
		const bool isLog = circuit->IsDebugLog();
		const auto t0 = isLog ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
		picker->Order(order);
		++state.searched;
		const CTurretPicker::SLast& last = picker->GetLast();
		if (isLog) {  // the dry run's outcome (Order logs none for it)
			const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
			auto count = [&last](CTurretPicker::Reject r) {
				return last.grid.counts[static_cast<int>(r)] + last.res.counts[static_cast<int>(r)];
			};
			const float cost = (last.res.def != nullptr) ? std::max(last.res.def->GetCostM(), 1.f) : 1.f;
			circuit->DLOG("TURRET %s: choke %i %s, best E %.2f x cost (in range: %.2f; %i enemy targets, front norm %.1f) (%i passed, %i short of allied cover, %i out of grid reach, %i threatened, %i outside our influence, %i in enemy artillery range, %i too far forward), %.2f ms",
					name, chokeId, last.isFound ? "found" : "none", last.res.search.bestBase / cost,
					last.res.search.boundEnemy / cost, last.res.targetCount,
					last.res.search.frontNorm, (int)last.grid.passed.size(),
					count(CTurretPicker::Reject::COVER), count(CTurretPicker::Reject::GRID),
					count(CTurretPicker::Reject::THREAT), count(CTurretPicker::Reject::INFLUENCE),
					count(CTurretPicker::Reject::ARTY), last.res.search.tooFront, ms);
		}
		if (!last.isFound) {
			return;
		}
		// The list's order of preference first (turret.arty, turret.silo), then the value
		const size_t rank = std::find_if(cfg.defs.begin(), cfg.defs.end(), [&last](const CCircuitDef* d) {
			return d->GetId() == last.res.def->GetId();
		}) - cfg.defs.begin();
		const float value = last.res.search.scored.front().terms.value;
		if ((state.bestChoke < 0) || (rank < state.bestRank)
			|| ((rank == state.bestRank) && (value > state.bestValue)))
		{
			state.bestChoke = chokeId;
			state.bestCentre = centre;
			state.bestRank = rank;
			state.bestValue = value;
		}
		return;
	}
	// The sweep is done: the best spot's choke is searched for real, if nothing took the ally team's turn meanwhile
	const SSweep sweep = state;
	state = SSweep();
	if (sweep.bestChoke < 0) {
		circuit->DLOG("TURRET %s: nothing on our line (%i of %i chokes searched, %i skipped)", name, sweep.searched,
				(int)sweep.chokeIds.size(), sweep.skipped);
		return;
	}
	if (HoldBigTurret(kind)) {
		return;
	}
	// porcupine.budget: arty_budget (silo_budget) x a def's cost to order it, the full cost charged (TurretScope); asked
	// for only now that a spot is worth it, the preferred def's
	const CCircuitDef* preferred = cfg.defs[std::min(sweep.bestRank, cfg.defs.size() - 1)];
	std::vector<CCircuitDef*> defs;
	const float balance = militaryMgr->GetTurretBalance();
	for (CCircuitDef* d : available) {
		if (balance >= d->GetCostM() * cfg.budget) {
			defs.push_back(d);
		}
	}
	if (defs.empty()) {
		militaryMgr->CanAffordTurret(preferred->GetCostM() * cfg.budget);  // the ask: the account may fill past its cap
		circuit->DLOG("TURRET %s: waiting for the account to hold %.0f, for choke %i", name,
				preferred->GetCostM() * cfg.budget, sweep.bestChoke);
		return;
	}
	CCircuitUnit* builder = FindBigBuilder(sweep.bestCentre, defs);
	if (builder == nullptr) {
		return;
	}
	isOrdered = true;
	STurretOrder order;
	order.builder = builder;
	order.centre = sweep.bestCentre;
	order.defs = defs;
	order.priority = IBuilderTask::Priority::HIGH;
	order.caller = name;
	order.isListOrder = true;
	CMilitaryManager::TurretScope scope(militaryMgr, isSilo ? CMilitaryManager::TurretSpend::SILO
			: CMilitaryManager::TurretSpend::ARTY);
	IBuilderTask* task = picker->Order(order);
	if ((task != nullptr) && !task->IsDead()) {  // its builder's first update may have dropped it already
		ClaimBigTurret(kind, task);
	}
}

const char* CBuilderManager::GetBigName(CAllyTeam::BigKind kind)
{
	static const char* const names[] = {"heavy", "arty", "silo"};
	return names[static_cast<int>(kind)];
}

bool CBuilderManager::HoldBigTurret(CAllyTeam::BigKind kind)
{
	// One at a time for the ally team, per kind: a job of ours, queued or being built, holds the next until it is done
	// or dropped (its claim refreshed, its helpers topped up meanwhile); so does any AI's claim, ours included, until
	// it runs out (3 x its interval after its last refresh: longer than the frontline's 10 s, so a finished heavy is
	// counted in the shortfall before the next is searched for), or a frame of the kind of any ally's whose build
	// progress rose in the last BIG_STALE_SEC (ZK frames don't decay: an abandoned one would hold them off for good)
	const CTurretPicker* picker = circuit->GetMilitaryManager()->GetTurretPicker();
	auto isKind = [picker, kind](const CCircuitDef* d) {
		switch (kind) {
			case CAllyTeam::BigKind::HEAVY: return picker->IsHeavy(d);
			case CAllyTeam::BigKind::ARTY: return picker->IsArty(d);
			case CAllyTeam::BigKind::SILO: return picker->IsSilo(d);
			default: return false;
		}
	};
	for (IBuilderTask* t : GetTasks(IBuilderTask::BuildType::DEFENCE)) {
		if (isKind(t->GetBuildDef())) {
			ClaimBigTurret(kind, t);  // may drop the job (and t with it): nothing after this reads t
			return true;
		}
	}
	const int frame = circuit->GetLastFrame();
	std::map<int, SEscFrame>& known = bigFrames[static_cast<int>(kind)];
	bool isFrameLive = false;
	std::map<int, SEscFrame> frames;
	circuit->UpdateFriendlyUnits();
	for (const auto& kv : circuit->GetFriendlyUnits()) {
		const CAllyUnit* au = kv.second;
		if ((au->GetCircuitDef() == nullptr) || !isKind(au->GetCircuitDef()) || !au->GetUnit()->IsBeingBuilt()) {
			continue;
		}
		const float progress = au->GetUnit()->GetBuildProgress();
		auto it = known.find(au->GetId());
		SEscFrame info = (it != known.end()) ? it->second : SEscFrame{progress, frame};  // new: live for a while
		if (progress > info.progress) {
			info = {progress, frame};
		}
		frames[au->GetId()] = info;
		isFrameLive = isFrameLive || (frame - info.riseFrame < BIG_STALE_SEC * FRAMES_PER_SEC);
	}
	known.swap(frames);  // frames finished or gone drop out
	return isFrameLive || circuit->GetAllyTeam()->IsBigClaimed(kind, frame, -1);
}

void CBuilderManager::ClaimBigTurret(CAllyTeam::BigKind kind, IBuilderTask* task)
{
	const CTurretPicker::SConfig& cfg = circuit->GetMilitaryManager()->GetTurretPicker()->GetConfig();
	const bool isHeavy = (kind == CAllyTeam::BigKind::HEAVY);
	const CTurretPicker::SConfig::SSweepKind& sweep = (kind == CAllyTeam::BigKind::SILO) ? cfg.silo : cfg.arty;
	const int frame = circuit->GetLastFrame();
	const int claimFrames = int((isHeavy ? cfg.heavyInterval : sweep.interval) * 3 * FRAMES_PER_SEC);
	circuit->GetAllyTeam()->ClaimBig(kind, frame, frame + claimFrames, circuit->GetSkirmishAIId());
	HelpBigTurret(task, isHeavy ? cfg.heavyHelpers : sweep.helpers, GetBigName(kind));
}

CCircuitUnit* CBuilderManager::FindBigBuilder(const AIFloat3& centre, const std::vector<CCircuitDef*>& defs)
{
	const int frame = circuit->GetLastFrame();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	CCircuitUnit* builder = nullptr;
	float bestSq = std::numeric_limits<float>::max();
	for (CCircuitUnit* unit : workers) {
		const CCircuitDef* cdef = unit->GetCircuitDef();
		if (!cdef->IsMobile() || cdef->IsAbleToFly() || !IsTurretFree(unit)
			|| IsCommKindOff(unit, IBuilderTask::BuildType::DEFENCE)  // commander.json jobs
			|| std::none_of(defs.begin(), defs.end(), [cdef](CCircuitDef* d) { return cdef->CanBuild(d); }))
		{
			continue;
		}
		const float sq = unit->GetPos(frame).SqDistance2D(centre);
		if ((sq < bestSq) && terrainMgr->CanReachAt(unit, centre, cdef->GetBuildDistance())) {
			bestSq = sq;
			builder = unit;
		}
	}
	return builder;
}

void CBuilderManager::HelpBigTurret(IBuilderTask* task, int helpers, const char* caller)
{
	const CTurretPicker::SConfig& cfg = circuit->GetMilitaryManager()->GetTurretPicker()->GetConfig();
	const int want = helpers + 1;  // its own builder too
	const int have = static_cast<int>(task->GetAssignees().size());
	if ((helpers <= 0) || (have >= want) || task->IsDead()) {
		return;
	}
	const int frame = circuit->GetLastFrame();
	const AIFloat3& tpos = task->GetPosition();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	std::vector<std::pair<float, CCircuitUnit*>> near;
	for (CCircuitUnit* unit : workers) {
		const CCircuitDef* cdef = unit->GetCircuitDef();
		if ((unit->GetTask() == task) || !cdef->IsMobile() || cdef->IsAbleToFly() || !IsTurretFree(unit)) {
			continue;
		}
		const float sq = unit->GetPos(frame).SqDistance2D(tpos);
		// The walk's own rule (CBDefenceTask::IsReachable), or its first update drops the whole job: an armed turret with
		// the flee on, reach and its flee zones; otherwise (a silo too) reach with no threat at the spot
		const float buildDist = cdef->GetBuildDistance();
		if ((sq > SQUARE(cfg.heavyHelperReach)) || !task->CanAssignTo(unit)
			|| ((task->IsFightBack() && IsFleeOn(unit)) ? !terrainMgr->CanReachAt(unit, tpos, buildDist) || !IsCommJobSafe(GetCommState(unit), tpos, task)
				: !terrainMgr->CanReachAtSafe(unit, tpos, buildDist)))
		{
			continue;
		}
		near.push_back({sq, unit});
	}
	std::sort(near.begin(), near.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
	const int count = std::min(want - have, static_cast<int>(near.size()));
	for (int i = 0; i < count; ++i) {
		CCircuitUnit* unit = near[i].second;
		AssignTask(unit, task);
		if (task->IsDead()) {
			circuit->DLOG("TURRET %s: the %s job at (%.0f, %.0f) dropped as %s %i joined", caller,
					task->GetBuildDef()->GetDef()->GetName(), tpos.x, tpos.z, unit->GetCircuitDef()->GetDef()->GetName(),
					unit->GetId());
			return;  // dropped by its walk check: no second abort (#292)
		}
		circuit->DLOG("TURRET %s: %s %i helps the %s %s at (%.0f, %.0f), %.0f away", caller,
				unit->GetCircuitDef()->GetDef()->GetName(), unit->GetId(), task->GetBuildDef()->GetDef()->GetName(),
				(task->GetTarget() != nullptr) ? "being built" : "job", tpos.x, tpos.z, std::sqrt(near[i].first));
	}
}

bool CBuilderManager::TryTurret(CCircuitUnit* unit, const AIFloat3& centre,
		const std::function<bool (const CCircuitDef*)>& canHit, bool isAfterFlee, const char* caller, bool& isOrdered,
		float budgetMod, bool isAlly, TurretRefusal* outRefusal, bool isKeptOnly)
{
	const std::vector<CCircuitDef*> defs = GetTurretDefs(unit, centre, canHit);
	if (outRefusal != nullptr) {
		*outRefusal = defs.empty() ? TurretRefusal::NOTHING : TurretRefusal::NONE;
	}
	if (defs.empty() || AssistTurret(unit, centre, canHit, !isAfterFlee, caller)) {
		return true;
	}
	const CTurretPicker::SConfig& cfg = circuit->GetMilitaryManager()->GetTurretPicker()->GetConfig();
	AIFloat3 defencePos;
	if (isAfterFlee && HasTurretDefence(centre, cfg.defendedRadius, canHit, defencePos)) {
		circuit->DLOG("TURRET %s, by %s %i: nothing, a defence at (%.0f, %.0f) within %.0f of (%.0f, %.0f)", caller,
				unit->GetCircuitDef()->GetDef()->GetName(), unit->GetId(), defencePos.x, defencePos.z,
				cfg.defendedRadius, centre.x, centre.z);
		return true;
	}
	// T and C read the choke analysis: asked for on the first real order, which waits for it while an ask lasts
	CChokeMap* chokeMap = circuit->GetChokeMap();
	if (!chokeMap->IsReady()) {
		chokeMap->Request();
		const int frame = circuit->GetLastFrame();
		turretChokeFrame = (turretChokeFrame < 0) ? frame : turretChokeFrame;
		if (frame - turretChokeFrame < TURRET_ASK_FRAMES) {
			return false;
		}
	}
	float maxCost = 0.f;
	for (const CCircuitDef* d : defs) {
		maxCost = std::max(maxCost, d->GetCostM());
	}
	// porcupine.budget: the turret account covers the dearest it might pick, so the opening's income isn't spent on
	// towers before the account has filled
	if (isOrdered || !circuit->GetMilitaryManager()->CanAffordTurret(maxCost * budgetMod)) {
		return false;
	}
	isOrdered = true;
	// charged budgetMod x its cost too
	IBuilderTask* task = OrderTurret(unit, centre, defs, caller, isAlly, budgetMod);
	TurretRefusal refusal = (task != nullptr) ? TurretRefusal::NONE : TurretRefusal::NOTHING;
	if ((task != nullptr) && isKeptOnly && (unit->GetTask() != task)) {
		// Its first look at the job already picked a nearer one (IBuilderTask::Reevaluate)
		refusal = TurretRefusal::LEFT;
		const std::set<IBuilderTask*>& jobs = GetTasks(IBuilderTask::BuildType::DEFENCE);
		if (jobs.find(task) != jobs.end()) {
			circuit->DLOG("TURRET %s: %s %i has a nearer job, asks another", caller, unit->GetCircuitDef()->GetDef()->GetName(),
					unit->GetId());
			AbortTask(task);
		}
	}
	if (outRefusal != nullptr) {
		*outRefusal = refusal;
	}
	return true;
}

bool CBuilderManager::IsTurretFree(CCircuitUnit* unit) const
{
	const IUnitTask* task = unit->GetTask();
	if ((task == nullptr) || unit->IsMorphing()) {
		return false;
	}
	switch (task->GetType()) {
		case IUnitTask::Type::IDLE:
		case IUnitTask::Type::WAIT: {
			return true;
		}
		case IUnitTask::Type::BUILDER: {
			const IBuilderTask* taskB = static_cast<const IBuilderTask*>(task);
			return (taskB->GetBuildType() != IBuilderTask::BuildType::DEFENCE)
				&& (taskB->GetPriority() < IBuilderTask::Priority::HIGH) && !IsAtBigWork(unit);
		}
		default: {
			return false;  // player-led, retreating, fighting
		}
	}
}

bool CBuilderManager::IsHitFor(const CCircuitDef* def, bool isAir, bool isWater)
{
	return isAir ? def->HasAntiAir() : (isWater ? def->HasAntiWater() : def->HasAntiLand());
}

std::vector<CCircuitDef*> CBuilderManager::GetTurretDefs(CCircuitUnit* unit, const AIFloat3& centre,
		const std::function<bool (const CCircuitDef*)>& canHit,
		const std::function<bool (const std::vector<CCircuitDef*>&, bool)>& isTierOpen) const
{
	// Land or water by the def's own depths at the centre, as the terrain data sorts buildings; the footprint is the
	// picker's (FindSiteAt, spot by spot)
	const int frame = circuit->GetLastFrame();
	CCircuitDef* cdef = unit->GetCircuitDef();
	const float elevation = circuit->GetMap()->GetElevationAt(centre.x, centre.z);
	const CTurretPicker* picker = circuit->GetMilitaryManager()->GetTurretPicker();
	const CTurretPicker::SConfig& cfg = picker->GetConfig();
	std::vector<CCircuitDef*> defs;
	auto add = [&](const std::vector<CCircuitDef*>& list) {
		for (CCircuitDef* d : list) {
			UnitDef* ud = d->GetDef();
			const bool isDepth = (elevation <= -ud->GetMinWaterDepth())
					&& (ud->IsFloater() || ud->IsAbleToHover() || (elevation >= -ud->GetMaxWaterDepth()));
			if (isDepth && d->IsAvailable(frame) && cdef->CanBuild(d) && (!canHit || canHit(d))
				&& (std::find(defs.begin(), defs.end(), d) == defs.end()))
			{
				defs.push_back(d);
			}
		}
	};
	add(cfg.light);
	// The tiers our share of the map's mexes has unlocked, or that isTierOpen passes, told whether it has (the picker
	// tries the heaviest first)
	const float mexShare = cfg.tiers.empty() ? 0.f : picker->GetMexShare();
	for (const CTurretPicker::SConfig::STier& tier : cfg.tiers) {
		const bool isUnlocked = (mexShare >= tier.mexShare);
		if (isTierOpen ? isTierOpen(tier.defs, isUnlocked) : isUnlocked) {
			add(tier.defs);
		}
	}
	return defs;
}

bool CBuilderManager::AssistTurret(CCircuitUnit* unit, const AIFloat3& centre,
		const std::function<bool (const CCircuitDef*)>& canHit, bool isHelpNear, const char* caller)
{
	// Whoever queued it: the porc sweep, a cornered builder or the picker. A started one, or a picker job not
	// started yet, of a defence that hits what canHit asks for. The nearest the builder may take
	const CTurretPicker* picker = circuit->GetMilitaryManager()->GetTurretPicker();
	const CTurretPicker::SConfig& cfg = picker->GetConfig();
	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = unit->GetPos(frame);
	const float buildDist = unit->GetCircuitDef()->GetBuildDistance();
	const SCommState* state = GetCommState(unit);
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	IBuilderTask* best = nullptr;
	float bestSqDist = std::numeric_limits<float>::max();
	for (IBuilderTask* t : GetTasks(IBuilderTask::BuildType::DEFENCE)) {
		const CCircuitDef* tdef = t->GetBuildDef();
		if ((t == unit->GetTask()) || !picker->IsDefence(tdef) || (canHit && !canHit(tdef))
			|| ((t->GetTarget() == nullptr) && !static_cast<CBDefenceTask*>(t)->IsPicker()))
		{
			continue;
		}
		const AIFloat3& tpos = t->GetPosition();
		const float sqDist = tpos.SqDistance2D(pos);
		if ((tpos.SqDistance2D(centre) > SQUARE(cfg.radius)) || (isHelpNear && (sqDist > SQUARE(cfg.radius)))
			|| (sqDist >= bestSqDist) || !t->CanAssignTo(unit)
			|| !terrainMgr->CanReachAt(unit, tpos, buildDist) || !IsCommJobSafe(state, tpos, t))
		{
			continue;
		}
		best = t;
		bestSqDist = sqDist;
	}
	if (best == nullptr) {
		return false;
	}
	turretCooldowns[unit->GetId()] = frame + int(cfg.cooldown * FRAMES_PER_SEC);
	AssignTask(unit, best);
	const AIFloat3& tpos = best->GetPosition();
	circuit->DLOG("TURRET %s, by %s %i: helps the %s %s at (%.0f, %.0f)", caller,
			unit->GetCircuitDef()->GetDef()->GetName(), unit->GetId(), best->GetBuildDef()->GetDef()->GetName(),
			(best->GetTarget() != nullptr) ? "being built" : "picker job", tpos.x, tpos.z);
	return true;
}

CBuilderManager::DefenceFound CBuilderManager::FindTurretDefence(const AIFloat3& centre, float radius,
		const std::function<bool (const CCircuitDef*)>& canHit, AIFloat3& outPos) const
{
	// Finished or being built, ours or an ally's; and our jobs not started yet (the porc sweep's, say). As
	// CTurretPicker::IsDefence: Claw mines, missiles and turret.not_defence don't count
	const int frame = circuit->GetLastFrame();
	const float sqRadius = SQUARE(radius);
	const CTurretPicker* picker = circuit->GetMilitaryManager()->GetTurretPicker();
	auto isDefence = [picker, &canHit](const CCircuitDef* d) {
		return picker->IsDefence(d) && canHit(d);
	};
	DefenceFound found = DefenceFound::NONE;
	auto take = [&](DefenceFound f, const AIFloat3& pos) {
		if (f > found) {
			found = f;
			outPos = pos;
		}
	};
	for (const auto& kv : circuit->GetFriendlyUnits()) {
		const AIFloat3& pos = kv.second->GetPos(frame);
		if (!utils::is_valid(pos) || (pos.SqDistance2D(centre) > sqRadius) || !isDefence(kv.second->GetCircuitDef())) {
			continue;
		}
		if (!kv.second->GetUnit()->IsBeingBuilt()) {
			outPos = pos;
			return DefenceFound::FINISHED;
		}
		take((circuit->GetTeamUnit(kv.first) != nullptr) ? DefenceFound::OURS_PENDING : DefenceFound::ALLY_PENDING, pos);
	}
	for (const IBuilderTask* t : GetTasks(IBuilderTask::BuildType::DEFENCE)) {
		if ((t->GetTarget() == nullptr) && (t->GetPosition().SqDistance2D(centre) <= sqRadius)
			&& isDefence(t->GetBuildDef()))
		{
			take(DefenceFound::OURS_PENDING, t->GetPosition());
		}
	}
	return found;
}

IBuilderTask* CBuilderManager::OrderTurret(CCircuitUnit* unit, const AIFloat3& centre,
		const std::vector<CCircuitDef*>& defs, const char* caller, bool isAlly, float chargeMod)
{
	CTurretPicker* picker = circuit->GetMilitaryManager()->GetTurretPicker();
	const int frame = circuit->GetLastFrame();
	turretCooldowns[unit->GetId()] = frame + int(picker->GetConfig().cooldown * FRAMES_PER_SEC);
	STurretOrder order;
	order.builder = unit;
	order.centre = centre;
	order.defs = defs;
	order.caller = caller;
	order.isAlly = isAlly;
	CMilitaryManager::TurretScope scope(circuit->GetMilitaryManager(), CMilitaryManager::TurretSpend::PICKER, chargeMod);
	return picker->Order(order);
}

int CBuilderManager::OrderCreepTurret(CCircuitUnit* unit, const AIFloat3& centre, float radius, bool isAtLine,
		int lane)
{
	// No metal-stall skip, as UpdateTurrets: the turret account (creep_budget) paces the creep
	// A tier joins once the account's spare covers its dearest def, as GetCreepCost asks: heavier turrets whenever
	// the budget allows, light ones while it doesn't. At the line the unlocked tiers too: the check below then asks
	// for the dearest, so the account saves for it
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	const float spare = militaryMgr->GetTurretSpare();
	const std::vector<CCircuitDef*> defs = GetTurretDefs(unit, centre, nullptr,
			[this, spare, isAtLine](const std::vector<CCircuitDef*>& tierDefs, bool isUnlocked) {
		const float cost = GetCreepCost(tierDefs);
		return (isAtLine && isUnlocked) || ((cost >= 0.f) && (cost <= spare));
	});
	if (defs.empty()) {
		return -2;
	}
	if (militaryMgr->IsTurretEarly() || !militaryMgr->CanAffordTurret(GetCreepCost(defs))) {
		return 0;  // porcupine.budget.since, then the account
	}
	STurretOrder order;
	order.builder = unit;
	order.centre = centre;
	order.radius = radius;
	order.defs = defs;
	order.priority = IBuilderTask::Priority::HIGH;
	order.caller = "creep";
	order.isCrowdCheck = false;  // the creep steps on regardless
	order.creepLane = lane;
	CMilitaryManager::TurretScope scope(militaryMgr, CMilitaryManager::TurretSpend::CREEP);
	return (militaryMgr->GetTurretPicker()->Order(order) != nullptr) ? 1 : -1;
}

bool CBuilderManager::PromoteTurretJob(const AIFloat3& centre, float radius, IBuilderTask::Priority priority)
{
	const CTurretPicker* picker = circuit->GetMilitaryManager()->GetTurretPicker();
	auto isGroundDefence = [picker](const CCircuitDef* d) {
		return (d != nullptr) && picker->IsDefence(d) && d->HasAntiLand();
	};
	IBuilderTask* best = nullptr;
	float bestSqDist = SQUARE(radius);
	for (IBuilderTask* t : GetTasks(IBuilderTask::BuildType::DEFENCE)) {
		const float sqDist = t->GetPosition().SqDistance2D(centre);
		if ((sqDist <= bestSqDist) && isGroundDefence(t->GetBuildDef())) {
			best = t;
			bestSqDist = sqDist;
		}
	}
	if (best != nullptr) {
		if (static_cast<int>(best->GetPriority()) < static_cast<int>(priority)) {
			best->ChangePriority(priority);
		}
		return true;
	}
	const int frame = circuit->GetLastFrame();
	for (const auto& kv : circuit->GetTeamUnits()) {
		CCircuitUnit* unit = kv.second;
		if (unit->GetUnit()->IsBeingBuilt() && isGroundDefence(unit->GetCircuitDef())
			&& (unit->GetPos(frame).SqDistance2D(centre) <= SQUARE(radius)))
		{
			EnqueueRepair(priority, unit);  // its job gone (timed out after its builder left)
			return true;
		}
	}
	return false;
}

float CBuilderManager::GetCreepCost(const std::vector<CCircuitDef*>& defs) const
{
	float maxCost = -1.f;
	for (const CCircuitDef* d : defs) {
		maxCost = std::max(maxCost, d->GetCostM());
	}
	const float share = utils::clamp(circuit->GetMilitaryManager()->GetTurretPicker()->GetConfig().creepBudget, 0.f, 1.f);
	return (maxCost < 0.f) ? -1.f : maxCost * share;
}

std::string CBuilderManager::OrderTurretAt(const AIFloat3& pos, CCircuitDef* def)
{
	// The nearest free mobile ground constructor; no cooldown, and the turret account (porcupine.budget) charges it
	// but never refuses it
	const int frame = circuit->GetLastFrame();
	CCircuitUnit* builder = nullptr;
	float bestSqDist = std::numeric_limits<float>::max();
	for (CCircuitUnit* unit : workers) {
		const CCircuitDef* cdef = unit->GetCircuitDef();
		if (!cdef->IsMobile() || cdef->IsAbleToFly() || !IsTurretFree(unit) || ((def != nullptr) && !cdef->CanBuild(def))) {
			continue;
		}
		const float sqDist = unit->GetPos(frame).SqDistance2D(pos);
		if (sqDist < bestSqDist) {
			bestSqDist = sqDist;
			builder = unit;
		}
	}
	if (builder == nullptr) {
		return "no free constructor";
	}
	CTurretPicker* picker = circuit->GetMilitaryManager()->GetTurretPicker();
	STurretOrder order;
	order.builder = builder;
	order.centre = pos;
	if (def != nullptr) {
		order.defs.push_back(def);
	}
	order.priority = IBuilderTask::Priority::HIGH;
	order.caller = "test";
	order.isCrowdCheck = false;
	picker->Order(order);
	return picker->GetLast().line;
}

void CBuilderManager::LogFlee(CCircuitUnit* unit, const char* event, const SCommState* state) const
{
	// retreat.flee_log: one line per flee start and end, to count flees and quick restarts in test games.
	// threat: of the dangers within the wide line, recently seen ones included
	if (!isFleeLog) {
		return;
	}
	circuit->DLOG("FLEE %s | %s | id: %i | frame: %i | threat: %.1f | cover: %.1f", event,
				 unit->GetCircuitDef()->GetDef()->GetName(), unit->GetId(), circuit->GetLastFrame(),
				 state->allZone.threat, state->cover);
}

/*
 * Commander attack (commander.json "attack")
 */
unsigned CBuilderManager::GetCommTargetKind(const CEnemyInfo* enemy, unsigned kinds) const
{
	// A building in radar or LOS once identified, or gone from both within COMM_GHOST_FRAMES (an expansion's mex seen
	// once is the cheapest kill there is; gone, the attack ends with no target and the ban stops a repeat); a raid target
	// or an enemy commander in LOS (an enemy commander is one for the duel test only, never a raid target)
	using SAttack = CSetupManager::SCommInfo::SAttack;
	const CCircuitDef* edef = enemy->GetCircuitDef();
	if ((edef == nullptr) || enemy->IsHidden() || edef->IsAbleToFly()) {  // hidden: dead ones too
		return 0;
	}
	if (!edef->IsMobile()) {
		return ((kinds & SAttack::STATIC) && enemy->IsRecentlySeen(circuit->GetLastFrame(), COMM_GHOST_FRAMES))
				? SAttack::STATIC : 0;
	}
	if (!enemy->IsInLOS()) {
		return 0;
	}
	if (edef->IsRoleComm()) {
		return (kinds & SAttack::COMM) ? SAttack::COMM : 0;
	}
	return ((kinds & SAttack::RAID) && circuit->GetMilitaryManager()->IsRaidPreferred(edef)) ? SAttack::RAID : 0;
}

bool CBuilderManager::IsCommAnchorKept(const SCommState* state, int frame) const
{
	return utils::is_valid(state->anchor) && ((state->attackTask != nullptr)
			|| ((state->attackEnd >= 0) && (frame - state->attackEnd < state->attack->cooldownFrames)));
}

float CBuilderManager::GetEnemyDps(CEnemyInfo* enemy)
{
	const CCircuitDef* edef = enemy->GetCircuitDef();
	if (edef == nullptr) {
		return 0.f;
	}
	const CCircuitDef::SCommWeapons* cw = enemy->GetData()->GetCommWeapons(circuit);
	return (cw != nullptr) ? cw->dps : edef->GetDps();
}

float CBuilderManager::GetCommTimeToKill(CCircuitUnit* comm, const CEnemyInfo* enemy)
{
	const int frame = circuit->GetLastFrame();
	const CCircuitDef* edef = enemy->GetCircuitDef();
	const float health = enemy->IsInLOS() ? (enemy->GetHealth() + enemy->GetShieldPower())
			: ((edef != nullptr) ? edef->GetHealth() : 0.f);  // a building out of LOS: its def's
	// Its D-gun only where CDGunAction fires it: at a threat (or by cost: dg_cost), never at an unarmed building
	const CCircuitDef::SCommWeapons* cw = comm->GetCommWeapons();
	float alpha = 0.f;
	if ((cw != nullptr) && (cw->alpha > 0.f) && comm->HasDGun()
		&& ((enemy->GetThreat() >= THREAT_MIN) || comm->GetCircuitDef()->IsAttrDGCost())
		&& comm->IsDGunReady(frame, circuit->GetEconomyManager()->GetEnergyCur() * 0.9f))
	{
		alpha = cw->alpha;
	}
	const float left = health - alpha;
	if (left <= 0.f) {
		return 0.f;
	}
	const float dps = comm->GetFireDps();
	return (dps > 0.f) ? left / dps : std::numeric_limits<float>::max();
}

bool CBuilderManager::IsCommDuelWon(CCircuitUnit* comm, SCommState* state, CEnemyInfo* enemy, const AIFloat3& pos,
		float ratio, bool isAlpha)
{
	// Their side: the enemy commander (its D-gun taken as ready: isAlpha) and every other danger that reaches pos (range
	// + the flee's margin), escorts and turrets alike
	UpdateCommDangers();
	float dps = GetEnemyDps(enemy);
	for (const SCommDanger& d : commDangers) {
		if ((d.id != enemy->GetId()) && (pos.SqDistance2D(d.pos) <= SQUARE(d.range + state->cfg.margin))) {
			dps += d.dps;
		}
	}
	const CCircuitDef::SCommWeapons* cw = enemy->GetData()->GetCommWeapons(circuit);
	const float alpha = (isAlpha && (cw != nullptr)) ? cw->alpha : 0.f;
	const float left = comm->GetUnit()->GetHealth() + comm->GetShieldPower() - alpha;
	commCheck.killSec = GetCommTimeToKill(comm, enemy);
	commCheck.theirKillSec = (left <= 0.f) ? 0.f : ((dps > 0.f) ? left / dps : std::numeric_limits<float>::max());
	return commCheck.theirKillSec >= commCheck.killSec * ratio;
}

bool CBuilderManager::IsCommDuelHeld(CCircuitUnit* unit, bool isAlpha)
{
	// The duel its attack fights (duelId: GetCommAttackEnd), still won at 1.0x where it stands
	SCommState* state = GetCommState(unit);
	if ((state == nullptr) || (state->duelId < 0) || (CAttackTask::GetCommAttackOf(unit) == nullptr)) {
		return false;
	}
	CEnemyInfo* enemy = circuit->GetEnemyInfo(state->duelId);
	return (enemy != nullptr) && enemy->IsInLOS()
			&& IsCommDuelWon(unit, state, enemy, unit->GetPos(circuit->GetLastFrame()), 1.f, isAlpha);
}

bool CBuilderManager::IsCommWalkCovered(CCircuitUnit* comm, SCommState* state, const F3Vec& walk, float length,
		float ratio, ICoreUnit::Id duelId)
{
	// Each sample: the dangers that reach it at the flee's end line (range + wideMargin), seen, recently seen and armed
	// buildings alike (the flee never runs from a building: this is the only guard against one), but the duel's enemy
	// commander (its time-to-kill test judges it, with these in its side's damage). Our cover: the commander's own
	// power x sqrt(health) and the allies within flee_ally_radius (units merged into its attack among them)
	commCheck.cover = commCheck.threat = 0.f;
	if (walk.empty()) {
		return true;
	}
	UpdateCommDangers();
	// Only the dangers that can reach a sample: every sample is within the walk's length of its start
	const AIFloat3& start = walk.front();
	static std::vector<const SCommDanger*> dangers;  // NOTE: micro-opt
	dangers.clear();
	for (const SCommDanger& d : commDangers) {
		if (((duelId < 0) || (d.id != duelId))
			&& (start.SqDistance2D(d.pos) <= SQUARE(length + d.range + state->wideMargin)))
		{
			dangers.push_back(&d);
		}
	}
	if (dangers.empty()) {
		return true;
	}
	const float own = state->own;
	auto isCovered = [&](const AIFloat3& p) {
		float threat = 0.f;
		for (const SCommDanger* d : dangers) {
			if (p.SqDistance2D(d->pos) <= SQUARE(d->range + state->wideMargin)) {
				threat += d->threat;
			}
		}
		commCheck.threat = std::max(commCheck.threat, threat);
		if (threat <= 0.f) {
			return true;
		}
		const float need = threat * ratio;
		if (own >= need) {
			commCheck.cover = std::max(commCheck.cover, own);
			return true;
		}
		const float cover = own + GetCommCover(p, state->cfg.allyRadius, comm->GetId(), need - own);
		commCheck.cover = std::max(commCheck.cover, cover);
		return cover >= need;
	};
	// The firing spot (the walk's end) first, then from the start every COMM_ATTACK_STEP, wider apart on a long walk:
	// COMM_ATTACK_SAMPLES at most in all
	if (!isCovered(walk.back())) {
		return false;
	}
	const float step = std::max(COMM_ATTACK_STEP, length / (COMM_ATTACK_SAMPLES - 1));
	float next = 0.f;  // the next sample's distance along the walk
	float done = 0.f;  // the walk's length up to walk[i - 1]
	for (size_t i = 1; i < walk.size(); ++i) {
		const float seg = walk[i - 1].distance2D(walk[i]);
		for (; (next < done + seg) && (next < length); next += step) {
			const AIFloat3 p = walk[i - 1] + (walk[i] - walk[i - 1]) * ((next - done) / seg);
			if (!isCovered(p)) {
				return false;
			}
		}
		done += seg;
	}
	return true;
}

bool CBuilderManager::IsUnderEnemyShield(const AIFloat3& pos, ICoreUnit::Id id) const
{
	return std::any_of(commShields.begin(), commShields.end(), [&pos, id](const SCommShield& sh) {
		return (sh.id != id) && (pos.SqDistance2D(sh.pos) <= sh.sqRadius);
	});
}

bool CBuilderManager::IsCommWalkInBudget(CCircuitUnit* comm, const SCommState& state, CEnemyInfo* enemy, float walk,
		bool isKeep)
{
	const CSetupManager::SCommInfo::SAttack& cfg = *state.attack;
	const int frame = circuit->GetLastFrame();
	const float maxSec = static_cast<float>(cfg.maxFrames) / FRAMES_PER_SEC;
	float budget = maxSec / (circuit->GetEconomyManager()->IsOpening() ? 3.f : 2.f);
	if (state.attackTask != nullptr) {
		const float leftSec = static_cast<float>(state.attackStart + cfg.maxFrames - frame) / FRAMES_PER_SEC;
		budget = isKeep ? leftSec : std::min(budget, leftSec);
	}
	commCheck.walkSec = walk / std::max(comm->GetCircuitDef()->GetSpeed(), 1.f);
	commCheck.killSec = GetCommTimeToKill(comm, enemy);
	return commCheck.walkSec + commCheck.killSec < budget;
}

bool CBuilderManager::IsCommTargetOk(CCircuitUnit* comm, CEnemyInfo* enemy, bool isKeep)
{
	using SAttack = CSetupManager::SCommInfo::SAttack;
	SCommState* state = GetCommState(comm);
	if ((state == nullptr) || (state->attack == nullptr) || !state->attack->isEnable) {
		return false;
	}
	const SAttack& cfg = *state->attack;
	const int frame = circuit->GetLastFrame();
	commCheck = SCommCheck();
	// 1. In reach of the commander and the anchor, an enabled kind, hittable by it and reachable, not banned
	const AIFloat3& pos = comm->GetPos(frame);
	const AIFloat3& ePos = enemy->GetPos();
	const float radius = isKeep ? cfg.radius * COMM_ATTACK_KEEP_RADIUS : cfg.radius;
	const float sqDist = pos.SqDistance2D(ePos);
	if (sqDist > SQUARE(radius)) {
		return false;
	}
	const unsigned kind = GetCommTargetKind(enemy, cfg.kinds);
	if (kind == 0) {
		return false;
	}
	const AIFloat3& anchor = IsCommAnchorKept(state, frame) ? state->anchor : pos;
	if (ePos.SqDistance2D(anchor) > SQUARE(cfg.leash)) {
		return false;
	}
	auto ban = state->attackBans.find(enemy->GetId());
	if ((ban != state->attackBans.end()) && (frame < ban->second)) {
		return false;
	}
	if (IsUnderEnemyShield(ePos, enemy->GetId())) {
		return false;  // another enemy's area shield would soak the attack
	}
	const CCircuitDef* edef = enemy->GetCircuitDef();  // known: GetCommTargetKind
	const CCircuitDef* cdef = comm->GetCircuitDef();
	if ((edef->GetCategory() & cdef->GetTargetCategory()) == 0) {
		return false;
	}
	const float fireRange = comm->GetFireRange(CCircuitDef::GetRangeType(edef, ePos));
	if ((fireRange <= 0.f) || !circuit->GetTerrainManager()->CanReachAt(comm, ePos, fireRange)) {
		return false;  // e.g. under water, out of its weapons' reach; on a plateau or an island
	}
	// 2. A mobile raid target standing still (building, or under 10% of its top speed), or already in reach
	const float dist = sqrtf(sqDist);
	if (kind == SAttack::RAID) {
		const float still = COMM_ATTACK_STILL * edef->GetSpeed() / FRAMES_PER_SEC;  // elmos a frame
		const float reach = (fireRange + COMM_ATTACK_REACH) * (isKeep ? COMM_ATTACK_KEEP_RADIUS : 1.f);
		if ((enemy->GetGroundSpeed() >= still) && (dist > reach)) {
			return false;
		}
	}
	// 3. Walk (straight; the task's route checks its own length) + time to kill under the budget
	const float spotDist = fireRange * COMM_ATTACK_SPOT;
	const float walkDist = std::max(dist - spotDist, 0.f);
	if (!IsCommWalkInBudget(comm, *state, enemy, walkDist, isKeep)) {
		return false;
	}
	// 4. An enemy commander: the duel by time to kill at the firing spot, its escorts' damage in, its D-gun taken as
	// ready to start (not to keep: once fired, its damage shows in our health); 5. cover at the firing spot and on the
	// walk there, but the duel's enemy commander
	const AIFloat3 firePos = (dist > spotDist) ? AIFloat3(ePos + (pos - ePos) * (spotDist / dist)) : pos;
	ICoreUnit::Id duelId = -1;
	if (kind == SAttack::COMM) {
		if (!IsCommDuelWon(comm, state, enemy, firePos, isKeep ? 1.f : cfg.ratioComm, !isKeep)) {
			return false;
		}
		duelId = enemy->GetId();
	}
	static F3Vec walk(2);  // NOTE: micro-opt
	walk[0] = pos;
	walk[1] = firePos;
	return IsCommWalkCovered(comm, state, walk, walkDist, isKeep ? 1.f : cfg.ratio, duelId);
}

bool CBuilderManager::IsCommRouteOk(CCircuitUnit* comm, CEnemyInfo* enemy, const F3Vec& path, bool isKeep)
{
	// As IsCommTargetOk's walk, on the route the task found: its length + the kill within the budget, and cover along it
	SCommState* state = GetCommState(comm);
	if ((state == nullptr) || (state->attack == nullptr)) {
		return false;
	}
	float walk = 0.f;
	for (size_t i = 1; i < path.size(); ++i) {
		walk += path[i - 1].distance2D(path[i]);
	}
	if (!IsCommWalkInBudget(comm, *state, enemy, walk, isKeep)) {
		return false;
	}
	// An enemy commander here passed the duel (FindTarget: IsCommTargetOk)
	const bool isDuel = (GetCommTargetKind(enemy, CSetupManager::SCommInfo::SAttack::COMM) != 0);
	return IsCommWalkCovered(comm, state, path, walk, isKeep ? 1.f : state->attack->ratio, isDuel ? enemy->GetId() : -1);
}

bool CBuilderManager::TryCommAttack(CCircuitUnit* unit, SCommState* state)
{
	using SAttack = CSetupManager::SCommInfo::SAttack;
	if (!IsCommAttackFree(unit, state)) {
		return false;
	}
	const SAttack* cfg = state->attack;
	const int frame = circuit->GetLastFrame();
	// The nearest enemy that passes the filter
	const AIFloat3& pos = unit->GetPos(frame);
	CEnemyInfo* best = nullptr;
	float bestSqDist = SQUARE(cfg->radius);
	for (auto& kv : circuit->GetEnemyInfos()) {
		const float sqDist = pos.SqDistance2D(kv.second->GetPos());
		if ((sqDist <= bestSqDist) && IsCommTargetOk(unit, kv.second, false)) {
			best = kv.second;
			bestSqDist = sqDist;
		}
	}
	if (best == nullptr) {
		return false;
	}
	if (isFleeLog) {
		IsCommTargetOk(unit, best, false);  // its numbers for the start line
		const unsigned kind = GetCommTargetKind(best, cfg->kinds);
		const char* kindName = (kind == SAttack::COMM) ? "commander"
				: ((kind == SAttack::RAID) ? "raid_target" : "static");
		circuit->DLOG("COMM ATTACK start | %s | id: %i | frame: %i | target: %s #%i (%s) at %.0f | cover %.1f vs threat"
				" %.1f | walk %.1f s, kill %.1f s | their kill %.1f s", unit->GetCircuitDef()->GetDef()->GetName(),
				unit->GetId(), frame, best->GetCircuitDef()->GetDef()->GetName(), best->GetId(), kindName,
				sqrtf(bestSqDist), commCheck.cover, commCheck.threat, commCheck.walkSec, commCheck.killSec,
				commCheck.theirKillSec);
	}
	BeginCommAttack(unit, state, best);
	return true;
}

bool CBuilderManager::IsSetPieceFree(CCircuitUnit* unit, bool isRush)
{
	SCommState* state = GetCommState(unit);
	const bool isCalled = circuit->GetMilitaryManager()->GetRaidDefence()->IsCalled(unit);
	return (state != nullptr) && state->IsComm() && (isRush || !isCalled) && IsCommAttackFree(unit, state, isRush);
}

CAttackTask* CBuilderManager::StartSetPieceAttack(CCircuitUnit* unit, bool isRush)
{
	if (!IsSetPieceFree(unit, isRush)) {
		return nullptr;
	}
	SCommState* state = GetCommState(unit);
	if (isFleeLog) {
		circuit->DLOG("COMM ATTACK start | %s | id: %i | frame: %i | set piece", unit->GetCircuitDef()->GetDef()->GetName(),
				unit->GetId(), circuit->GetLastFrame());
	}
	return BeginCommAttack(unit, state, nullptr);
}

bool CBuilderManager::JoinClusterAttack(CCircuitUnit* unit, CAttackTask* task)
{
	if (!IsSetPieceFree(unit, false)) {
		return false;
	}
	SCommState* state = GetCommState(unit);
	const int frame = circuit->GetLastFrame();
	if (!IsCommAnchorKept(state, frame)) {
		state->anchor = unit->GetPos(frame);  // a new chain of attacks: the leash's centre
	}
	state->attackTask = task;
	state->attackStart = frame;
	state->attackTargetId = -1;
	state->attackTargetDef = nullptr;
	state->attackKills = 0;
	state->duelId = -1;
	if (isFleeLog) {
		circuit->DLOG("COMM ATTACK start | %s | id: %i | frame: %i | cluster", unit->GetCircuitDef()->GetDef()->GetName(),
				unit->GetId(), frame);
	}
	task->SetComm(unit);
	AssignTask(unit, task);  // CAttackTask::AssignTo takes it out of our idle task
	unit->ForceUpdate(frame);
	return true;
}

CAttackTask* CBuilderManager::BeginCommAttack(CCircuitUnit* unit, SCommState* state, CEnemyInfo* target)
{
	const int frame = circuit->GetLastFrame();
	if (!IsCommAnchorKept(state, frame)) {
		state->anchor = unit->GetPos(frame);  // a new chain of attacks: the leash's centre
	}
	CAttackTask* attack = circuit->GetMilitaryManager()->EnqueueCommAttack(unit);
	state->attackTask = attack;
	state->attackStart = frame;
	state->attackTargetId = (target != nullptr) ? target->GetId() : -1;
	state->attackTargetDef = (target != nullptr) ? target->GetCircuitDef() : nullptr;
	state->attackKills = 0;
	state->duelId = -1;
	AssignTask(unit, attack);  // CAttackTask::AssignTo takes it out of our idle task
	unit->ForceUpdate(frame);  // its first decision at the task's next update, not one later
	return attack;
}

bool CBuilderManager::IsCommAttackFree(CCircuitUnit* unit, SCommState* state, bool isUrgentOk)
{
	using SAttack = CSetupManager::SCommInfo::SAttack;
	const SAttack* cfg = state->attack;
	if ((cfg == nullptr) || !cfg->isEnable) {
		return false;
	}
	const int frame = circuit->GetLastFrame();
	if (frame < state->cooldownUntil) {
		return false;
	}
	// On a job or idle: not in a home fight (CCombatTask), an attack, a retreat or a player's order
	IUnitTask* task = unit->GetTask();
	const IUnitTask::Type type = task->GetType();
	if ((type != IUnitTask::Type::BUILDER) && (type != IUnitTask::Type::IDLE)) {
		return false;
	}
	CCircuitDef* cdef = unit->GetCircuitDef();
	if ((unit->GetHealthPercent() < std::max(cfg->minHealth, cdef->GetRetreat() + COMM_ATTACK_HEALTH_MARGIN))
		|| unit->IsMorphing() || unit->IsDisarmed(frame) || unit->GetUnit()->IsParalyzed()
		|| (!cfg->isInOpening && circuit->GetEconomyManager()->IsOpening()))
	{
		return false;
	}
	// Not exposed at the flee's end line (as IsHomeFight; cornered and near-exposed too), enemy commanders left to the
	// duel test
	if (state->IsExposed(state->attackZone, COMM_END_COVER_MOD) || (GetCommHide(unit, state) != nullptr)) {
		return false;
	}
	// quota.protect: its ward anchored, the protect's answer leads
	if (circuit->GetMilitaryManager()->GetProtect()->IsWardOn(unit)) {
		return false;
	}
	// Its job: not urgent (unless isUrgentOk), nor within economy.builder_jobs.commit_sec of done
	if (type == IUnitTask::Type::BUILDER) {
		const IBuilderTask* job = static_cast<const IBuilderTask*>(task);
		if ((job->GetPriority() == IBuilderTask::Priority::NOW) && !isUrgentOk) {
			return false;
		}
		CCircuitUnit* frameUnit = job->GetTarget();
		const CCircuitDef* buildDef = job->GetBuildDef();
		if ((frameUnit != nullptr) && (buildDef != nullptr)) {
			const float left = (1.f - frameUnit->GetUnit()->GetBuildProgress()) * buildDef->GetBuildTime()
					/ std::max(unit->GetBuildSpeed(), 1.f);
			if (left < jobCommitSec) {
				return false;
			}
		}
	}
	// Inside the base defence range the home fight takes it (CCombatTask)
	return !IsHomeFight(unit);
}

bool CBuilderManager::NoteCommKill(SCommState* state, const CEnemyInfo* current)
{
	// A destroyed enemy leaves the enemy list at once; one only out of sight stays
	const bool isKill = (state->attackTargetId >= 0) && (circuit->GetEnemyInfo(state->attackTargetId) == nullptr);
	if (isKill) {
		++state->attackKills;
		state->attackTargetId = -1;
	}
	if (current != nullptr) {
		state->attackTargetId = current->GetId();
		state->attackTargetDef = current->GetCircuitDef();
	}
	return isKill;
}

CommEnd CBuilderManager::GetCommAttackEnd(CCircuitUnit* comm, const CAttackTask* task)
{
	auto it = comms.find(comm);
	if (it == comms.end()) {
		return CommEnd::OFF;
	}
	SCommState& state = it->second;
	const CSetupManager::SCommInfo::SAttack* cfg = state.attack;
	if ((cfg == nullptr) || !cfg->isEnable || (state.attackTask != task)) {
		return CommEnd::OFF;  // every commander attack starts in TryCommAttack
	}
	const int frame = circuit->GetLastFrame();
	CEnemyInfo* target = task->GetTarget();
	NoteCommKill(&state, target);
	// The duel the flee and the health retreat let be: an enemy commander we fight, while our edge holds 1.0
	state.duelId = -1;
	if ((target != nullptr) && (target->GetCircuitDef() != nullptr) && target->GetCircuitDef()->IsRoleComm()
		&& target->IsInLOS() && IsCommDuelWon(comm, &state, target, comm->GetPos(frame), 1.f, false))
	{
		state.duelId = target->GetId();
	}
	if (comm->IsMorphing()) {
		return CommEnd::MORPH;
	}
	if (comm->IsDisarmed(frame)) {
		return CommEnd::DISARM;
	}
	// quota.set_piece: no time limit while its set piece runs (it ends it), and comm_reach off the target is the leash
	const CSetPiece* setPiece = circuit->GetMilitaryManager()->GetSetPiece();
	if (setPiece->Has(task)) {
		if (setPiece->IsBeyondCommReach(comm->GetPos(frame))) {
			return CommEnd::LEASH;
		}
	} else if (frame - state.attackStart >= cfg->maxFrames) {
		return CommEnd::TIME;
	} else if (comm->GetPos(frame).SqDistance2D(state.anchor) > SQUARE(cfg->leash)) {
		return CommEnd::LEASH;
	}
	if (GetCommHide(comm, &state) != nullptr) {
		return CommEnd::HIDE;
	}
	return CommEnd::NONE;
}

void CBuilderManager::OnCommAttackEnd(CCircuitUnit* comm, const CAttackTask* task, CommEnd reason)
{
	using SAttack = CSetupManager::SCommInfo::SAttack;
	const int frame = circuit->GetLastFrame();
	auto it = comms.find(comm);
	if (it == comms.end()) {  // it died: its state went first (workerDestroyedHandler)
		if (isFleeLog) {
			circuit->DLOG("COMM ATTACK end: %s | %s | id: %i | frame: %i", CommEndName(reason),
					comm->GetCircuitDef()->GetDef()->GetName(), comm->GetId(), frame);
		}
		return;
	}
	SCommState& state = it->second;
	// A kill: its last target died, and nothing else passed the filter
	if (NoteCommKill(&state, nullptr) && (reason == CommEnd::NO_TARGET)) {
		reason = CommEnd::KILL;
	}
	// Any other end: a cooldown, doubled for each such end in a row (within a minute of the last, up to 4x), and its
	// last target is left alone a while (60 s after time or leash: a target that draws it out), so neither a target the
	// task drops nor a run of marginal ones pulls it off its jobs again and again
	// The end of its set piece (quota.set_piece) is no failure of its own: the plain cooldown, no ban
	const bool isSetPiece = (reason == CommEnd::SET_PIECE);
	const bool isFresh = (reason == CommEnd::KILL) || isSetPiece || (state.attackEnd < 0)
			|| (frame - state.attackEnd >= COMM_BAN_LONG_FRAMES);
	state.attackFails = isFresh ? 0 : std::min(state.attackFails + 1, 2);
	if (reason != CommEnd::KILL) {
		if (state.attack != nullptr) {
			state.cooldownUntil = frame + (state.attack->cooldownFrames << state.attackFails);
		}
		if ((state.attackTargetId >= 0) && !isSetPiece) {
			BanCommTarget(comm, state.attackTargetId, (reason == CommEnd::TIME) || (reason == CommEnd::LEASH));
		}
	}
	if (isFleeLog) {
		const char* duel = "";
		if ((state.attackTargetDef != nullptr) && state.attackTargetDef->IsRoleComm()) {
			duel = (reason == CommEnd::KILL) ? " | duel: won" : ((reason == CommEnd::FLEE) ? " | duel: fled"
					: " | duel: off");
		}
		const float sec = static_cast<float>(frame - state.attackStart) / FRAMES_PER_SEC;
		circuit->DLOG("COMM ATTACK end: %s | %s | id: %i | frame: %i | %.1f s | kills: %i | units: %i%s",
				CommEndName(reason), comm->GetCircuitDef()->GetDef()->GetName(), comm->GetId(), frame, sec,
				state.attackKills, static_cast<int>(task->GetAssignees().size()), duel);
	}
	state.attackTask = nullptr;
	state.attackEnd = frame;
	state.attackTargetId = -1;
	state.attackTargetDef = nullptr;
	state.duelId = -1;
}

void CBuilderManager::BanCommTarget(CCircuitUnit* comm, ICoreUnit::Id id, bool isLong)
{
	auto it = comms.find(comm);
	if (it == comms.end()) {
		return;
	}
	const int frame = circuit->GetLastFrame();
	std::unordered_map<ICoreUnit::Id, int>& bans = it->second.attackBans;
	if (bans.size() > 32) {
		for (auto bt = bans.begin(); bt != bans.end();) {
			bt = (bt->second <= frame) ? bans.erase(bt) : std::next(bt);
		}
	}
	int& until = bans[id];
	until = std::max(until, frame + (isLong ? COMM_BAN_LONG_FRAMES : COMM_BAN_FRAMES));
}

void CBuilderManager::CheckCommRoute(CCircuitUnit* unit)
{
	// In place of unit tests: a commander attack hands our commander between the managers' idle tasks (CAttackTask::
	// AssignTo, HandCommBack); left in the military idle task, it is logged and put back
	CIdleTask* militaryIdle = circuit->GetMilitaryManager()->GetIdleTask();
	if (unit->GetTask() == militaryIdle) {
		circuit->DLOG("COMM ROUTE | %s | id: %i | frame: %i | in the military idle task: fixed",
				unit->GetCircuitDef()->GetDef()->GetName(), unit->GetId(), circuit->GetLastFrame());
		militaryIdle->RemoveAssignee(unit);
		GetIdleTask()->AssignTo(unit);
	}
}

void CBuilderManager::StartCostMap(CCircuitUnit* unit)
{
	// DefaultMakeTask picks from the cost map it started last time: start one where unit stands now, unless the last
	// one started nearer than its build range from here
	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = unit->GetPos(frame);
	auto it = costQueries.find(unit);
	if ((it != costQueries.end()) && (static_cast<CQueryCostMap*>(it->second.get())->GetStartPos().SqDistance2D(pos)
		< SQUARE(unit->GetCircuitDef()->GetBuildDistance())))
	{
		return;
	}
	CPathFinder* pathfinder = circuit->GetPathfinder();
	std::shared_ptr<IPathQuery> query = pathfinder->CreateCostMapQuery(unit, circuit->GetThreatMap(), frame, pos);
	costQueries[unit] = query;
	pathfinder->RunQuery(query);
}

bool CBuilderManager::AssignNext(CCircuitUnit* unit)
{
	// An idle builder's next job now: the idle pass would wait 20 frames and take one unit per pass
	if (unit->GetTask() != idleTask) {
		return false;
	}
	IUnitTask* task = MakeTask(unit);
	if (task == nullptr) {
		return false;
	}
	AssignTask(unit, task);
	return true;
}

unsigned int CBuilderManager::GetBuilderLosses(int frames) const
{
	const int since = circuit->GetLastFrame() - frames;
	return static_cast<unsigned int>(std::count_if(builderLossFrames.begin(), builderLossFrames.end(),
			[since](int f) { return f >= since; }));
}

bool CBuilderManager::IsOpeningLog() const
{
	// While the opening lasts (through its time, when it has one), and the second its last line is written in
	const int logEnd = circuit->GetEconomyManager()->GetOpeningLogEnd();
	return (logEnd >= 0) && (circuit->GetLastFrame() < logEnd + FRAMES_PER_SEC);
}

CBuilderManager::SOpeningStats* CBuilderManager::GetOpeningStats(const CCircuitUnit* unit)
{
	return IsOpeningLog() ? &openingStats[unit->GetId()] : nullptr;
}

void CBuilderManager::UpdateOpeningLog()
{
	const int frame = circuit->GetLastFrame();
	builderLossFrames.erase(builderLossFrames.begin(), std::find_if(builderLossFrames.begin(), builderLossFrames.end(),
			[frame](int f) { return f >= frame - FRAMES_PER_SEC * 60; }));
	if (!IsOpeningLog()) {
		return;
	}
	// Each builder's second, by what it does
	for (CCircuitUnit* unit : workers) {
		SOpeningStats& stats = openingStats[unit->GetId()];
		const IUnitTask* task = unit->GetTask();
		if (task->GetType() == IUnitTask::Type::RETREAT) {
			++stats.flee;
		} else if ((task->GetType() != IUnitTask::Type::BUILDER)
			|| (static_cast<const IBuilderTask*>(task)->GetBuildType() == IBuilderTask::BuildType::PATROL))
		{
			++stats.idle;  // idle, waiting, or patrolling with no job
		} else if ((unit->GetTravelAct() != nullptr) && !unit->GetTravelAct()->IsFinished()) {
			++stats.walk;
		} else {
			++stats.build;
		}
	}
	energyStallSec += circuit->GetEconomyManager()->IsEnergyStall() ? 1 : 0;
	if ((frame > 0) && (frame % (FRAMES_PER_SEC * 60) < FRAMES_PER_SEC)) {
		LogOpening(frame);
	}
}

void CBuilderManager::LogOpening(int frame)
{
	const int min = frame / (FRAMES_PER_SEC * 60);
	for (CCircuitUnit* unit : workers) {
		const SOpeningStats& s = openingStats[unit->GetId()];
		circuit->DLOG("OPENING %i:00 | %s %i | idle %is walk %is build %is flee %is | switch forward %i back %i"
				" board %i | mexes %i jumps %i | escorts %i (%.1fs to arrive)",
				min, unit->GetCircuitDef()->GetDef()->GetName(), unit->GetId(), s.idle, s.walk, s.build, s.flee,
				s.forward, s.back, s.moves, s.mexes, s.jumps, s.escorts, (s.escorts > 0) ? s.escortWait / s.escorts : 0.f);
	}
	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	const CCircuitDef* mexDef = economyMgr->GetMexDef();
	unsigned int mexes = 0;
	for (auto& kv : circuit->GetTeamUnits()) {
		mexes += ((kv.second->GetCircuitDef() == mexDef) && !kv.second->GetUnit()->IsBeingBuilt()) ? 1 : 0;
	}
	circuit->DLOG("OPENING %i:00 team | builders %u (%u lost) | mexes %u (%u lost) | metal %.1f/s | energy stall %is"
			" | open spots %u (%u safe)%s",
			min, (unsigned)workers.size(), buildersLost, mexes, mexesLost, economyMgr->GetAvgMetalIncome(), energyStallSec,
			economyMgr->GetOpenSpotCount(), economyMgr->GetSafeSpotCount(), economyMgr->IsOpening() ? "" : ", opening over");
}

void CBuilderManager::UpdateIdle()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	idleTask->Update();
}

void CBuilderManager::OnArrival(IBuilderTask* task)
{
	if (std::find(arrivals.begin(), arrivals.end(), task) == arrivals.end()) {
		arrivals.push_back(task);
	}
}

void CBuilderManager::UpdateBuild()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	mexBoard->Update();
	// Jobs a builder just reached, out of turn: the staggered updates below come round once a second or so
	std::vector<IBuilderTask*> arrived;
	arrived.swap(arrivals);
	for (IBuilderTask* task : arrived) {
		if (!task->IsDead()) {
			task->Update();
		}
	}

	if (buildIterator >= buildUpdates.size()) {
		buildIterator = 0;
	}

	int lastFrame = circuit->GetLastFrame();
	// stagger the Update's
	unsigned int n = (buildUpdates.size() / TEAM_SLOWUPDATE_RATE) + 1;

	while ((buildIterator < buildUpdates.size()) && (n != 0)) {
		IUnitTask* task = buildUpdates[buildIterator];
		if (task->IsDead()) {
			buildUpdates[buildIterator] = buildUpdates.back();
			buildUpdates.pop_back();
			ReleaseDeadTask(task);  // delete task (a unit still on it is moved off first)
		} else {
			int frame = task->GetLastTouched();
			int timeout = task->GetTimeout();
			if ((frame != -1) && (timeout > 0) && (lastFrame - frame >= timeout)) {
				AbortTask(task);
			} else {
				task->Update();
			}
			++buildIterator;
			n--;
		}
	}
}

int CBuilderManager::SRestore::CellOf(const AIFloat3& pos) const
{
	const float cellSize = CELL * SQUARE_SIZE;
	const int x = utils::clamp(int(pos.x / cellSize), 0, cellsX - 1);
	const int z = utils::clamp(int(pos.z / cellSize), 0, cellsZ - 1);
	return z * cellsX + x;
}

AIFloat3 CBuilderManager::SRestore::CellPos(int cell, float offset) const
{
	const float cellSize = CELL * SQUARE_SIZE;
	// ZK keeps terraform points inside the map: the max corner stays a terraform square (16 elmos) off the edge
	return AIFloat3(std::min((cell % cellsX + offset) * cellSize, CTerrainManager::GetTerrainWidth() - 2.f * SQUARE_SIZE), 0.f,
					std::min((cell / cellsX + offset) * cellSize, CTerrainManager::GetTerrainHeight() - 2.f * SQUARE_SIZE));
}

void CBuilderManager::ScanRestore()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	const FloatVec& start = circuit->GetTerrainManager()->GetStartHeightMap();
	const FloatVec& now = restore.scanned->heightMap;
	const int width = circuit->GetMap()->GetWidth();
	if ((width <= 0) || now.empty() || (start.size() != now.size())) {
		return;
	}
	const int height = now.size() / width;
	if (restore.grid.empty()) {
		restore.cellsX = (width + SRestore::CELL - 1) / SRestore::CELL;
		restore.cellsZ = (height + SRestore::CELL - 1) / SRestore::CELL;
		restore.grid.resize(restore.cellsX * restore.cellsZ);
	}
	const int frame = circuit->GetLastFrame();
	restore.dugCount = 0;
	for (int cz = 0; cz < restore.cellsZ; ++cz) {
		const int zEnd = std::min((cz + 1) * SRestore::CELL, height);
		for (int cx = 0; cx < restore.cellsX; ++cx) {
			const int xEnd = std::min((cx + 1) * SRestore::CELL, width);
			int samples = 0;
			int off = 0;
			for (int z = cz * SRestore::CELL; z < zEnd; z += 2) {  // every other square: 64 samples a cell
				for (int x = cx * SRestore::CELL, i = z * width + x; x < xEnd; x += 2, i += 2) {
					++samples;
					if (std::fabs(now[i] - start[i]) >= restore.depth) {
						++off;
					}
				}
			}
			SRestore::SCell& cell = restore.grid[cz * restore.cellsX + cx];
			cell.isDug = (off > 0) && (off >= restore.share * samples);
			if (cell.isDug) {
				++restore.dugCount;
			} else if (cell.until < frame) {
				cell.tries = 0;  // back at the start height and not held: a new dig there gets new tries
				cell.backoff = 0;
			}
		}
	}
}

void CBuilderManager::UpdateRestore()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	const SAreaData* areaData = circuit->GetTerrainManager()->GetAreaData();
	if (restore.scanned != areaData) {  // the heightmap is fetched again every 10 s
		restore.scanned = areaData;
		ScanRestore();
	}
	std::vector<SRestore::SCell>& grid = restore.grid;
	if (grid.empty()) {
		return;
	}
	const int frame = circuit->GetLastFrame();

	// An ally's terraform (its terraunit; ours are our restores) gives its cell up while it stays dug: no tug-of-war
	// over its walls and ramps. An allied building skips its cell (its levelled pad is off the start height too):
	// looked up only while some cell is dug
	const CCircuitDef::Id terraId = terraDef->GetId();
	circuit->UpdateFriendlyUnits();
	for (const auto& kv : circuit->GetFriendlyUnits()) {
		CAllyUnit* au = kv.second;
		const CCircuitDef* cdef = au->GetCircuitDef();
		if (cdef == nullptr) {
			continue;
		}
		if (cdef->GetId() == terraId) {
			if (circuit->GetTeamUnit(au->GetId()) == nullptr) {
				SRestore::SCell& cell = grid[restore.CellOf(au->GetPos(frame))];
				cell.tries = restore.maxTries;
				cell.until = std::max(cell.until, frame + restore.cooldown);  // over the heightmap's lag once it's done
			}
		} else if (!cdef->IsMobile() && (restore.dugCount > 0)) {
			grid[restore.CellOf(au->GetPos(frame))].buildingFrame = frame;
		}
	}
	// A known enemy on or next to a cell: ZK makes terraform 20x slower near enemies, and it may be digging there
	for (const auto& kv : circuit->GetEnemyManager()->GetEnemyUnits()) {
		const CEnemyUnit* enemy = kv.second;
		if (!enemy->IsInRadarOrLOS()) {
			continue;
		}
		const int c = restore.CellOf(enemy->GetPos());
		const int cx = c % restore.cellsX;
		const int cz = c / restore.cellsX;
		for (int z = std::max(cz - 1, 0); z <= std::min(cz + 1, restore.cellsZ - 1); ++z) {
			for (int x = std::max(cx - 1, 0); x <= std::min(cx + 1, restore.cellsX - 1); ++x) {
				SRestore::SCell& cell = grid[z * restore.cellsX + x];
				if (cell.enemyFrame < frame - SRestore::INTERVAL) {
					cell.enemySince = frame;  // not seen on the last update: a new run
				}
				cell.enemyFrame = frame;
			}
		}
	}

	// One pass over the cells. A job is kept while a builder is on it and its cell is safe. Otherwise it is dropped:
	// one no builder took is chosen again right here, by where the builders are now; one whose cell turned unsafe
	// (a known enemy near for restore.grace, or threat our army doesn't cover) stops its builders and its cell backs
	// off (OnRestoreEnd). Then open cells by their nearest builder, within restore.range. While stalling no
	// constructor takes a terraform job (IsStallSpend): don't make jobs only to drop them
	const bool isStalling = circuit->GetEconomyManager()->IsStalling();
	const float sqRange = SQUARE(restore.range);
	int jobCount = 0;
	int skips[SRestore::SKIP_COUNT] = {};  // dug cells without a job, by the first rule that stopped them (the log)
	std::vector<std::pair<float, int>> candidates;  // sqDist to the nearest builder, cell
	for (int c = 0; c < (int)grid.size(); ++c) {
		SRestore::SCell& cell = grid[c];
		const bool isEnemy = (cell.enemyFrame == frame);
		const AIFloat3 center = restore.CellPos(c, 0.5f);
		if (cell.task != nullptr) {
			CBRestoreTask* task = cell.task;
			// A passing scout or radar dot doesn't drop a working job; ZK's 20x slowdown lasts only while it's there
			const bool isEnemyStay = isEnemy && (frame - cell.enemySince >= restore.grace);
			const bool isThreat = !isEnemyStay && !IsRestoreSafe(nullptr, center, task->IsStarted());
			if (!task->GetAssignees().empty() && !isEnemyStay && !isThreat) {
				++jobCount;
				continue;
			}
			task->SetDropCause(isEnemyStay ? SRestore::DROP_ENEMY
					: isThreat ? SRestore::DROP_THREAT : SRestore::DROP_OTHER);
			AbortTask(task);  // OnRestoreEnd clears the cell's task and sets its hold; the grid stays as it is
		}
		if (!cell.isDug) {
			continue;
		}
		const SRestore::Skip skip = (cell.until >= frame) ? SRestore::SKIP_HELD
				: (cell.tries >= restore.maxTries) ? SRestore::SKIP_TRIES
				: (cell.buildingFrame == frame) ? SRestore::SKIP_BUILDING
				: isEnemy ? SRestore::SKIP_ENEMY
				: !IsRestoreSafe(nullptr, center) ? SRestore::SKIP_THREAT
				: isStalling ? SRestore::SKIP_STALL
				: SRestore::SKIP_COUNT;
		if (skip != SRestore::SKIP_COUNT) {
			++skips[skip];
			continue;
		}
		float minSqDist = std::numeric_limits<float>::max();
		for (CCircuitUnit* worker : workers) {
			minSqDist = std::min(minSqDist, worker->GetPos(frame).SqDistance2D(center));
		}
		if (minSqDist <= sqRange) {
			candidates.emplace_back(minSqDist, c);
		} else {
			++skips[SRestore::SKIP_FAR];
		}
	}
	const int count = utils::clamp<int>(restore.maxTasks - jobCount, 0, candidates.size());
	std::partial_sort(candidates.begin(), candidates.begin() + count, candidates.end());
	for (int i = 0; i < count; ++i) {
		const int c = candidates[i].second;
		CBRestoreTask* task = new CBRestoreTask(this, restore.priority, c);
		buildTasks[static_cast<IBuilderTask::BT>(IBuilderTask::BuildType::TERRAFORM)].insert(task);
		buildTasksCount++;
		buildUpdates.push_back(task);
		grid[c].task = task;
	}
	skips[SRestore::SKIP_CAP] = candidates.size() - count;

	if ((restore.logInterval <= 0) || (frame < restore.logFrame + restore.logInterval)) {
		return;
	}
	const int* drops = restore.drops;
	int dropCount = 0;
	for (int i = 0; i < SRestore::DROP_COUNT; ++i) {
		dropCount += drops[i];
	}
	if ((restore.dugCount > 0) || (restore.done > 0) || (dropCount > 0)) {
		circuit->DLOG("RESTORE: %i dug, %i working, %i open | no job: %i held, %i given up, %i building, %i enemy, %i threat,"
				" %i stalling, %i far, %i over the cap | last %i s: %i done, dropped %i enemy, %i threat, %i path, %i hit,"
				" %i other",
				restore.dugCount, jobCount, count,
				skips[SRestore::SKIP_HELD], skips[SRestore::SKIP_TRIES], skips[SRestore::SKIP_BUILDING],
				skips[SRestore::SKIP_ENEMY], skips[SRestore::SKIP_THREAT], skips[SRestore::SKIP_STALL],
				skips[SRestore::SKIP_FAR], skips[SRestore::SKIP_CAP],
				(frame - restore.logFrame) / FRAMES_PER_SEC, restore.done,
				drops[SRestore::DROP_ENEMY], drops[SRestore::DROP_THREAT], drops[SRestore::DROP_PATH],
				drops[SRestore::DROP_HIT], drops[SRestore::DROP_OTHER]);
	}
	restore.logFrame = frame;
	restore.done = 0;
	std::fill(std::begin(restore.drops), std::end(restore.drops), 0);
}

bool CBuilderManager::IsRestoreSafe(CCircuitUnit* unit, const AIFloat3& pos, bool isKeep)
{
	const CThreatMap* threatMap = circuit->GetThreatMap();
	const float threat = (unit != nullptr) ? threatMap->GetPlainThreatAt(unit, pos) : threatMap->GetAllThreatAt(pos);
	if (threat <= THREAT_MIN) {
		return true;
	}
	if (restore.cover <= 0.f) {
		return false;
	}
	// Our armed units and static defences within restore.coverRadius, as builder flee counts cover (power and threat
	// share a scale). Not the influence map: it spreads each unit about 4x its weapon reach, a territory measure
	const float need = restore.cover * threat * (isKeep ? 0.5f : 1.f);
	return GetCommCover(pos, restore.coverRadius, -1, need) >= need;
}

void CBuilderManager::OnRestoreEnd(CBRestoreTask* task, bool done)
{
	const int c = task->GetCell();
	if ((c >= (int)restore.grid.size()) || (restore.grid[c].task != task)) {
		return;
	}
	SRestore::SCell& cell = restore.grid[c];
	cell.task = nullptr;
	if (!task->IsAssigned()) {
		return;  // no builder took it: it's chosen again on the next update
	}
	// A builder was on it: wait for the heightmap (10 s). A drop is danger or failure (enemy near, threat on the way,
	// a builder hit or killed, unreachable): back off, 1x, 2x, 4x, 8x cooldown, until a job finishes
	if (done) {
		++restore.done;
		++cell.tries;  // still dug after <tries> finished jobs: something (a building, the enemy) keeps it so
		cell.backoff = 0;
	} else {
		++restore.drops[task->GetDropCause()];
		cell.backoff = (cell.backoff > 0) ? std::min(cell.backoff * 2, restore.cooldown * 8) : restore.cooldown;
	}
	cell.until = std::max(cell.until, circuit->GetLastFrame() + (done ? restore.cooldown : cell.backoff));
}

void CBuilderManager::UpdateAreaUsers()
{
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	buildAreas.clear();
	for (auto mtId : workerMobileTypes) {
		for (auto& area : terrainMgr->GetMobileTypeById(mtId)->area) {
			buildAreas[&area] = std::map<CCircuitDef*, int>();
		}
	}
	buildAreas[nullptr] = std::map<CCircuitDef*, int>();  // air

	for (auto& kv : circuit->GetTeamUnits()) {
		CCircuitUnit* unit = kv.second;
		if (workerDefs.find(unit->GetCircuitDef()) != workerDefs.end()) {
			++buildAreas[unit->GetArea()][unit->GetCircuitDef()];
		}
	}

	std::set<IBuilderTask*> removeTasks;
	for (auto& tasks : buildTasks) {
		for (IBuilderTask* task : tasks) {
			CCircuitDef* cdef = task->GetBuildDef();
			if ((cdef != nullptr) && (task->GetTarget() == nullptr) && !IsBuilderInArea(cdef, task->GetPosition())) {
				removeTasks.insert(task);
			}
		}
	}
	for (IBuilderTask* task : removeTasks) {
		AbortTask(task);
	}
}

void CBuilderManager::Load(std::istream& is)
{
//	std::streamsize y;
//	int yo, yoyo;
//	is >> y;
//	is.seekg(is.tellg() + std::streampos(sizeof('\n')));
//	is.read(reinterpret_cast<char*>(&yo), sizeof(yo));
//	is.read(reinterpret_cast<char*>(&yoyo), sizeof(yoyo));
//	circuit->LOG("LOAD ID: %i | %i | %i", y, yo, yoyo);

	/*
	 * Restore data
	 */
//	for (IUnitTask* task : buildUpdates) {
//		if (task->GetType() != IUnitTask::Type::BUILDER) {
//			continue;
//		}
//		IBuilderTask* bt = static_cast<IBuilderTask*>(task);
//		if (bt->GetBuildType() < IBuilderTask::BuildType::_SIZE_) {
//			buildTasks[static_cast<IBuilderTask::BT>(bt->GetBuildType())].insert(bt);
//			buildTasksCount++;
//		}
//	}
}

void CBuilderManager::Save(std::ostream& os) const
{
//	std::stringstream tmp;
//	int i = circuit->GetSkirmishAIId();
//	tmp.write(reinterpret_cast<const char*>(&i), sizeof(i));
//	i = 42;
//	tmp.write(reinterpret_cast<const char*>(&i), sizeof(i));
//	os << std::streamsize(1024) << '\n' << tmp.rdbuf();

	/*
	 * Save tasks
	 */
//	int size = buildUpdates.size();
//	os.write(reinterpret_cast<const char*>(&size), sizeof(size));
//	for (IUnitTask* task : buildUpdates) {
//		os << *task;
//	}
//	os.write(reinterpret_cast<const char*>(&buildIterator), sizeof(buildIterator));
}

} // namespace circuit
