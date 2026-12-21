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
#include "util/GameAttribute.h"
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
		bool isAmph;
		bool isEligible;  // the controller's: nothing of higher priority has it, its balance hasn't flagged it
		bool isFree;  // ... and capped FindTarget would keep no target
		bool isMoved;  // free, or eligible and committed: the controller moves it (never value, never an ally)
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
	};
	std::vector<SArmed> enemyArmed;  // the blobs' members
	struct SAlly {
		AIFloat3 pos;
		float power;
		float range;
	};
	std::vector<SAlly> allies;  // allied armed mobiles no controller on our team moves
	std::vector<CAllyTeam::SStrategyCommit> allyCommits;  // allied CircuitAIs' commitments
	std::vector<AIFloat3> allyCovered;
	std::map<int, std::vector<float>> defend;  // per blob movement type: our side's static defence per node
	std::unordered_set<ICoreUnit::Id> movedUnits;  // the units of the groups the controller moves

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
		int mobileId;
		int count = 0;
		CStrategyGrid::SSparse map;
		float GetTime(float length) const {  // to come within its range
			return (length == CStrategyGrid::NO_LENGTH) ? NO_TIME : std::max(length - range, 0.f) / speed;
		}
	};
	std::vector<SBlob> blobs;

	/*
	 * Movement classes of our eligible groups (one job each for the target maps and race, one for the group maps)
	 */
	struct SClass {
		int mobileId;
		std::shared_ptr<const CStrategyGrid> grid;
		float speed = 0.f;  // its eligible groups' average
		float wall = 0.f;  // its strongest group's allowance (free or not)
		bool isAmph = false;
		std::vector<float> nodeThreat;  // enemy threat per node (main thread, before the jobs)
		std::vector<int> groupIdx;  // its eligible groups
		std::vector<std::vector<float>> groupMaps;  // parallel to groupIdx: dense lengths
		std::vector<CStrategyGrid::SSparse> targetMaps;  // per cluster: from it, out to the horizon
		std::vector<std::shared_ptr<const std::vector<std::pair<int, float>>>> approach;  // per cluster (ours)
		std::vector<float> race;
		std::vector<int> peaks;
		float ms = 0.f;  // its race job
		float groupMs = 0.f;  // its group maps' job
	};
	std::vector<SClass> classes;
	int trafficWidth = 0;
	int trafficHeight = 0;
	int trafficCell = 1;
	int pendingJobs = 0;
	float clusterMs = 0.f;
	float approachMs = 0.f;
	float snapshotMs = 0.f;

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

