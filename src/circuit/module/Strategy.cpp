/*
 * Strategy.cpp
 *
 *  Created on: Dec 21, 2026
 *      Author: Claude
 */

#include "module/Strategy.h"
#include "module/StrategyGrid.h"
#include "module/AttackBalance.h"
#include "module/EconomyManager.h"
#include "module/MilitaryManager.h"
#include "module/RaidDefence.h"
#include "module/SetPiece.h"
#include "map/InfluenceMap.h"
#include "map/MapManager.h"
#include "map/ThreatMap.h"
#include "resource/MetalManager.h"
#include "task/fighter/AttackTask.h"
#include "terrain/ChokeMap.h"
#include "terrain/TerrainData.h"
#include "terrain/TerrainManager.h"
#include "terrain/TrafficField.h"
#include "unit/CircuitUnit.h"
#include "unit/ally/AllyTeam.h"
#include "unit/ally/AllyUnit.h"
#include "unit/enemy/EnemyManager.h"
#include "unit/enemy/EnemyUnit.h"
#include "CircuitAI.h"
#include "util/Scheduler.h"
#include "util/Utils.h"

#include "Drawer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <unordered_set>

namespace circuit {

using namespace springai;

static constexpr float NO_TIME = std::numeric_limits<float>::max();
static constexpr float APPROACH_BAND = 256.f;  // GetApproach walks are cached in bands of this many elmos
static constexpr int APPROACH_NEW_MAX = 16;  // new GetApproach walks per cycle at most (main thread)
static constexpr int SUMMARY_CYCLES = 10;  // the cycle summary line every this many cycles
static constexpr int STALE_FRAMES = FRAMES_PER_SEC * 20;  // a cycle in flight this long is given up
// Group maps stop at this x the horizon of walking: a farther objective's gain (value / travel) is rarely the best, and
// a map over the whole map costs ~3x as much
static constexpr float GROUP_MAP_HORIZONS = 2.f;

static constexpr int ARRIVAL_AGE_FRAMES = FRAMES_PER_SEC * 6;  // an older arrival map isn't used (or 3 intervals)

static float MsSince(const std::chrono::steady_clock::time_point& t0)
{
	return std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

struct CStrategy::SCycle {
	int serial = 0;
	int frame = 0;
	std::chrono::steady_clock::time_point startTime;
	SConfig cfg;
	float coverWeight = 1.f;
	std::map<int, std::shared_ptr<const CStrategyGrid>> grids;  // by movement type

	/*
	 * The snapshot
	 */
	struct SGroup {
		CAttackTask* task;  // main thread only; nullptr once the task ended (OnTaskEnd)
		int leaderId;
		AIFloat3 pos;
		int mobileId;
		int classIdx = -1;  // eligible groups: their movement class
		int mapIdx = -1;  // ... and their map in it
		float speed;
		float strength;  // GetOwnForce: the balance's
		float wall;  // its pick allowance at the leader: its map's walls
		int layer;  // its threat layer (LayerOf): the one GetTaskThreatAt reads for it
		bool isEligible;  // the controller's: nothing of higher priority has it, its balance hasn't flagged it
		bool isFree;  // ... and capped FindTarget would keep no target
		bool isMoved;  // free, or eligible and committed: the controller moves it (never value, never an ally)
		bool isCounted;  // the arrival map: neither fleeing nor outnumbered
		float range;  // its fire range against ground
	};
	std::vector<SGroup> groups;
	std::vector<CEnemyManager::SBlobMember> ourValue;  // threat: metal
	std::vector<CEnemyManager::SBlobMember> enemyValue;
	struct SArmed {
		AIFloat3 pos;
		float threat;
		float seen;
		float speed;
		float range;
		int mobileId;
		int id;
		CArrivalMap::SReach reach;  // range by what it is against
		bool isLeftOut;  // a higher-priority system answers it (below): only the arrival map counts it
		int blob = -1;  // its blob, in blobs or leftBlobs
	};
	std::vector<SArmed> enemyArmed;  // the blobs' members
	struct SAlly {
		AIFloat3 pos;
		float power;
		float range;
		bool isGroup;  // in one of our attack groups (the arrival map has the group)
		int id;
		CArrivalMap::SReach reach;
	};
	std::vector<SAlly> allies;  // allied armed mobiles no controller on our team moves
	std::vector<SAlly> boardAllies;  // those an allied CircuitAI's controller moves: only the arrival map counts them
	std::vector<CAllyTeam::SStrategyCommit> allyCommits;  // allied CircuitAIs' commitments
	std::vector<AIFloat3> allyCovered;
	std::map<int, std::vector<float>> defend;  // per blob movement type: our side's static defence per node

	/*
	 * Clustering (first job)
	 */
	struct SCluster {
		AIFloat3 pos;
		float metal;
		bool isOurs;
		std::vector<std::pair<float, float>> steps;  // blobs that reach it: (arrival + delay, seen x fade x strength)
		float kSum = 0.f;
		float w = 0.f;  // max over blobs of seen x fade(arrival): how soon and how surely a blob can reach it
		bool IsCounted() const { return !isOurs || (w > 0.f); }  // ours count only while a blob can reach them
		// The share of the threat to it that a group arriving at t beats: blobs arriving (+ delay) after t
		float Share(float t) const {
			if (kSum <= 0.f) {
				return 1.f;
			}
			float beaten = 0.f;
			for (auto it = steps.rbegin(); (it != steps.rend()) && (t < it->first); ++it) {
				beaten += it->second;
			}
			return beaten / kSum;
		}
	};
	std::vector<SCluster> clusters;
	int ourClusterCount = 0;
	struct SBlob {
		AIFloat3 pos;
		float strength = 0.f;
		float seen = 0.f;
		float speed = 0.f;
		float range = 0.f;
		CArrivalMap::SReach reach = {0.f, 0.f};  // range by what it is against, for the arrival map
		int mobileId;
		const CStrategyGrid* grid = nullptr;
		int count = 0;
		CStrategyGrid::SSparse map;
		float GetTime(const AIFloat3& pos) const {  // to come within its range of pos
			const float length = map.Get(grid->FindNode(pos));
			return (length == CStrategyGrid::NO_LENGTH) ? NO_TIME : std::max(length - range, 0.f) / speed;
		}
	};
	std::vector<SBlob> blobs;
	std::vector<SBlob> leftBlobs;  // of the enemies left out here (SArmed::isLeftOut)
	// Every blob that can come within range of pos within the horizon: (arrival + delay, seen x fade x strength).
	// outW: the highest seen x fade among them
	void GetBlobArrivals(const AIFloat3& pos, std::vector<std::pair<float, float>>& out, float* outW = nullptr) const {
		for (const SBlob& b : blobs) {
			const float t = b.GetTime(pos);
			const float fade = (t == NO_TIME) ? 0.f : CAttackBalance::GetFade(t, cfg.horizon);
			if (fade > 0.f) {
				out.push_back({t + cfg.delay, b.seen * fade * b.strength});
				if (outW != nullptr) {
					*outW = std::max(*outW, b.seen * fade);
				}
			}
		}
	}

	/*
	 * Movement classes of the groups it moves (their maps in one job: RunClass)
	 */
	struct SClass {
		int mobileId;
		std::shared_ptr<const CStrategyGrid> grid;
		float speed = 0.f;  // its eligible groups' average
		float wall = 0.f;  // its strongest moved group's allowance
		int layer = 0;  // ... and that group's threat layer: the target maps'
		std::map<int, std::vector<float>> nodeThreat;  // by layer: enemy threat per node (main thread, before the jobs)
		std::vector<int> groupIdx;  // its eligible groups
		std::vector<std::vector<float>> groupMaps;  // parallel to groupIdx: dense lengths
		std::vector<CStrategyGrid::SSparse> targetMaps;  // per cluster: from it, out to the horizon (if it counts)
		std::vector<std::shared_ptr<const std::vector<std::pair<int, float>>>> approach;  // per cluster (ours)
		std::vector<float> race;
		std::vector<int> peaks;
		float ms = 0.f;  // its maps, race and peaks
	};
	std::vector<SClass> classes;
	int trafficWidth = 0;
	int trafficHeight = 0;
	int trafficCell = 1;
	float clusterMs = 0.f;
	float approachMs = 0.f;
	float snapshotMs = 0.f;

	// The arrival map (quota.arrival_map), made beside it. isRecruit false: nothing for the controller to move, the cycle
	// only makes the map
	bool isRecruit = true;
	std::shared_ptr<CArrivalMap> arrival;  // nullptr: off
	std::map<std::pair<int, int>, std::vector<float>> loneThreat;  // nodeThreat of the groups in no class: (type, layer)
	int squareCount = 0;  // path squares on the map

	// A cluster's worth from a node t seconds from it, by the share of its threat a group there beats at tShare: ours,
	// its metal x how surely a blob reaches it x the cover weight x the choke bonus at the node's traffic cell; theirs,
	// its metal faded by t
	float Worth(const SClass& k, int xi, float t, float tShare, int cell) const {
		const SCluster& x = clusters[xi];
		const float share = x.Share(tShare);
		if (share <= 0.f) {
			return 0.f;
		}
		return x.isOurs ? coverWeight * x.metal * x.w * share * (1.f + cfg.chokeBonus * GetApproach(k, xi, cell))
				: x.metal * CAttackBalance::GetFade(t, cfg.horizon) * share;
	}
	// Threat layers: amphibious or surface, squad threat or plain (never the raid view: attack groups)
	static int LayerOf(bool isAmph, bool isSquad) { return (isAmph ? 2 : 0) + (isSquad ? 1 : 0); }
	static const float* GetLayer(const CThreatMap* threatMap, int layer) {
		const bool isSquad = (layer & 1) != 0;
		return (layer & 2) ? threatMap->GetAmphLayer(false, isSquad) : threatMap->GetSurfLayer(false, isSquad);
	}
	int GetTrafficCell(const AIFloat3& p) const {
		const int x = utils::clamp(int(p.x) / trafficCell, 0, std::max(trafficWidth - 1, 0));
		const int z = utils::clamp(int(p.z) / trafficCell, 0, std::max(trafficHeight - 1, 0));
		return z * trafficWidth + x;
	}
	float GetApproach(const SClass& k, int cluster, int cell) const {
		const auto& a = k.approach[cluster];
		if (a == nullptr) {
			return 0.f;
		}
		auto it = std::lower_bound(a->begin(), a->end(), cell,
				[](const std::pair<int, float>& e, int c) { return e.first < c; });
		return ((it != a->end()) && (it->first == cell)) ? it->second : 0.f;
	}
};

CStrategy::CStrategy(CCircuitAI* circuit, const SConfig& cfg)
		: circuit(circuit)
		, cfg(cfg)
		, serial(0)
		, cycleCount(0)
{
}

CStrategy::~CStrategy()
{
}

void CStrategy::OnTaskEnd(IFighterTask* task)
{
	commits.erase(task);
	if (task->GetFightType() == IFighterTask::FightType::ATTACK) {
		static_cast<CAttackTask*>(task)->SetObjective(-RgtVector);  // a dormant task wakes with none
	}
	// The arrival map only compares tasks, but a new one may get this one's address
	if (arrivalMap != nullptr) {
		arrivalMap->OnTaskEnd(task);
	}
	if (pending != nullptr) {
		for (SCycle::SGroup& g : pending->groups) {
			if (g.task == task) {
				g.task = nullptr;  // the jobs never read it: recruitment skips the group
			}
		}
	}
}

void CStrategy::Update()
{
	if (pending != nullptr) {
		if (circuit->GetLastFrame() - pending->frame < STALE_FRAMES) {
			++stats.busySkips;  // the last cycle is still on the work queue
			return;
		}
		// Its jobs never came back (dropped with the scheduler): start afresh, and ignore them if they do
		circuit->DLOG("STRATEGY cycle from frame %i lost, starting a new one", pending->frame);
		pending = nullptr;
	}
	auto c = std::make_shared<SCycle>();
	c->serial = ++serial;
	const bool isCycle = Snapshot(*c);
	if (!isCycle || !c->isRecruit) {
		// Nothing to move. Allies read no commitment of ours: the last board may hold one a task's end has erased since
		if (cfg.isAllyShare) {
			circuit->GetAllyTeam()->SetStrategyBoard(circuit->GetSkirmishAIId(), CAllyTeam::SStrategyBoard());
		}
	}
	if (!isCycle) {
		return;
	}
	pending = c;
	const int s = c->serial;
	circuit->GetScheduler()->RunParallelTask(std::make_shared<CGameTask>([c]() { RunClusters(*c); }),
			std::make_shared<CGameTask>([this, c, s]() {
				if (s == serial) {
					OnClusters(c);
				}
			}));
}

bool CStrategy::Snapshot(SCycle& c)
{
	const auto t0 = std::chrono::steady_clock::now();
	c.startTime = t0;
	c.frame = circuit->GetLastFrame();
	c.cfg = cfg;
	const int frame = c.frame;
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	CAllyTeam* allyTeam = circuit->GetAllyTeam();

	// Cover weight: by the army ratio economy.ms_pull_army uses; an even one while no enemy army is known
	float enemyPerTeam = 0.f, ours = 0.f;
	const float ratio = militaryMgr->GetEnemyArmyRatio(enemyPerTeam, ours);
	c.coverWeight = utils::eval_curve(cfg.coverCurve, (ratio < 0.f) ? 1.f : ratio);

	// Grids by movement type, shared by the ally team; rebuilt when the type's areas are (a terraform changed where it
	// can go: not on every crater). Newer only: allies take the new areas a few frames apart
	const SAreaData* areaData = terrainMgr->GetAreaData();
	auto& sharedGrids = allyTeam->GetStrategyGrids();
	auto ensureGrid = [&](int mobileId) -> bool {
		if (c.grids.find(mobileId) != c.grids.end()) {
			return true;
		}
		if ((mobileId < 0) || (mobileId >= static_cast<int>(areaData->mobileType.size()))) {
			return false;
		}
		const int version = areaData->mobileType[mobileId].areaVersion;
		auto it = sharedGrids.find(mobileId);
		if ((it == sharedGrids.end()) || (it->second->GetVersion() < version)) {
			const auto tg = std::chrono::steady_clock::now();
			auto grid = std::make_shared<const CStrategyGrid>(areaData, mobileId, terrainMgr->GetSectorXSize(),
					terrainMgr->GetSectorZSize(), terrainMgr->GetConvertStoP(), version);
			circuit->DLOG("STRATEGY grid for movement type %i: %i nodes, built in %.1f ms", mobileId,
					grid->GetNodeCount(), MsSince(tg));
			it = sharedGrids.insert_or_assign(mobileId, std::move(grid)).first;
		}
		c.grids[mobileId] = it->second;
		return true;
	};

	// Allied CircuitAIs' boards (posted within the last 3 intervals): the units every one moves; the commitments and
	// clusters of those with a lower id. The lowest plans as if alone and each other plans around those before it: a
	// cycle reads the boards of the cycle before, so two AIs reading each other would drop a shared cluster together,
	// take it again together, and so on
	std::unordered_set<ICoreUnit::Id> moved;  // the units of the groups a controller moves: ours and allies'
	if (cfg.isAllyShare) {
		const int aiId = circuit->GetSkirmishAIId();
		for (const auto& kv : allyTeam->GetStrategyBoards()) {
			const CAllyTeam::SStrategyBoard& board = kv.second;
			if ((kv.first == aiId) || (frame - board.frame > 3 * cfg.intervalFrames)) {
				continue;
			}
			moved.insert(board.unitIds.begin(), board.unitIds.end());
			if (kv.first < aiId) {
				c.allyCommits.insert(c.allyCommits.end(), board.commits.begin(), board.commits.end());
				c.allyCovered.insert(c.allyCovered.end(), board.covered.begin(), board.covered.end());
			}
		}
	}

	// Our ground attack groups (commander attacks are kept off this list)
	for (IFighterTask* t : militaryMgr->GetTasks(IFighterTask::FightType::ATTACK)) {
		CAttackTask* task = static_cast<CAttackTask*>(t);
		CCircuitUnit* leader = task->GetLeader();
		if (task->IsDead() || (leader == nullptr)) {
			continue;
		}
		CCircuitDef* cdef = leader->GetCircuitDef();
		if (cdef->IsAbleToFly() || !ensureGrid(cdef->GetMobileId())) {
			continue;
		}
		SCycle::SGroup g;
		g.task = task;
		g.leaderId = leader->GetId();
		g.pos = leader->GetPos(frame);
		g.mobileId = cdef->GetMobileId();
		g.speed = std::max(task->GetLowestSpeed(), 1.f);
		g.strength = task->GetStrategyForce(frame);
		g.wall = task->GetStrategyWall(frame);
		g.layer = SCycle::LayerOf(cdef->IsAmphibious(), task->IsSquadThreat());
		g.isEligible = !task->IsStrategyTaken();
		g.isFree = g.isEligible && !task->IsStrategyBusy(cfg.cap, frame);
		// A group in a fight with no commitment is no one's: value, and an ally where it stands
		g.isMoved = g.isFree || (g.isEligible && (commits.find(task) != commits.end()));
		g.isCounted = !task->IsFleeing(frame) && !task->IsOutnumbered();
		g.range = task->GetStrategyRange();
		if (g.isMoved) {
			for (CCircuitUnit* unit : task->GetAssignees()) {
				moved.insert(unit->GetId());
			}
		}
		c.groups.push_back(g);
	}
	const bool isAnyMoved = std::any_of(c.groups.begin(), c.groups.end(),
			[](const SCycle::SGroup& g) { return g.isMoved; });
	c.isRecruit = isAnyMoved || !commits.empty();
	// The arrival map: for attack groups, and what ranks its targets by it with no route map of its own there: cluster
	// attacks (any fighter may be in one), and a set piece's wave (raid groups alone may make one)
	const bool isArrival = cfg.arrival.isOn && (!c.groups.empty()
			|| !militaryMgr->GetTasks(IFighterTask::FightType::CLUSTER).empty()
			|| (militaryMgr->GetSetPiece()->IsLive() && !militaryMgr->GetTasks(IFighterTask::FightType::RAID).empty()));
	if (!c.isRecruit && !isArrival) {
		return false;  // nothing to move: the rest of the snapshot isn't needed
	}
	if (isArrival) {
		const CAttackBalance* balance = militaryMgr->GetAttackBalance();
		c.arrival = std::make_shared<CArrivalMap>(cfg.arrival, cfg.arrivalDelay,
				balance->GetLine(CAttackBalance::Line::PICK));
		c.arrival->frame = frame;
		c.squareCount = terrainMgr->GetSectorXSize() * terrainMgr->GetSectorZSize();
	}
	// Movement classes: those of the groups it moves. Speed: their average; wall and layer: their strongest's
	for (int gi = 0; gi < static_cast<int>(c.groups.size()); ++gi) {
		SCycle::SGroup& g = c.groups[gi];
		if (!g.isMoved) {
			continue;
		}
		auto it = std::find_if(c.classes.begin(), c.classes.end(),
				[&g](const SCycle::SClass& k) { return k.mobileId == g.mobileId; });
		if (it == c.classes.end()) {
			c.classes.emplace_back();
			it = std::prev(c.classes.end());
			it->mobileId = g.mobileId;
			it->grid = c.grids[g.mobileId];
		}
		if (it->groupIdx.empty() || (g.wall > it->wall)) {
			it->wall = g.wall;
			it->layer = g.layer;
		}
		g.classIdx = std::distance(c.classes.begin(), it);
		g.mapIdx = it->groupIdx.size();
		it->groupIdx.push_back(gi);
		it->speed += g.speed;
	}
	for (SCycle::SClass& k : c.classes) {
		k.speed /= k.groupIdx.size();
		k.groupMaps.resize(k.groupIdx.size());
	}

	// Enemies: value (every unit and building we know, but aircraft) and the blobs' members (armed ground mobiles),
	// where they were last seen. Out of sight, mobiles fade by quota.enemy_half_life; buildings count in full, as the
	// balance counts them. Enemies a higher-priority system answers (a raid raid defence tracks, set piece's target)
	// are left out
	CMetalManager* metalMgr = circuit->GetMetalManager();
	const CMetalData::Metals& spots = metalMgr->GetSpots();
	std::vector<bool> isSpotBuilt(spots.size(), false);
	// A unit's worth: its metal cost, and a mex's spot income over raid defence's INCOME_SEC. Marks the spot built
	auto worthOf = [&](const CCircuitDef* cdef, const AIFloat3& pos, float cost) {
		const int index = cdef->IsMex() ? metalMgr->FindNearestSpot(pos) : -1;
		if ((index < 0) || (spots[index].position.SqDistance2D(pos) >= SQUARE(SQUARE_SIZE * 8))) {
			return cost;
		}
		isSpotBuilt[index] = true;
		return cost + spots[index].income * CRaidDefence::INCOME_SEC;
	};
	const float halfLife = militaryMgr->GetEnemyHalfLife();
	const CRaidDefence* raidDefence = militaryMgr->GetRaidDefence();
	const CSetPiece* setPiece = militaryMgr->GetSetPiece();
	for (const auto& kv : circuit->GetMapManager()->GetHostileUnits()) {
		const CEnemyUnit* e = kv.second;
		const CCircuitDef* edef = e->GetCircuitDef();
		if ((edef == nullptr) || e->IsHidden()) {
			continue;
		}
		const float worth = worthOf(edef, e->GetPos(), e->GetCost());
		const bool isLeftOut = raidDefence->IsTrackedMember(kv.first) || setPiece->IsMember(kv.first);
		if (edef->IsAbleToFly() || (isLeftOut && !isArrival)) {
			continue;
		}
		const float seen = edef->IsMobile() ? CEnemyManager::GetSeenShare(e, frame, halfLife) : 1.f;
		if (!isLeftOut) {
			c.enemyValue.push_back({e->GetPos(), worth * seen, 1.f});
		}
		if (edef->IsMobile() && !e->IsBeingBuilt() && (edef->HasAntiLand() || edef->HasAntiWater())
			&& (e->GetThreat() > 0.f) && ensureGrid(edef->GetMobileId()))
		{
			float rangeLand, rangeWater;
			CAttackBalance::GetRanges(edef, rangeLand, rangeWater);
			c.enemyArmed.push_back({e->GetPos(), e->GetThreat(), seen, std::max(edef->GetSpeed(), 1.f),
					std::max(rangeLand, rangeWater), edef->GetMobileId(), kv.first, {rangeLand, rangeWater},
					isLeftOut});
		}
	}

	// Our value: everything no controller on our team moves, ours and allies' (but aircraft), and the free mex spots on
	// our held ground at a mex's cost
	for (const auto& kv : allyTeam->GetFriendlyUnits()) {
		CAllyUnit* u = kv.second;
		const CCircuitDef* cdef = u->GetCircuitDef();
		if (cdef == nullptr) {
			continue;
		}
		const AIFloat3& pos = u->GetPos(frame);
		const float worth = worthOf(cdef, pos, cdef->GetCostM());
		if (cdef->IsAbleToFly() || (moved.find(kv.first) != moved.end())) {
			continue;
		}
		c.ourValue.push_back({pos, worth, 1.f});
	}
	CChokeMap* chokeMap = circuit->GetChokeMap();
	const CCircuitDef* mexDef = circuit->GetEconomyManager()->GetMexDef();
	if (chokeMap->IsReady() && (mexDef != nullptr)) {
		for (size_t i = 0; i < spots.size(); ++i) {
			if (isSpotBuilt[i]) {
				continue;
			}
			const int region = chokeMap->GetRegionAt(spots[i].position);
			if ((region >= 0) && chokeMap->IsOurGround(region)) {
				c.ourValue.push_back({spots[i].position, mexDef->GetCostM(), 1.f});
			}
		}
	}

	// Allied armed mobiles that count where they stand (ours outside the controller; retreating, fleeing and
	// outnumbered ones left out, as the balance does)
	CInfluenceMap* inflMap = circuit->GetInflMap();
	for (const auto& kv : inflMap->GetMobileArmedPos()) {
		const bool isMoved = (moved.find(kv.first) != moved.end());
		if (isMoved && !isArrival) {
			continue;
		}
		const CCircuitDef* adef = nullptr;
		bool isGroup = false;
		CCircuitUnit* unit = circuit->GetTeamUnit(kv.first);
		if (isMoved && (unit != nullptr)) {
			continue;  // ours: the arrival map has its group
		}
		if (unit != nullptr) {
			const IUnitTask* t = unit->GetTask();
			if ((t != nullptr) && (t->GetType() == IUnitTask::Type::RETREAT)) {
				continue;
			}
			if ((t != nullptr) && (t->GetType() == IUnitTask::Type::FIGHTER)
				&& (static_cast<const IFighterTask*>(t)->GetFightType() == IFighterTask::FightType::ATTACK))
			{
				const CAttackTask* attack = static_cast<const CAttackTask*>(t);
				if (attack->IsFleeing(frame) || attack->IsOutnumbered()) {
					continue;
				}
				isGroup = std::any_of(c.groups.begin(), c.groups.end(),
						[attack](const SCycle::SGroup& g) { return g.task == attack; });
			}
			adef = unit->GetCircuitDef();
		} else {
			CAllyUnit* ally = circuit->GetFriendlyUnit(kv.first);
			adef = (ally != nullptr) ? ally->GetCircuitDef() : nullptr;
		}
		if ((adef == nullptr) || !adef->IsMobile() || adef->IsAbleToFly()) {
			continue;
		}
		float rangeLand, rangeWater;
		CAttackBalance::GetRanges(adef, rangeLand, rangeWater);
		(isMoved ? c.boardAllies : c.allies).push_back({kv.second, adef->GetPower(), std::max(rangeLand, rangeWater), isGroup,
				kv.first, {rangeLand, rangeWater}});
	}

	// Blob maps price our side's static defences (allied too: the influence map's allyDefendInfl)
	for (const SCycle::SArmed& a : c.enemyArmed) {
		std::vector<float>& defend = c.defend[a.mobileId];
		if (!defend.empty()) {
			continue;
		}
		const CStrategyGrid& grid = *c.grids[a.mobileId];
		defend.resize(grid.GetNodeCount());
		for (int n = 0; n < grid.GetNodeCount(); ++n) {
			defend[n] = std::max(inflMap->GetAllyDefendInflAt(grid.GetNode(n).pos), 0.f);
		}
	}
	c.snapshotMs = MsSince(t0);
	return true;
}

void CStrategy::RunClusters(SCycle& c)
{
	const auto t0 = std::chrono::steady_clock::now();
	const float horizon = c.cfg.horizon;
	std::vector<CEnemyManager::SEnemyBlob> out;

	// Value clusters: greedy seeds within BLOB_RADIUS, by metal; ours first. Each stands at its member nearest its
	// metal-weighted centre: the seed (the member with the most metal around it) can jump across a moving army from one
	// cycle to the next, and its strike with it
	auto addClusters = [&](std::vector<CEnemyManager::SBlobMember>& members, bool isOurs) {
		CEnemyManager::MakeBlobs(members, std::numeric_limits<size_t>::max(), out);
		std::vector<std::pair<float, float>> centre(out.size(), {0.f, 0.f});
		for (const CEnemyManager::SBlobMember& m : members) {
			const CEnemyManager::SEnemyBlob& b = out[m.blob];
			const float w = (b.threat > 0.f) ? m.threat / b.threat : 1.f / b.count;
			centre[m.blob].first += m.pos.x * w;
			centre[m.blob].second += m.pos.z * w;
		}
		const size_t first = c.clusters.size();
		for (const CEnemyManager::SEnemyBlob& b : out) {
			c.clusters.push_back({b.pos, b.threat, isOurs});
		}
		std::vector<float> best(out.size(), std::numeric_limits<float>::max());
		for (const CEnemyManager::SBlobMember& m : members) {
			const AIFloat3 p(centre[m.blob].first, m.pos.y, centre[m.blob].second);
			const float sqDist = m.pos.SqDistance2D(p);
			if (sqDist < best[m.blob]) {
				best[m.blob] = sqDist;
				c.clusters[first + m.blob].pos = m.pos;
			}
		}
	};
	if (c.isRecruit) {
		addClusters(c.ourValue, true);
		c.ourClusterCount = c.clusters.size();
		addClusters(c.enemyValue, false);
	}

	// Enemy blobs, per movement type: speed and range are their members' threat-weighted averages. Those left out here
	// make blobs of their own, for the arrival map (its longer route maps: RunArrival)
	CStrategyGrid::SScratch scratch;
	auto addBlobs = [&](bool isLeftOut, std::vector<SCycle::SBlob>& blobs) {
		std::map<int, std::vector<CEnemyManager::SBlobMember>> byType;
		for (int i = 0; i < static_cast<int>(c.enemyArmed.size()); ++i) {
			const SCycle::SArmed& a = c.enemyArmed[i];
			if (a.isLeftOut != isLeftOut) {
				continue;
			}
			CEnemyManager::SBlobMember m{a.pos, a.threat, 1.f};
			m.id = i;
			byType[a.mobileId].push_back(m);
		}
		for (auto& kv : byType) {
			CEnemyManager::MakeBlobs(kv.second, std::numeric_limits<size_t>::max(), out);
			const size_t first = blobs.size();
			for (const CEnemyManager::SEnemyBlob& b : out) {
				SCycle::SBlob blob;
				blob.pos = b.pos;
				blob.mobileId = kv.first;
				blob.grid = c.grids.at(kv.first).get();
				blobs.push_back(blob);
			}
			for (const CEnemyManager::SBlobMember& m : kv.second) {
				if (m.blob < 0) {
					continue;
				}
				SCycle::SArmed& a = c.enemyArmed[m.id];
				a.blob = first + m.blob;
				SCycle::SBlob& blob = blobs[a.blob];
				blob.strength += a.threat;
				blob.seen += a.threat * a.seen;
				blob.speed += a.threat * a.speed;
				blob.range += a.threat * a.range;
				blob.reach.land += a.threat * a.reach.land;
				blob.reach.water += a.threat * a.reach.water;
				++blob.count;
			}
			CStrategyGrid::SPrice price;
			price.threat = &c.defend.at(kv.first);
			for (size_t i = first; i < blobs.size(); ++i) {
				SCycle::SBlob& blob = blobs[i];
				if (blob.strength > 0.f) {
					blob.seen /= blob.strength;
					blob.speed = std::max(blob.speed / blob.strength, 1.f);
					blob.range /= blob.strength;
					blob.reach.land /= blob.strength;
					blob.reach.water /= blob.strength;
				}
				if (isLeftOut) {
					continue;
				}
				// Its map stops where it can't come within range within the horizon
				price.maxLength = blob.range + blob.speed * horizon;
				blob.grid->Run(blob.grid->FindNode(blob.pos), price, scratch, blob.map);
			}
		}
	};
	addBlobs(false, c.blobs);
	if (c.arrival != nullptr) {
		addBlobs(true, c.leftBlobs);
	}

	// Each cluster's threat: every blob that can come within range of it within the horizon
	for (SCycle::SCluster& x : c.clusters) {
		c.GetBlobArrivals(x.pos, x.steps, &x.w);
		std::sort(x.steps.begin(), x.steps.end());
		for (const auto& step : x.steps) {
			x.kSum += step.second;
		}
	}
	c.clusterMs = MsSince(t0);
}

void CStrategy::OnClusters(const std::shared_ptr<SCycle>& c)
{
	const auto t0 = std::chrono::steady_clock::now();

	// The choke bonus: each of our threatened clusters' approach from the traffic field, walked the horizon + delay at
	// the class's speed. GetApproach shares scratch buffers between calls, so it runs here; cached by the cluster's
	// cell and the walk, until the traffic field reblends
	CChokeMap* chokeMap = circuit->GetChokeMap();
	const CTrafficField& traffic = chokeMap->GetTraffic();
	const bool isTraffic = chokeMap->IsReady() && !traffic.IsEmpty() && (c->cfg.chokeBonus > 0.f);
	if (isTraffic) {
		if (chokeMap->GetBlendFrame() != approachFrame) {
			approachFrame = chokeMap->GetBlendFrame();
			approachCache.clear();
			trafficMax = 0.f;
			for (int i = 0; i < traffic.GetWidth() * traffic.GetHeight(); ++i) {
				trafficMax = std::max(trafficMax, traffic.GetAt(i));
			}
		}
		c->trafficWidth = traffic.GetWidth();
		c->trafficHeight = traffic.GetHeight();
		c->trafficCell = std::max(traffic.GetCellSize(), 1);
	}
	int newWalks = 0;
	for (SCycle::SClass& k : c->classes) {
		k.approach.resize(c->clusters.size());
		if (!isTraffic || (trafficMax <= 0.f)) {
			continue;
		}
		const int band = int((c->cfg.horizon + c->cfg.delay) * k.speed / APPROACH_BAND) + 1;
		for (int xi = 0; xi < c->ourClusterCount; ++xi) {
			const SCycle::SCluster& x = c->clusters[xi];
			if (!x.IsCounted()) {
				continue;  // no blob reaches it: it adds nothing to the race
			}
			const int cell = traffic.IndexAt(x.pos.x, x.pos.z);
			auto it = approachCache.find({cell, band});
			if (it == approachCache.end()) {
				if (newWalks >= APPROACH_NEW_MAX) {
					continue;  // the next cycle walks it
				}
				++newWalks;
				auto walk = std::make_shared<std::vector<std::pair<int, float>>>(
						traffic.GetApproach(cell, band * APPROACH_BAND));
				for (auto& cw : *walk) {
					cw.second = std::min(cw.second / trafficMax, 1.f);
				}
				std::sort(walk->begin(), walk->end());
				it = approachCache.insert({{cell, band}, walk}).first;
			}
			k.approach[xi] = it->second;
		}
	}
	c->approachMs = MsSince(t0);

	// Enemy threat per node on each layer the class's maps use (its strongest group's, each group's own), read here:
	// the layers are swapped on the main thread
	const CThreatMap* threatMap = circuit->GetThreatMap();
	for (SCycle::SClass& k : c->classes) {
		auto fill = [&](int layerId) {
			std::vector<float>& threat = k.nodeThreat[layerId];
			if (!threat.empty()) {
				return;
			}
			const float* layer = SCycle::GetLayer(threatMap, layerId);
			threat.resize(k.grid->GetNodeCount());
			for (int n = 0; n < k.grid->GetNodeCount(); ++n) {
				threat[n] = std::max(k.grid->GetMaxAt(layer, n) - THREAT_BASE, 0.f);
			}
		};
		fill(k.layer);
		for (int gi : k.groupIdx) {
			fill(c->groups[gi].layer);
		}
	}

	// The arrival map: the same for the groups in no class, and the allied turrets' cover, as the balance counts it
	if (c->arrival != nullptr) {
		for (const SCycle::SGroup& g : c->groups) {
			const CStrategyGrid& grid = *c->grids.at(g.mobileId);
			if (g.classIdx < 0) {
				std::vector<float>& threat = c->loneThreat[{g.mobileId, g.layer}];
				if (threat.empty()) {
					const float* layer = SCycle::GetLayer(threatMap, g.layer);
					threat.resize(grid.GetNodeCount());
					for (int n = 0; n < grid.GetNodeCount(); ++n) {
						threat[n] = std::max(grid.GetMaxAt(layer, n) - THREAT_BASE, 0.f);
					}
				}
			}
			CArrivalMap::SGround& ground = c->arrival->grounds[&grid];
			if (ground.cover.empty()) {
				ground.cover.resize(grid.GetNodeCount());
				ground.isWater.resize(grid.GetNodeCount());
				for (int n = 0; n < grid.GetNodeCount(); ++n) {
					const AIFloat3& pos = grid.GetNode(n).pos;
					ground.cover[n] = threatMap->GetDefenceCoverAt(pos);
					ground.isWater[n] = threatMap->IsWaterAt(pos) ? 1 : 0;
				}
			}
		}
	}

	// One job for every class's maps (the work queue runs its jobs one at a time, in order: more jobs gain nothing)
	const int s = c->serial;
	circuit->GetScheduler()->RunParallelTask(std::make_shared<CGameTask>([c]() {
				for (int ci = 0; ci < static_cast<int>(c->classes.size()); ++ci) {
					RunClass(*c, ci);
				}
				RunArrival(*c);
			}),
			std::make_shared<CGameTask>([this, c, s]() {
				if (s == serial) {
					if (c->arrival != nullptr) {
						for (size_t i = 0; i < c->groups.size(); ++i) {
							c->arrival->groups[i].task = c->groups[i].task;
							if (c->groups[i].task == nullptr) {  // ended meanwhile: no help for the others
								c->arrival->groups[i].isCounted = false;
							}
						}
						arrivalMap = c->arrival;
						++stats.arrivals;
						stats.arrivalMs += arrivalMap->ms;
					}
					if (c->isRecruit) {
						Recruit(*c);
					}
					pending = nullptr;
				}
			}));
}

void CStrategy::RunArrival(SCycle& c)
{
	if (c.arrival == nullptr) {
		return;
	}
	const auto t0 = std::chrono::steady_clock::now();
	CArrivalMap& map = *c.arrival;
	CStrategyGrid::SScratch scratch;
	// The blobs' maps again, but as far as an enemy walks that comes up to look seconds after our group maps end. Not
	// the controller's own (GetBlobArrivals): with a longer limit the cheapest way to a node may be a long detour round
	// our turrets, and a cluster the blob reaches through them would no longer count as threatened
	const float reachSec = GROUP_MAP_HORIZONS * c.cfg.horizon + c.cfg.arrival.look;
	for (const std::vector<SCycle::SBlob>* blobs : {&c.blobs, &c.leftBlobs}) {
		for (const SCycle::SBlob& b : *blobs) {
			map.blobs.push_back({b.pos, c.grids.at(b.mobileId), {}, b.strength * b.seen, b.speed, b.reach});
			CStrategyGrid::SPrice price;
			price.threat = &c.defend.at(b.mobileId);
			price.maxLength = b.range + b.speed * reachSec;
			b.grid->Run(b.grid->FindNode(b.pos), price, scratch, map.blobs.back().map);
		}
	}
	for (const SCycle::SArmed& a : c.enemyArmed) {
		if (a.blob >= 0) {
			map.enemies.push_back({a.id, a.pos, a.threat * a.seen, a.speed, a.reach,
					a.blob + (a.isLeftOut ? static_cast<int>(c.blobs.size()) : 0)});
		}
	}
	for (const std::vector<SCycle::SAlly>* allies : {&c.allies, &c.boardAllies}) {
		for (const SCycle::SAlly& a : *allies) {
			if (!a.isGroup) {
				map.allies.push_back({a.id, a.pos, a.power, a.reach});
			}
		}
	}
	for (const SCycle::SGroup& g : c.groups) {
		map.groups.emplace_back();
		CArrivalMap::SGroup& m = map.groups.back();
		m.task = nullptr;  // set back on the main thread
		m.pos = g.pos;
		m.grid = c.grids.at(g.mobileId);
		m.speed = g.speed;
		m.power = g.strength;
		m.range = g.range;
		m.isAmph = (g.layer & 2) != 0;
		m.isCounted = g.isCounted;
		if (g.classIdx >= 0) {
			m.lengths = c.classes[g.classIdx].groupMaps[g.mapIdx];  // a copy: recruitment reads it too
			continue;
		}
		CStrategyGrid::SPrice price;  // as RunClass's
		price.threat = &c.loneThreat.at({g.mobileId, g.layer});
		price.wall = g.wall;
		price.maxLength = GROUP_MAP_HORIZONS * c.cfg.horizon * g.speed;
		m.grid->Run(m.grid->FindNode(g.pos), price, scratch, m.lengths);
	}
	map.Build(c.squareCount);
	map.ms = MsSince(t0);
}

const CArrivalMap* CStrategy::GetArrivalMap()
{
	const int frame = circuit->GetLastFrame();
	if ((arrivalMap == nullptr) || (frame - arrivalMap->frame > std::max(3 * cfg.intervalFrames, ARRIVAL_AGE_FRAMES))) {
		return nullptr;
	}
	arrivalMap->Refresh(circuit, frame);
	return arrivalMap.get();
}

void CStrategy::RunClass(SCycle& c, int classIdx)
{
	const auto t0 = std::chrono::steady_clock::now();
	SCycle::SClass& k = c.classes[classIdx];
	const CStrategyGrid& grid = *k.grid;
	const std::vector<float>& threat = k.nodeThreat.at(k.layer);
	CStrategyGrid::SScratch scratch;

	// Group maps: each group's on its own layer, walls over its own allowance, out to GROUP_MAP_HORIZONS x the horizon
	// at its speed
	for (size_t i = 0; i < k.groupIdx.size(); ++i) {
		const SCycle::SGroup& g = c.groups[k.groupIdx[i]];
		CStrategyGrid::SPrice price;
		price.threat = &k.nodeThreat.at(g.layer);
		price.wall = g.wall;
		price.maxLength = GROUP_MAP_HORIZONS * c.cfg.horizon * g.speed;
		grid.Run(grid.FindNode(g.pos), price, scratch, k.groupMaps[i]);
	}

	// Target maps: from each value cluster that counts (one of ours no blob reaches counts nowhere: no map), out to the
	// horizon at the class's speed; nodes over the strongest group's allowance are walls (no group of the class could
	// take them). Race map: each cluster's worth added to the nodes its map reached (a group there by then beats its
	// share)
	CStrategyGrid::SPrice price;
	price.threat = &threat;
	price.wall = k.wall;
	price.maxLength = k.speed * c.cfg.horizon;
	k.targetMaps.resize(c.clusters.size());
	k.race.assign(grid.GetNodeCount(), 0.f);
	for (int xi = 0; xi < static_cast<int>(c.clusters.size()); ++xi) {
		if (!c.clusters[xi].IsCounted()) {
			continue;
		}
		grid.Run(grid.FindNode(c.clusters[xi].pos), price, scratch, k.targetMaps[xi]);
		for (const std::pair<int, float>& nl : k.targetMaps[xi].nodes) {
			if (threat[nl.first] > k.wall) {
				continue;  // its own node may be over the allowance
			}
			const float t = nl.second / k.speed;
			k.race[nl.first] += c.Worth(k, xi, t, t, c.GetTrafficCell(grid.GetNode(nl.first).pos));
		}
	}

	// Peaks: the highest node within peak_radius (ties: the lower index), the highest maxPeaks of them
	std::vector<int> order;
	for (int n = 0; n < grid.GetNodeCount(); ++n) {
		if (k.race[n] > 0.f) {
			order.push_back(n);
		}
	}
	std::sort(order.begin(), order.end(), [&k](int a, int b) {
		return (k.race[a] > k.race[b]) || ((k.race[a] == k.race[b]) && (a < b));
	});
	for (int n : order) {
		bool isPeak = true;
		grid.ForEachNear(n, c.cfg.peakRadius, [&](int q) {
			isPeak = isPeak && !((k.race[q] > k.race[n]) || ((k.race[q] == k.race[n]) && (q < n)));
		});
		if (isPeak) {
			k.peaks.push_back(n);
			if (static_cast<int>(k.peaks.size()) >= c.cfg.maxPeaks) {
				break;
			}
		}
	}
	k.ms = MsSince(t0);
}

void CStrategy::Recruit(SCycle& c)
{
	const auto t0 = std::chrono::steady_clock::now();
	const int frame = circuit->GetLastFrame();
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	CAttackBalance* balance = militaryMgr->GetAttackBalance();
	const float goLine = balance->GetLine(CAttackBalance::Line::PICK);
	const float keepLine = balance->GetLine(CAttackBalance::Line::KEEP);
	const bool isLive = IsLive();
	const char* would = isLive ? "" : " would";
	++stats.cycles;
	++cycleCount;

	// Groups still here (a task may have ended while the jobs ran)
	const std::set<IFighterTask*>& tasks = militaryMgr->GetTasks(IFighterTask::FightType::ATTACK);
	std::map<const IFighterTask*, int> groupOf;
	for (int gi = 0; gi < static_cast<int>(c.groups.size()); ++gi) {
		SCycle::SGroup& g = c.groups[gi];
		if ((g.task != nullptr) && (tasks.find(g.task) == tasks.end())) {
			g.task = nullptr;  // dormant or gone
		}
		if (g.task != nullptr) {
			groupOf[g.task] = gi;
		}
	}

	/*
	 * Objectives: the race map's peaks, each held position at its own spot, and a strike on every enemy cluster
	 */
	struct SObjective {
		AIFloat3 pos;
		bool isStrike;
		int cluster;  // a strike's
		bool isDefence = false;  // a position worth more for what it covers of ours than for what it reaches of theirs
		bool isOpen = true;
		bool isReady = false;  // the parts below are filled
		float enemy0 = 0.f;  // enemy turrets covering it and aircraft over it
		float friend0 = 0.f;  // our turrets and the allied armed units already in range, x ALLY_SHARE
		std::vector<std::pair<float, float>> enemyEvents;  // blobs: (arrival + delay, seen x fade x strength)
		std::vector<std::pair<float, float>> friendEvents;  // allied CircuitAIs' committed groups: (arrival, strength)
		std::vector<int> nodeIn;  // its node in each class's grid
		float worst = 0.f;  // the committed recruits' hold test
		float gain = 0.f;
		float arrival = 0.f;  // the slowest recruit's
		int recruits = 0;
	};
	std::vector<SObjective> objectives;
	std::vector<bool> taken(c.clusters.size(), false);  // and reached: see below
	std::vector<bool> reached(c.clusters.size(), false);
	std::vector<int> assigned(c.groups.size(), -1);  // each group's objective
	std::map<const IFighterTask*, const char*> dropReasons;  // why commitments drop
	auto addObjective = [&](const AIFloat3& pos, bool isStrike, int cluster) {
		SObjective o;
		o.pos = pos;
		o.isStrike = isStrike;
		o.cluster = cluster;
		for (const SCycle::SClass& k : c.classes) {
			o.nodeIn.push_back(k.grid->FindNode(pos));
		}
		objectives.push_back(std::move(o));
		return static_cast<int>(objectives.size()) - 1;
	};
	for (const SCycle::SClass& k : c.classes) {
		for (int n : k.peaks) {
			addObjective(k.grid->GetNode(n).pos, false, -1);
		}
	}
	for (int xi = c.ourClusterCount; xi < static_cast<int>(c.clusters.size()); ++xi) {
		addObjective(c.clusters[xi].pos, true, xi);
	}
	// A group's walking time to an objective (its map: walls over its allowance)
	auto arrival = [&](int gi, const SObjective& o) {
		const SCycle::SGroup& g = c.groups[gi];
		if (g.classIdx < 0) {
			return NO_TIME;
		}
		const int node = o.nodeIn[g.classIdx];
		if (node < 0) {
			return NO_TIME;
		}
		const float length = c.classes[g.classIdx].groupMaps[g.mapIdx][node];
		return (length == CStrategyGrid::NO_LENGTH) ? NO_TIME : length / g.speed;
	};
	// Each group's objective from last cycle: the nearest strike within a cluster's radius (its centre jumps as units
	// join or leave the cluster), or the nearest peak within peak_radius it can reach, else its position where it was.
	// The outcome log: a committed group its own balance flagged since (also in log_only; a live flag drops the
	// commitment below)
	std::vector<int> heldObj(c.groups.size(), -1);
	for (auto& kv : commits) {
		auto git = groupOf.find(kv.first);
		if (git == groupOf.end()) {
			dropReasons[kv.first] = "gone";
			continue;
		}
		SCommit& cm = kv.second;
		if (!cm.isFlagNoted && c.groups[git->second].task->IsOutnumbered()) {
			cm.isFlagNoted = true;
			++stats.flags;
			circuit->DLOG("STRATEGY%s #%i flagged by its balance %.0f s after committing to (%.0f, %.0f) at E/A %.2f",
					would, c.groups[git->second].leaderId, (frame - cm.sinceFrame) / float(FRAMES_PER_SEC), cm.pos.x,
					cm.pos.z, cm.ratio);
		}
		int oi = -1;
		float best = SQUARE(cm.isStrike ? CEnemyManager::BLOB_RADIUS : c.cfg.peakRadius);
		for (int i = 0; i < static_cast<int>(objectives.size()); ++i) {
			const SObjective& o = objectives[i];
			const float sqDist = o.pos.SqDistance2D(cm.pos);
			if ((o.isStrike == cm.isStrike) && (sqDist <= best)
				&& (cm.isStrike || (arrival(git->second, o) != NO_TIME)))
			{
				best = sqDist;
				oi = i;
			}
		}
		if ((oi < 0) && !cm.isStrike) {
			oi = addObjective(cm.pos, false, -1);
		}
		heldObj[git->second] = oi;
		if (oi < 0) {
			dropReasons[kv.first] = "strike over";
		}
	}

	// An objective's static part and enemy arrivals, on first use
	auto prepare = [&](SObjective& o) {
		if (o.isReady) {
			return;
		}
		o.isReady = true;
		CAttackBalance::SForce force;
		balance->GetForceAt(o.pos, nullptr, false, force);
		o.enemy0 = force.statics + force.air;
		float allied = 0.f;
		for (const SCycle::SAlly& a : c.allies) {
			if (a.pos.SqDistance2D(o.pos) <= SQUARE(a.range)) {
				allied += a.power;
			}
		}
		o.friend0 = CAttackBalance::ALLY_SHARE * (force.cover + allied);
		c.GetBlobArrivals(o.pos, o.enemyEvents);
		for (const CAllyTeam::SStrategyCommit& ac : c.allyCommits) {
			if (ac.pos.SqDistance2D(o.pos) <= SQUARE(c.cfg.peakRadius)) {
				o.friendEvents.push_back({std::max(ac.arriveFrame - frame, 0) / float(FRAMES_PER_SEC), ac.strength});
			}
		}
	};
	/*
	 * The hold test (arrival sweep): from the first recruit's arrival on, at every event, the enemy stays under
	 * line x ours. outWorst: the highest enemy / ours it met; outFailT: when it failed (NO_TIME: no recruit gets there)
	 */
	struct SEvent {
		float t;
		float enemy;
		float friendly;
	};
	std::vector<SEvent> events;
	auto holds = [&](SObjective& o, const std::vector<int>& recruits, float line, float& outWorst, float& outFailT) {
		prepare(o);
		outFailT = NO_TIME;
		events.clear();
		for (const auto& e : o.enemyEvents) {
			events.push_back({e.first, e.second, 0.f});
		}
		for (const auto& f : o.friendEvents) {
			events.push_back({f.first, 0.f, f.second});
		}
		float tStart = NO_TIME;
		for (int gi : recruits) {
			const float t = arrival(gi, o);
			if (t != NO_TIME) {  // one that can't get there (walls moved since it committed) adds nothing
				events.push_back({t, 0.f, c.groups[gi].strength});
				tStart = std::min(tStart, t);
			}
		}
		if (tStart == NO_TIME) {
			return false;
		}
		std::sort(events.begin(), events.end(), [](const SEvent& a, const SEvent& b) { return a.t < b.t; });
		float enemy = o.enemy0;
		float ours = o.friend0;
		outWorst = 0.f;
		for (size_t i = 0; i < events.size();) {
			const float t = std::max(events[i].t, tStart);  // what comes before the first recruit counts from it
			for (; (i < events.size()) && (std::max(events[i].t, tStart) == t); ++i) {
				enemy += events[i].enemy;
				ours += events[i].friendly;
			}
			if (enemy > 0.f) {
				outWorst = std::max(outWorst, (ours > 0.f) ? enemy / ours : 99.f);
				if (enemy >= line * ours) {
					outFailT = t;
					return false;
				}
			}
		}
		return true;
	};

	// Clusters already answered: by an allied CircuitAI, then by our kept groups, then by each commitment. A position
	// answers our clusters it covers; an enemy cluster only a strike answers (a group at a position fights only within
	// the cap), so one a position reaches is only reached: no other position counts it, a strike still may
	for (const AIFloat3& p : c.allyCovered) {
		for (size_t xi = 0; xi < c.clusters.size(); ++xi) {
			if (c.clusters[xi].pos.SqDistance2D(p) <= SQUARE(c.cfg.peakRadius)) {
				taken[xi] = true;
			}
		}
	}
	const std::vector<bool> allyTaken = taken;  // never posted back: two boards would keep each other's alive
	/*
	 * The value of an objective for recruits: a strike, its cluster's metal x strike_weight; a position, the
	 * clusters it covers or reaches that nothing took or reached, each by the share of its threat beaten there (the
	 * slowest recruit there by its arrival, outT, then on to the cluster), on the slowest recruit's class maps
	 */
	auto valueOf = [&](const SObjective& o, const std::vector<int>& recruits, float& outT,
			std::vector<std::pair<int, float>>* outCovered) {
		int slowest = recruits.front();
		outT = arrival(slowest, o);
		for (int gi : recruits) {
			const float t = arrival(gi, o);
			if (t > outT) {
				outT = t;
				slowest = gi;
			}
		}
		if (o.isStrike) {
			if (taken[o.cluster]) {
				return 0.f;
			}
			const float value = c.cfg.strikeWeight * c.clusters[o.cluster].metal;
			if (outCovered != nullptr) {
				outCovered->push_back({o.cluster, value});
			}
			return value;
		}
		const int ci = c.groups[slowest].classIdx;
		const SCycle::SClass& k = c.classes[ci];
		const int node = o.nodeIn[ci];
		if (node < 0) {
			return 0.f;
		}
		const int cell = c.GetTrafficCell(o.pos);
		float value = 0.f;
		for (int xi = 0; xi < static_cast<int>(c.clusters.size()); ++xi) {
			if (taken[xi] || reached[xi] || !c.clusters[xi].IsCounted()) {
				continue;
			}
			const float length = k.targetMaps[xi].Get(node);
			if (length == CStrategyGrid::NO_LENGTH) {
				continue;
			}
			const float t = length / k.speed;
			const float v = c.Worth(k, xi, t, outT + t, cell);
			if (v > 0.f) {
				value += v;
				if (outCovered != nullptr) {
					outCovered->push_back({xi, v});
				}
			}
		}
		return value;
	};
	auto travelOf = [&](const SObjective& o, const std::vector<int>& recruits) {
		float sum = 0.f;
		for (int gi : recruits) {
			sum += arrival(gi, o) + c.cfg.travelAdd;
		}
		return sum;
	};
	std::vector<std::pair<int, float>> covered;  // (cluster, what it adds)
	auto take = [&](SObjective& o, const std::vector<int>& recruits, float worst) {
		covered.clear();
		float tR;
		valueOf(o, recruits, tR, &covered);
		float ours = 0.f, theirs = 0.f;
		for (const auto& xv : covered) {
			const bool isOurs = c.clusters[xv.first].isOurs;
			((o.isStrike || isOurs) ? taken : reached)[xv.first] = true;
			(isOurs ? ours : theirs) += xv.second;
		}
		o.isDefence = !o.isStrike && (ours >= theirs);
		o.isOpen = false;
		o.worst = worst;
		o.arrival = tR;
		o.recruits = recruits.size();
		for (int gi : recruits) {
			assigned[gi] = &o - objectives.data();
		}
	};

	// The spot check (CAttackTask::IsStrategySpotOk), once per group and objective
	std::map<std::pair<int, int>, bool> spotOk;  // (group, objective)
	auto isSpotOk = [&](int gi, int oi) {
		auto it = spotOk.find({gi, oi});
		if (it == spotOk.end()) {
			it = spotOk.insert({{gi, oi}, c.groups[gi].task->IsStrategySpotOk(objectives[oi].pos, frame)}).first;
		}
		return it->second;
	};

	/*
	 * Kept: a group busy with a target capped FindTarget keeps stays on its objective; one committed under
	 * min_commit_sec ago keeps it while it still holds at the keep line. An objective that keeps a group keeps every
	 * free group that holds it too (committed together, they stay together) on the same test. Safety always breaks a
	 * free group's commitment: the keep line, and its spot check there
	 */
	std::map<int, std::vector<int>> keptAt;  // objective: its busy and min-committed groups, then its other holders
	std::map<int, std::vector<int>> othersAt;  // objective: its free holders past the minimum commitment
	for (auto& kv : commits) {
		auto git = groupOf.find(kv.first);
		if ((git == groupOf.end()) || (dropReasons.find(kv.first) != dropReasons.end())) {
			continue;
		}
		const int gi = git->second;
		const SCycle::SGroup& g = c.groups[gi];
		if (!g.isEligible) {
			dropReasons[kv.first] = g.task->IsOutnumbered() ? "flagged" : "taken";
		} else if (g.isFree && !isSpotOk(gi, heldObj[gi])) {
			dropReasons[kv.first] = "spot";
		} else if (!g.isFree || (frame - kv.second.sinceFrame < c.cfg.minCommitFrames)) {
			keptAt[heldObj[gi]].push_back(gi);
		} else {
			othersAt[heldObj[gi]].push_back(gi);
		}
	}
	for (auto& kv : keptAt) {
		SObjective& o = objectives[kv.first];
		std::vector<int>& holders = kv.second;
		auto oit = othersAt.find(kv.first);
		if (oit != othersAt.end()) {
			holders.insert(holders.end(), oit->second.begin(), oit->second.end());
		}
		const bool isAnyFree = std::any_of(holders.begin(), holders.end(),
				[&c](int gi) { return c.groups[gi].isFree; });
		float worst = 0.f, failT;
		const bool isHolding = !isAnyFree || holds(o, holders, keepLine, worst, failT);
		std::vector<int> kept;  // the busy ones stay whatever the test says: their fight is the tactical layer's
		for (int gi : holders) {
			if (!c.groups[gi].isFree || isHolding) {
				kept.push_back(gi);
			} else {
				dropReasons[c.groups[gi].task] = "keep line";
			}
		}
		if (kept.empty()) {
			continue;
		}
		take(o, kept, worst);
	}

	/*
	 * Greedy recruitment: for every open objective, the free groups whose map reaches it and that pass the spot check
	 * (the groups that hold it first, then the soonest), added until they hold it; commit the best gain, repeat. When
	 * the recruits fall at some time and no other candidate gets there by then, those there by then lose whatever
	 * comes later: they leave the recruits (a weak group nearby doesn't block a strong one behind it), and an
	 * objective none hold is closed for the cycle (fewer candidates can't hold it either)
	 */
	std::vector<int> candidates;
	std::vector<int> recruits;
	std::vector<int> bestRecruits;
	while (true) {
		int best = -1;
		float bestGain = 0.f;
		float bestWorst = 0.f;
		for (int oi = 0; oi < static_cast<int>(objectives.size()); ++oi) {
			SObjective& o = objectives[oi];
			if (!o.isOpen || (o.isStrike && taken[o.cluster])) {
				continue;
			}
			candidates.clear();
			for (int gi = 0; gi < static_cast<int>(c.groups.size()); ++gi) {
				const SCycle::SGroup& g = c.groups[gi];
				if ((g.task != nullptr) && g.isFree && (assigned[gi] < 0) && (arrival(gi, o) != NO_TIME)
					&& isSpotOk(gi, oi))
				{
					candidates.push_back(gi);
				}
			}
			if (candidates.empty()) {
				o.isOpen = false;  // free groups only leave: none will reach it this cycle
				continue;
			}
			std::sort(candidates.begin(), candidates.end(), [&](int a, int b) {
				const bool isHeldA = (heldObj[a] == oi), isHeldB = (heldObj[b] == oi);
				if (isHeldA != isHeldB) {
					return isHeldA;
				}
				return arrival(a, o) < arrival(b, o);
			});
			// The keep line and the switch margin while a group holding it is among the recruits (sorted first)
			auto isHeld = [&]() { return !recruits.empty() && (heldObj[recruits.front()] == oi); };
			recruits.clear();
			float worst = 0.f;
			bool isHolding = false;
			for (size_t ri = 0; (ri < candidates.size()) && !isHolding; ++ri) {
				recruits.push_back(candidates[ri]);
				float tNext = NO_TIME;  // the soonest candidate still to come
				for (size_t rj = ri + 1; rj < candidates.size(); ++rj) {
					tNext = std::min(tNext, arrival(candidates[rj], o));
				}
				float failT;
				while (!recruits.empty()
					&& !(isHolding = holds(o, recruits, isHeld() ? keepLine : goLine, worst, failT))
					&& (failT < tNext))
				{
					recruits.erase(std::remove_if(recruits.begin(), recruits.end(),
							[&](int gi) { return arrival(gi, o) <= failT; }), recruits.end());
				}
			}
			if (!isHolding) {
				o.isOpen = false;
				continue;
			}
			float tR;
			const float value = valueOf(o, recruits, tR, nullptr);
			if (value <= 0.f) {
				continue;
			}
			const float gain = value / std::max(travelOf(o, recruits), 1.f) * (isHeld() ? c.cfg.switchMargin : 1.f);
			if (gain > bestGain) {
				best = oi;
				bestGain = gain;
				bestWorst = worst;
				bestRecruits = recruits;
			}
		}
		if (best < 0) {
			break;
		}
		objectives[best].gain = bestGain;
		take(objectives[best], bestRecruits, bestWorst);
	}

	/*
	 * Apply: new, switched, kept and dropped commitments; objectives only while live
	 */
	std::map<const IFighterTask*, SCommit> next;
	for (int gi = 0; gi < static_cast<int>(c.groups.size()); ++gi) {
		const SCycle::SGroup& g = c.groups[gi];
		if ((g.task == nullptr) || (assigned[gi] < 0)) {
			continue;
		}
		const SObjective& o = objectives[assigned[gi]];
		auto prev = commits.find(g.task);
		const bool isSame = (prev != commits.end()) && (heldObj[gi] == assigned[gi]);
		SCommit cm;
		cm.pos = o.pos;
		cm.isStrike = o.isStrike;
		cm.sinceFrame = isSame ? prev->second.sinceFrame : frame;
		cm.arriveFrame = frame + int(std::min(arrival(gi, o), 3600.f) * FRAMES_PER_SEC);  // a busy group: maybe none
		cm.strength = g.strength;
		cm.ratio = isSame ? prev->second.ratio : o.worst;
		cm.isFlagNoted = isSame && prev->second.isFlagNoted;
		++(o.isDefence ? stats.defends : stats.attacks);
		if (isSame) {
			++stats.keeps;
		} else {
			++((prev != commits.end()) ? stats.switches : stats.commits);
			circuit->DLOG("STRATEGY%s #%i %s %s at (%.0f, %.0f): %i recruit(s), slowest in %.0f s, worst E/A %.2f"
					" (line %.2f), gain %.2f, power %.0f", would, g.leaderId,
					(prev != commits.end()) ? "switches to" : "commits to", o.isStrike ? "strike" : "position",
					o.pos.x, o.pos.z, o.recruits, o.arrival, o.worst, goLine, o.gain, g.strength);
		}
		if (isLive) {
			g.task->SetObjective(o.pos);
		}
		next[g.task] = cm;
	}
	for (auto& kv : commits) {
		if (next.find(kv.first) != next.end()) {
			continue;
		}
		++stats.drops;
		auto rit = dropReasons.find(kv.first);
		auto git = groupOf.find(kv.first);
		const int leaderId = (git != groupOf.end()) ? c.groups[git->second].leaderId : -1;
		circuit->DLOG("STRATEGY%s #%i drops %s at (%.0f, %.0f) after %.0f s: %s", would, leaderId,
				kv.second.isStrike ? "strike" : "position", kv.second.pos.x, kv.second.pos.z,
				(frame - kv.second.sinceFrame) / float(FRAMES_PER_SEC),
				(rit != dropReasons.end()) ? rit->second : "outbid");
	}
	commits = std::move(next);
	// No objective without a commitment: also on groups this cycle left out (no leader, an aircraft leader)
	if (isLive) {
		for (IFighterTask* t : tasks) {
			if (commits.find(t) == commits.end()) {
				static_cast<CAttackTask*>(t)->SetObjective(-RgtVector);
			}
		}
	}

	// Allied CircuitAIs: our live commitments, the clusters they answer, and the units of the committed groups (a free
	// group with no objective goes on as today: theirs to count where it stands)
	if (cfg.isAllyShare) {
		CAllyTeam::SStrategyBoard board;
		if (isLive) {
			board.frame = frame;
			for (const auto& kv : commits) {
				board.commits.push_back({kv.second.pos, kv.second.arriveFrame, kv.second.strength});
				for (CCircuitUnit* unit : static_cast<const CAttackTask*>(kv.first)->GetAssignees()) {
					board.unitIds.insert(unit->GetId());
				}
			}
			for (size_t xi = 0; xi < c.clusters.size(); ++xi) {
				if (taken[xi] && !allyTaken[xi]) {
					board.covered.push_back(c.clusters[xi].pos);
				}
			}
		}
		circuit->GetAllyTeam()->SetStrategyBoard(circuit->GetSkirmishAIId(), std::move(board));
	}

	const float recruitMs = MsSince(t0);
	float classMs = 0.f;
	for (const SCycle::SClass& k : c.classes) {
		classMs += k.ms;
	}
	stats.snapshotMs += c.snapshotMs + c.approachMs;
	stats.clusterMs += c.clusterMs;
	stats.classMs += classMs;
	stats.recruitMs += recruitMs;
	const float latencyMs = MsSince(c.startTime);
	stats.latencyMs += latencyMs;
	if (circuit->IsDebugLog() && (cycleCount % SUMMARY_CYCLES == 1)) {
		int eligible = 0, free = 0, peaks = 0, strikes = 0;
		for (const SCycle::SGroup& g : c.groups) {
			eligible += g.isEligible ? 1 : 0;
			free += g.isFree ? 1 : 0;
		}
		for (const auto& kv : commits) {
			strikes += kv.second.isStrike ? 1 : 0;
		}
		for (const SCycle::SClass& k : c.classes) {
			peaks += k.peaks.size();
		}
		circuit->DLOG("STRATEGY%s cycle: %i groups (%i eligible, %i free), %i blobs, %i/%i clusters (ours/theirs),"
				" %i peaks in %i classes, %i objectives, %i committed (%i on positions, %i on strikes);"
				" cover weight %.2f; ms: snapshot %.1f, approach %.1f, clusters+blob maps %.1f, classes %.1f,"
				" recruit %.1f; %.0f ms from snapshot to orders", would, int(c.groups.size()), eligible, free,
				int(c.blobs.size()), c.ourClusterCount, int(c.clusters.size()) - c.ourClusterCount, peaks,
				int(c.classes.size()), int(objectives.size()), int(commits.size()), int(commits.size()) - strikes,
				strikes, c.coverWeight, c.snapshotMs, c.approachMs, c.clusterMs, classMs, recruitMs, latencyMs);
	}

	// Map labels (debug_log only): committed objectives and each class's top peaks
	if (cfg.isLabel && circuit->IsDebugLog()) {
		ClearLabels();
		Drawer* drawer = circuit->GetDrawer();
		for (const SObjective& o : objectives) {
			if (o.recruits > 0) {
				const std::string text = std::string(isLive ? "S " : "S? ") + (o.isStrike ? "strike" : "hold")
						+ utils::int_to_string(o.recruits, " x%i") + utils::float_to_string(o.worst, " E/A %.2f");
				drawer->AddPoint(o.pos, text.c_str());
				labels.push_back(o.pos);
			}
		}
		for (const SCycle::SClass& k : c.classes) {
			for (size_t i = 0; (i < k.peaks.size()) && (i < 5); ++i) {
				const AIFloat3& p = k.grid->GetNode(k.peaks[i]).pos;
				drawer->AddPoint(p, utils::float_to_string(k.race[k.peaks[i]], "S peak %.0f").c_str());
				labels.push_back(p);
			}
		}
	}
}

void CStrategy::ClearLabels()
{
	Drawer* drawer = circuit->GetDrawer();
	for (const AIFloat3& p : labels) {
		drawer->DeletePointsAndLines(p);
	}
	labels.clear();
}

void CStrategy::Log()
{
	if (stats.arrivals > 0) {
		circuit->DLOG("ARRIVAL minute: %i maps, avg %.1f ms on the work thread | last: %i groups, %i enemies in %i blobs",
				stats.arrivals, stats.arrivalMs / stats.arrivals, int(arrivalMap->groups.size()),
				int(arrivalMap->enemies.size()), int(arrivalMap->blobs.size()));
	}
	if (stats.cycles == 0) {
		stats = SStats();
		return;
	}
	const float n = stats.cycles;
	circuit->DLOG("STRATEGY%s minute: %i cycles (%i skipped busy), %i commits, %i switches, %i kept, %i drops,"
			" %i flagged later, group-cycles %i defending %i attacking; avg ms: snapshot %.1f,"
			" clusters+blob maps %.1f, classes %.1f, recruit %.1f, snapshot to orders %.0f", IsLive() ? "" : " would",
			stats.cycles, stats.busySkips, stats.commits, stats.switches, stats.keeps, stats.drops, stats.flags,
			stats.defends, stats.attacks, stats.snapshotMs / n, stats.clusterMs / n, stats.classMs / n,
			stats.recruitMs / n, stats.latencyMs / n);
	stats = SStats();
}

} // namespace circuit