void CStrategy::OnTaskEnd(const IFighterTask* task)
{
	commits.erase(task);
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
	Snapshot(*c);
	const bool isAnyMoved = std::any_of(c->groups.begin(), c->groups.end(),
			[](const SCycle::SGroup& g) { return g.isMoved; });
	if (!isAnyMoved && commits.empty()) {
		return;  // nothing to move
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

void CStrategy::Snapshot(SCycle& c)
{
	const auto t0 = std::chrono::steady_clock::now();
	c.startTime = t0;
	c.frame = circuit->GetLastFrame();
	c.cfg = cfg;
	const int frame = c.frame;
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	CAllyTeam* allyTeam = circuit->GetAllyTeam();

	// Cover weight: by the army ratio economy.ms_pull_army uses; 1 while no enemy army is known
	float enemyPerTeam = 0.f, ours = 0.f;
	const float ratio = militaryMgr->GetEnemyArmyRatio(enemyPerTeam, ours);
	c.coverWeight = (ratio < 0.f) ? 1.f : utils::eval_curve(cfg.coverCurve, ratio);

	// Grids by movement type, shared by the ally team; rebuilt after a terraform
	const int heightVersion = circuit->GetGameAttribute()->GetTerrainData().GetHeightVersion();
	const SAreaData* areaData = terrainMgr->GetAreaData();
	auto& sharedGrids = allyTeam->GetStrategyGrids();
	auto ensureGrid = [&](int mobileId) -> bool {
		if (c.grids.find(mobileId) != c.grids.end()) {
			return true;
		}
		if ((mobileId < 0) || (mobileId >= static_cast<int>(areaData->mobileType.size()))) {
			return false;
		}
		auto it = sharedGrids.find(mobileId);
		if ((it == sharedGrids.end()) || (it->second->GetVersion() != heightVersion)) {
			const auto tg = std::chrono::steady_clock::now();
			auto grid = std::make_shared<const CStrategyGrid>(areaData, mobileId, terrainMgr->GetSectorXSize(),
					terrainMgr->GetSectorZSize(), terrainMgr->GetConvertStoP(), heightVersion);
			circuit->DLOG("STRATEGY grid for movement type %i: %i nodes, built in %.1f ms", mobileId,
					grid->GetNodeCount(), MsSince(tg));
			it = sharedGrids.insert_or_assign(mobileId, std::move(grid)).first;
		}
		c.grids[mobileId] = it->second;
		return true;
	};

	// Allied CircuitAIs' commitments (posted within the last 3 intervals)
	std::unordered_set<ICoreUnit::Id> allyMoved;
	if (cfg.isAllyShare) {
		for (const auto& kv : allyTeam->GetStrategyBoards()) {
			const CAllyTeam::SStrategyBoard& board = kv.second;
			if ((kv.first == circuit->GetSkirmishAIId()) || (frame - board.frame > 3 * cfg.intervalFrames)) {
				continue;
			}
			c.allyCommits.insert(c.allyCommits.end(), board.commits.begin(), board.commits.end());
			c.allyCovered.insert(c.allyCovered.end(), board.covered.begin(), board.covered.end());
			allyMoved.insert(board.unitIds.begin(), board.unitIds.end());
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
		g.isAmph = cdef->IsAmphibious();
		g.isEligible = !task->IsStrategyTaken();
		g.isFree = g.isEligible && !task->IsStrategyBusy(cfg.cap, frame);
		// A group in a fight with no commitment is no one's: value, and an ally where it stands
		g.isMoved = g.isFree || (g.isEligible && (commits.find(task) != commits.end()));
		if (g.isMoved) {
			for (CCircuitUnit* unit : task->GetAssignees()) {
				c.movedUnits.insert(unit->GetId());
			}
		}
		c.groups.push_back(g);
	}
	// Movement classes: those of the groups it moves. Speed: their average; wall: the strongest group's of the class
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
		g.classIdx = std::distance(c.classes.begin(), it);
		g.mapIdx = it->groupIdx.size();
		it->groupIdx.push_back(gi);
		it->speed += g.speed;
	}
	for (SCycle::SClass& k : c.classes) {
		k.speed /= k.groupIdx.size();
		float strongest = -1.f;
		for (const SCycle::SGroup& g : c.groups) {
			if ((g.mobileId == k.mobileId) && (g.wall > strongest)) {
				strongest = g.wall;
				k.wall = g.wall;
				k.isAmph = g.isAmph;
			}
		}
		k.groupMaps.resize(k.groupIdx.size());
	}

	// Enemies: value (every unit and building we know, but aircraft) and the blobs' members (armed ground mobiles).
	// Out of sight, mobiles fade by quota.enemy_half_life; buildings stay where they were seen. Enemies a
	// higher-priority system answers (a raid raid defence tracks, set piece's target) are left out
	CMetalManager* metalMgr = circuit->GetMetalManager();
	const CMetalData::Metals& spots = metalMgr->GetSpots();
	std::vector<bool> isSpotBuilt(spots.size(), false);
	auto markMex = [&](const AIFloat3& pos) {
		const int index = metalMgr->FindNearestSpot(pos);
		if ((index >= 0) && (spots[index].position.SqDistance2D(pos) < SQUARE(SQUARE_SIZE * 8))) {
			isSpotBuilt[index] = true;
		}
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
		if (edef->IsMex()) {
			markMex(e->GetPos());
		}
		if (edef->IsAbleToFly() || raidDefence->IsTrackedMember(kv.first) || setPiece->IsMember(kv.first)) {
			continue;
		}
		const bool isMobile = edef->IsMobile();
		float seen = 1.f;
		if (isMobile && (halfLife > 0.f) && !e->IsInRadarOrLOS() && (e->GetLastSeen() >= 0)) {
			seen = std::exp2(-(frame - e->GetLastSeen()) / halfLife);
		}
		c.enemyValue.push_back({e->GetPos(), e->GetCost() * seen, 1.f});
		if (isMobile && !e->IsBeingBuilt() && (edef->HasAntiLand() || edef->HasAntiWater()) && (e->GetThreat() > 0.f)
			&& ensureGrid(edef->GetMobileId()))
		{
			float rangeLand, rangeWater;
			CAttackBalance::GetRanges(edef, rangeLand, rangeWater);
			c.enemyArmed.push_back({e->GetPos(), e->GetThreat(), seen, std::max(edef->GetSpeed(), 1.f),
					std::max(rangeLand, rangeWater), edef->GetMobileId()});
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
		if (cdef->IsMex()) {
			markMex(pos);
		}
		if (cdef->IsAbleToFly() || (c.movedUnits.find(kv.first) != c.movedUnits.end())
			|| (allyMoved.find(kv.first) != allyMoved.end()))
		{
			continue;
		}
		c.ourValue.push_back({pos, cdef->GetCostM(), 1.f});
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

	// Allied armed mobiles that count where they stand (ours outside the controller, retreating ones left out, as
	// the balance does)
	CInfluenceMap* inflMap = circuit->GetInflMap();
	for (const auto& kv : inflMap->GetMobileArmedPos()) {
		if ((c.movedUnits.find(kv.first) != c.movedUnits.end()) || (allyMoved.find(kv.first) != allyMoved.end())) {
			continue;
		}
		const CCircuitDef* adef = nullptr;
		CCircuitUnit* unit = circuit->GetTeamUnit(kv.first);
		if (unit != nullptr) {
			const IUnitTask* t = unit->GetTask();
			if ((t != nullptr) && (t->GetType() == IUnitTask::Type::RETREAT)) {
				continue;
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
		c.allies.push_back({kv.second, adef->GetPower(), std::max(rangeLand, rangeWater)});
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
}

void CStrategy::RunClusters(SCycle& c)
{
	const auto t0 = std::chrono::steady_clock::now();
	const float horizon = c.cfg.horizon;
	std::vector<CEnemyManager::SEnemyBlob> out;

	// Value clusters: greedy seeds within BLOB_RADIUS, by metal; ours first
	CEnemyManager::MakeBlobs(c.ourValue, std::numeric_limits<size_t>::max(), out);
	for (const CEnemyManager::SEnemyBlob& b : out) {
		c.clusters.push_back({b.pos, b.threat, true});
	}
	c.ourClusterCount = c.clusters.size();
	CEnemyManager::MakeBlobs(c.enemyValue, std::numeric_limits<size_t>::max(), out);
	for (const CEnemyManager::SEnemyBlob& b : out) {
		c.clusters.push_back({b.pos, b.threat, false});
	}

	// Enemy blobs, per movement type: speed and range are their members' threat-weighted averages
	std::map<int, std::vector<CEnemyManager::SBlobMember>> byType;
	for (int i = 0; i < static_cast<int>(c.enemyArmed.size()); ++i) {
		const SCycle::SArmed& a = c.enemyArmed[i];
		CEnemyManager::SBlobMember m{a.pos, a.threat, 1.f};
		m.id = i;
		byType[a.mobileId].push_back(m);
	}
	CStrategyGrid::SScratch scratch;
	for (auto& kv : byType) {
		CEnemyManager::MakeBlobs(kv.second, std::numeric_limits<size_t>::max(), out);
		const size_t first = c.blobs.size();
		for (const CEnemyManager::SEnemyBlob& b : out) {
			SCycle::SBlob blob;
			blob.pos = b.pos;
			blob.mobileId = kv.first;
			c.blobs.push_back(blob);
		}
		for (const CEnemyManager::SBlobMember& m : kv.second) {
			if (m.blob < 0) {
				continue;
			}
			const SCycle::SArmed& a = c.enemyArmed[m.id];
			SCycle::SBlob& blob = c.blobs[first + m.blob];
			blob.strength += a.threat;
			blob.seen += a.threat * a.seen;
			blob.speed += a.threat * a.speed;
			blob.range += a.threat * a.range;
			++blob.count;
		}
		const CStrategyGrid& grid = *c.grids.at(kv.first);
		CStrategyGrid::SPrice price;
		price.threat = &c.defend.at(kv.first);
		for (size_t i = first; i < c.blobs.size(); ++i) {
			SCycle::SBlob& blob = c.blobs[i];
			if (blob.strength > 0.f) {
				blob.seen /= blob.strength;
				blob.speed = std::max(blob.speed / blob.strength, 1.f);
				blob.range /= blob.strength;
			}
			// Its map stops where it can't come within range within the horizon
			price.maxLength = blob.range + blob.speed * horizon;
			grid.Run(grid.FindNode(blob.pos), price, scratch, blob.map);
		}
	}

	// Each cluster's threat: every blob that can come within range of it within the horizon
	for (SCycle::SCluster& x : c.clusters) {
		for (const SCycle::SBlob& b : c.blobs) {
			const float t = b.GetTime(b.map.Get(c.grids.at(b.mobileId)->FindNode(x.pos)));
			const float fade = (t == NO_TIME) ? 0.f : CAttackBalance::GetFade(t, horizon);
			if (fade <= 0.f) {
				continue;
			}
			const float k = b.seen * fade * b.strength;
			x.steps.push_back({t + c.cfg.delay, k});
			x.kSum += k;
			x.w = std::max(x.w, b.seen * fade);
		}
		std::sort(x.steps.begin(), x.steps.end());
	}
	c.clusterMs = MsSince(t0);
}

void CStrategy::OnClusters(const std::shared_ptr<SCycle>& c)
{
	const auto t0 = std::chrono::steady_clock::now();

	// The choke bonus: each of our threatened clusters' approach from the traffic field, walked the horizon + delay at
	// the class's speed. GetApproach shares scratch buffers between calls, so it runs here; cached by the cluster's
	// cell and the walk, until the choke map reblends
	CChokeMap* chokeMap = circuit->GetChokeMap();
	const CTrafficField& traffic = chokeMap->GetTraffic();
	const bool isTraffic = chokeMap->IsReady() && !traffic.IsEmpty() && (c->cfg.chokeBonus > 0.f);
	if (isTraffic) {
		if (chokeMap->GetVersion() != approachVersion) {
			approachVersion = chokeMap->GetVersion();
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
			if (x.w <= 0.f) {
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

	// Enemy threat per node, read here (the layers are swapped on the main thread)
	CThreatMap* threatMap = circuit->GetThreatMap();
	for (SCycle::SClass& k : c->classes) {
		const float* layer = k.isAmph ? threatMap->GetAmphLayer(false, false) : threatMap->GetSurfLayer(false, false);
		k.nodeThreat.resize(k.grid->GetNodeCount());
		for (int n = 0; n < k.grid->GetNodeCount(); ++n) {
			k.nodeThreat[n] = std::max(k.grid->GetMaxAt(layer, n), 0.f);
		}
	}

	// One job per class for its target maps and race map, one for its group maps
	if (c->classes.empty()) {
		Recruit(*c);
		pending = nullptr;
		return;
	}
	c->pendingJobs = c->classes.size() * 2;
	const int s = c->serial;
	auto onDone = [this, c, s]() {
		if ((s == serial) && (--c->pendingJobs == 0)) {
			Recruit(*c);
			pending = nullptr;
		}
	};
	for (int ci = 0; ci < static_cast<int>(c->classes.size()); ++ci) {
		circuit->GetScheduler()->RunParallelTask(std::make_shared<CGameTask>([c, ci]() { RunClass(*c, ci); }),
				std::make_shared<CGameTask>(onDone));
		circuit->GetScheduler()->RunParallelTask(std::make_shared<CGameTask>([c, ci]() {
				const auto tg = std::chrono::steady_clock::now();
				SCycle::SClass& k = c->classes[ci];
				CStrategyGrid::SScratch scratch;
				for (size_t i = 0; i < k.groupIdx.size(); ++i) {
					const SCycle::SGroup& g = c->groups[k.groupIdx[i]];
					CStrategyGrid::SPrice price;
					price.threat = &k.nodeThreat;
					price.wall = g.wall;
					k.grid->Run(k.grid->FindNode(g.pos), price, scratch, k.groupMaps[i]);
				}
				k.groupMs = MsSince(tg);
			}), std::make_shared<CGameTask>(onDone));
	}
}

void CStrategy::RunClass(SCycle& c, int classIdx)
{
	const auto t0 = std::chrono::steady_clock::now();
	SCycle::SClass& k = c.classes[classIdx];
	const CStrategyGrid& grid = *k.grid;
	const float horizon = c.cfg.horizon;

	// Target maps: from each value cluster, out to the horizon at the class's speed; nodes over the strongest group's
	// allowance are walls (no group of the class could take them)
	CStrategyGrid::SScratch scratch;
	CStrategyGrid::SPrice price;
	price.threat = &k.nodeThreat;
	price.wall = k.wall;
	price.maxLength = k.speed * horizon;
	k.targetMaps.resize(c.clusters.size());
	for (size_t xi = 0; xi < c.clusters.size(); ++xi) {
		grid.Run(grid.FindNode(c.clusters[xi].pos), price, scratch, k.targetMaps[xi]);
	}

	// Race map: each cluster's value added to the nodes its map reached
	k.race.assign(grid.GetNodeCount(), 0.f);
	for (size_t xi = 0; xi < c.clusters.size(); ++xi) {
		const SCycle::SCluster& x = c.clusters[xi];
		if (x.isOurs && (x.w <= 0.f)) {
			continue;
		}
		const float base = x.isOurs ? c.coverWeight * x.metal * x.w : x.metal;
		for (const std::pair<int, float>& nl : k.targetMaps[xi].nodes) {
			if (k.nodeThreat[nl.first] > k.wall) {
				continue;  // its own node may be over the allowance
			}
			const float t = nl.second / k.speed;
			const float share = x.Share(t);
			if (share <= 0.f) {
				continue;
			}
			if (x.isOurs) {
				const float a = c.GetApproach(k, xi, c.GetTrafficCell(grid.GetNode(nl.first).pos));
				k.race[nl.first] += base * share * (1.f + c.cfg.chokeBonus * a);
			} else {
				k.race[nl.first] += base * CAttackBalance::GetFade(t, horizon) * share;
			}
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
	const float horizon = c.cfg.horizon;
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

	// The outcome log: a committed group its own balance flagged since (also in log_only; a live flag drops the
	// commitment below)
	for (auto& kv : commits) {
		auto git = groupOf.find(kv.first);
		if (kv.second.isFlagNoted || (git == groupOf.end())) {
			continue;
		}
		const SCycle::SGroup& g = c.groups[git->second];
		if (g.task->IsOutnumbered()) {
			kv.second.isFlagNoted = true;
			++stats.flags;
			circuit->DLOG("STRATEGY%s #%i flagged by its balance %.0f s after committing to (%.0f, %.0f) at E/A %.2f",
					would, g.leaderId, (frame - kv.second.sinceFrame) / float(FRAMES_PER_SEC), kv.second.pos.x,
					kv.second.pos.z, kv.second.ratio);
		}
	}

	/*
	 * Objectives: the race map's peaks, each held position at its own spot, and a strike on every enemy cluster
	 */
	struct SObjective {
		AIFloat3 pos;
		bool isStrike;
		int cluster;  // a strike's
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
		bool isKept = false;
		float keptGain = 0.f;  // a minimum-commitment keep: its gain when kept (the binds log)
		bool isMinKept = false;
	};
	std::vector<SObjective> objectives;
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
	// Each group's objective from last cycle, if it is still one: a held position where it stands, a strike within
	// peak_radius
	std::vector<int> heldObj(c.groups.size(), -1);
	std::map<const IFighterTask*, const char*> dropReasons;
	for (auto& kv : commits) {
		auto git = groupOf.find(kv.first);
		if (git == groupOf.end()) {
			dropReasons[kv.first] = "gone";
			continue;
		}
		const SCommit& cm = kv.second;
		int oi = -1;
		if (cm.isStrike) {
			float best = SQUARE(c.cfg.peakRadius);
			for (int i = 0; i < static_cast<int>(objectives.size()); ++i) {
				const float sqDist = objectives[i].pos.SqDistance2D(cm.pos);
				if (objectives[i].isStrike && (sqDist <= best)) {
					best = sqDist;
					oi = i;
				}
			}
		} else {
			for (int i = 0; i < static_cast<int>(objectives.size()); ++i) {
				if (!objectives[i].isStrike && (objectives[i].pos.SqDistance2D(cm.pos) < 1.f)) {
					oi = i;
					break;
				}
			}
			if (oi < 0) {
				oi = addObjective(cm.pos, false, -1);
			}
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
		for (const SCycle::SBlob& b : c.blobs) {
			const float t = b.GetTime(b.map.Get(c.grids.at(b.mobileId)->FindNode(o.pos)));
			const float fade = (t == NO_TIME) ? 0.f : CAttackBalance::GetFade(t, horizon);
			if (fade > 0.f) {
				o.enemyEvents.push_back({t + c.cfg.delay, b.seen * fade * b.strength});
			}
		}
		for (const CAllyTeam::SStrategyCommit& ac : c.allyCommits) {
			if (ac.pos.SqDistance2D(o.pos) <= SQUARE(c.cfg.peakRadius)) {
				o.friendEvents.push_back({std::max(ac.arriveFrame - frame, 0) / float(FRAMES_PER_SEC), ac.strength});
			}
		}
	};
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
	/*
	 * The hold test (arrival sweep): from the first recruit's arrival on, at every event, the enemy stays under
	 * line x ours. outWorst: the highest enemy / ours it met
	 */
	struct SEvent {
		float t;
		float enemy;
		float friendly;
	};
	std::vector<SEvent> events;
	auto holds = [&](SObjective& o, const std::vector<int>& recruits, float line, float& outWorst) {
		prepare(o);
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
			events.push_back({t, 0.f, c.groups[gi].strength});
			tStart = std::min(tStart, t);
		}
		std::sort(events.begin(), events.end(), [](const SEvent& a, const SEvent& b) { return a.t < b.t; });
		float enemy = o.enemy0;
		float ours = o.friend0;
		outWorst = 0.f;
		auto isOk = [&]() {
			if (enemy <= 0.f) {
				return true;
			}
			outWorst = std::max(outWorst, (ours > 0.f) ? enemy / ours : 99.f);
			return enemy < line * ours;
		};
		size_t i = 0;
		while ((i < events.size()) && (events[i].t <= tStart)) {
			enemy += events[i].enemy;
			ours += events[i].friendly;
			++i;
		}
		if (!isOk()) {
			return false;
		}
		while (i < events.size()) {
			const float t = events[i].t;
			while ((i < events.size()) && (events[i].t == t)) {
				enemy += events[i].enemy;
				ours += events[i].friendly;
				++i;
			}
			if (!isOk()) {
				return false;
			}
		}
		return true;
	};

	// Clusters already answered: by an allied CircuitAI, then by our kept groups, then by each commitment
	std::vector<bool> taken(c.clusters.size(), false);
	for (const AIFloat3& p : c.allyCovered) {
		for (size_t xi = 0; xi < c.clusters.size(); ++xi) {
			if (c.clusters[xi].pos.SqDistance2D(p) <= SQUARE(c.cfg.peakRadius)) {
				taken[xi] = true;
			}
		}
	}
	/*
	 * The value of an objective for a set of recruits whose slowest arrives at tR: a strike, its cluster's metal; a
	 * position, the untaken clusters it covers or reaches, each by the share of its threat beaten there (the slowest
	 * recruit there by tR, then on to the cluster), on the slowest recruit's class maps
	 */
	auto valueOf = [&](const SObjective& o, int slowest, float tR, std::vector<int>* outCovered) {
		if (o.isStrike) {
			if (taken[o.cluster]) {
				return 0.f;
			}
			if (outCovered != nullptr) {
				outCovered->push_back(o.cluster);
			}
			return c.clusters[o.cluster].metal;
		}
		const int ci = c.groups[slowest].classIdx;
		const SCycle::SClass& k = c.classes[ci];
		const int node = o.nodeIn[ci];
		if (node < 0) {
			return 0.f;
		}
		const int cell = c.GetTrafficCell(o.pos);
		float value = 0.f;
		for (size_t xi = 0; xi < c.clusters.size(); ++xi) {
			const SCycle::SCluster& x = c.clusters[xi];
			if (taken[xi] || (x.isOurs && (x.w <= 0.f))) {
				continue;
			}
			const float length = k.targetMaps[xi].Get(node);
			if (length == CStrategyGrid::NO_LENGTH) {
				continue;
			}
			const float t = length / k.speed;
			const float share = x.Share(tR + t);
			const float v = x.isOurs
					? c.coverWeight * x.metal * x.w * share * (1.f + c.cfg.chokeBonus * c.GetApproach(k, xi, cell))
					: x.metal * CAttackBalance::GetFade(t, horizon) * share;
			if (v > 0.f) {
				value += v;
				if (outCovered != nullptr) {
					outCovered->push_back(xi);
				}
			}
		}
		return value;
	};
	auto slowestOf = [&](const SObjective& o, const std::vector<int>& recruits, float& outT) {
		int slowest = recruits.front();
		outT = arrival(slowest, o);
		for (int gi : recruits) {
			const float t = arrival(gi, o);
			if (t > outT) {
				outT = t;
				slowest = gi;
			}
		}
		return slowest;
	};
	auto travelOf = [&](const SObjective& o, const std::vector<int>& recruits) {
		float sum = 0.f;
		for (int gi : recruits) {
			sum += arrival(gi, o) + c.cfg.travelAdd;
		}
		return sum;
	};
	std::vector<int> assigned(c.groups.size(), -1);
	std::vector<int> covered;
	auto take = [&](SObjective& o, const std::vector<int>& recruits, float worst) {
		covered.clear();
		float tR;
		const int slowest = slowestOf(o, recruits, tR);
		valueOf(o, slowest, tR, &covered);
		for (int xi : covered) {
			taken[xi] = true;
		}
		o.isOpen = false;
		o.worst = worst;
		o.arrival = tR;
		o.recruits = recruits.size();
		for (int gi : recruits) {
			assigned[gi] = &o - objectives.data();
		}
	};

	/*
	 * Kept: a group busy with a target capped FindTarget keeps stays on its objective; one committed under
	 * min_commit_sec ago keeps it while it still holds at the keep line. An objective that keeps a group keeps every
	 * free group that holds it too (committed together, they stay together) on the same test. Safety always breaks a
	 * commitment
	 */
	std::map<int, std::vector<int>> keptAt;  // objective: its busy and min-committed groups, then its other holders
	std::map<int, std::vector<int>> othersAt;  // objective: its free holders past the minimum commitment
	std::map<int, bool> isMinAt;  // objective: some group is kept by the minimum commitment
	for (auto& kv : commits) {
		auto git = groupOf.find(kv.first);
		if ((git == groupOf.end()) || (dropReasons.find(kv.first) != dropReasons.end())) {
			continue;
		}
		const int gi = git->second;
		const SCycle::SGroup& g = c.groups[gi];
		if (!g.isEligible) {
			dropReasons[kv.first] = g.task->IsOutnumbered() ? "flagged" : "taken";
			continue;
		}
		if (!g.isFree) {
			keptAt[heldObj[gi]].push_back(gi);
		} else if (frame - kv.second.sinceFrame < c.cfg.minCommitFrames) {
			keptAt[heldObj[gi]].push_back(gi);
			isMinAt[heldObj[gi]] = true;
		} else {
			othersAt[heldObj[gi]].push_back(gi);
		}
	}
	for (auto& kv : keptAt) {
		SObjective& o = objectives[kv.first];
		auto oit = othersAt.find(kv.first);
		if (oit != othersAt.end()) {
			kv.second.insert(kv.second.end(), oit->second.begin(), oit->second.end());
		}
		const bool isAnyFree = std::any_of(kv.second.begin(), kv.second.end(),
				[&c](int gi) { return c.groups[gi].isFree; });
		float worst = 0.f;
		const bool isHolding = !isAnyFree || holds(o, kv.second, keepLine, worst);
		std::vector<int> kept;  // the busy ones stay whatever the test says: their fight is the tactical layer's
		for (int gi : kv.second) {
			if (!c.groups[gi].isFree || isHolding) {
				kept.push_back(gi);
			} else {
				dropReasons[c.groups[gi].task] = "keep line";
			}
		}
		if (kept.empty()) {
			continue;
		}
		o.isKept = true;
		o.isMinKept = isMinAt[kv.first] && isHolding;
		if (o.isMinKept) {
			float tR;
			const int slowest = slowestOf(o, kept, tR);
			o.keptGain = valueOf(o, slowest, tR, nullptr) / std::max(travelOf(o, kept), 1.f) * c.cfg.switchMargin;
		}
		take(o, kept, worst);
	}

	/*
	 * Greedy recruitment: for every open objective, the free groups whose map reaches it and that pass the spot check
	 * (the groups that hold it first, then the soonest), added until they hold it; commit the best gain, repeat
	 */
	std::map<std::pair<int, int>, bool> spotOk;  // (group, objective)
	auto isSpotOk = [&](int gi, int oi) {
		auto it = spotOk.find({gi, oi});
		if (it == spotOk.end()) {
			it = spotOk.insert({{gi, oi}, c.groups[gi].task->IsStrategySpotOk(objectives[oi].pos, frame)}).first;
		}
		return it->second;
	};
	std::vector<int> candidates;
	std::vector<int> recruits;
	std::vector<int> bestRecruits;
	float bestGainEver = 0.f;  // the greedy's best commitment this cycle (the binds log)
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
			const bool isHeld = (heldObj[candidates.front()] == oi);
			const float line = isHeld ? keepLine : goLine;
			recruits.clear();
			float worst = 0.f;
			bool isHolding = false;
			for (int gi : candidates) {
				recruits.push_back(gi);
				if (holds(o, recruits, line, worst)) {
					isHolding = true;
					break;
				}
			}
			if (!isHolding) {
				continue;  // another round may hold it, once a weak early recruit has gone elsewhere
			}
			float tR;
			const int slowest = slowestOf(o, recruits, tR);
			const float value = valueOf(o, slowest, tR, nullptr);
			if (value <= 0.f) {
				continue;
			}
			const float gain = value / std::max(travelOf(o, recruits), 1.f) * (isHeld ? c.cfg.switchMargin : 1.f);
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
		bestGainEver = std::max(bestGainEver, bestGain);
		take(objectives[best], bestRecruits, bestWorst);
	}
	// The minimum commitment binds where it kept groups on an objective that gains less than the greedy's best
	for (const SObjective& o : objectives) {
		if (o.isMinKept && (o.keptGain < bestGainEver)) {
			++stats.binds;
			circuit->DLOG("STRATEGY%s min commit binds at (%.0f, %.0f): %s gain %.2f under the best %.2f", would,
					o.pos.x, o.pos.z, o.isStrike ? "strike" : "position", o.keptGain, bestGainEver);
		}
	}

	/*
	 * Apply: new, switched, kept and dropped commitments; objectives only while live
	 */
	std::map<const IFighterTask*, SCommit> next;
	for (int gi = 0; gi < static_cast<int>(c.groups.size()); ++gi) {
		const SCycle::SGroup& g = c.groups[gi];
		if (g.task == nullptr) {
			continue;
		}
		if (assigned[gi] < 0) {
			if (isLive && g.task->HasObjective()) {
				g.task->SetObjective(-RgtVector);
			}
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

	// Allied CircuitAIs: our live commitments, the clusters they answer, and the units our controller moves
	if (cfg.isAllyShare) {
		CAllyTeam::SStrategyBoard board;
		if (isLive) {
			board.frame = frame;
			for (const auto& kv : commits) {
				board.commits.push_back({kv.second.pos, kv.second.arriveFrame, kv.second.strength});
			}
			for (size_t xi = 0; xi < c.clusters.size(); ++xi) {
				if (taken[xi]) {
					board.covered.push_back(c.clusters[xi].pos);
				}
			}
			board.unitIds = c.movedUnits;
		}
		circuit->GetAllyTeam()->SetStrategyBoard(circuit->GetSkirmishAIId(), std::move(board));
	}

	const float recruitMs = MsSince(t0);
	float classMs = 0.f;
	for (const SCycle::SClass& k : c.classes) {
		classMs += k.ms + k.groupMs;
	}
	stats.snapshotMs += c.snapshotMs + c.approachMs;
	stats.clusterMs += c.clusterMs;
	stats.classMs += classMs;
	stats.recruitMs += recruitMs;
	const float latencyMs = MsSince(c.startTime);
	stats.latencyMs += latencyMs;
	if (circuit->IsDebugLog() && (cycleCount % SUMMARY_CYCLES == 1)) {
		int eligible = 0, free = 0, peaks = 0;
		for (const SCycle::SGroup& g : c.groups) {
			eligible += g.isEligible ? 1 : 0;
			free += g.isFree ? 1 : 0;
		}
		for (const SCycle::SClass& k : c.classes) {
			peaks += k.peaks.size();
		}
		circuit->DLOG("STRATEGY%s cycle: %i groups (%i eligible, %i free), %i blobs, %i/%i clusters (ours/theirs),"
				" %i peaks in %i classes, %i objectives, %i committed; cover weight %.2f; ms: snapshot %.1f,"
				" approach %.1f, clusters+blob maps %.1f, classes %.1f, recruit %.1f; %.0f ms from snapshot to orders",
				would, int(c.groups.size()), eligible, free, int(c.blobs.size()), c.ourClusterCount,
				int(c.clusters.size()) - c.ourClusterCount, peaks, int(c.classes.size()), int(objectives.size()),
				int(commits.size()), c.coverWeight, c.snapshotMs, c.approachMs, c.clusterMs, classMs, recruitMs,
				latencyMs);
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
	if (stats.cycles == 0) {
		return;
	}
	const float n = stats.cycles;
	circuit->DLOG("STRATEGY%s minute: %i cycles (%i skipped busy), %i commits, %i switches, %i kept, %i drops,"
			" %i flagged later, min commit bound %i; avg ms: snapshot %.1f, clusters+blob maps %.1f, classes %.1f,"
			" recruit %.1f, snapshot to orders %.0f", IsLive() ? "" : " would", stats.cycles, stats.busySkips,
			stats.commits, stats.switches, stats.keeps, stats.drops, stats.flags, stats.binds, stats.snapshotMs / n,
			stats.clusterMs / n, stats.classMs / n, stats.recruitMs / n, stats.latencyMs / n);
	stats = SStats();
}

} // namespace circuit
