/*
 * FleeReach.cpp
 *
 *  Created on: Dec 13, 2026
 *      Author: Claude
 */

#include "task/fighter/FleeReach.h"
#include "task/fighter/FleeMath.h"
#include "map/MapManager.h"
#include "map/ThreatMap.h"
#include "module/MilitaryManager.h"
#include "module/RaidDefence.h"
#include "setup/SetupManager.h"
#include "terrain/FootprintGrid.h"
#include "terrain/TerrainData.h"
#include "terrain/TerrainManager.h"
#include "unit/enemy/EnemyUnit.h"
#include "unit/CircuitDef.h"
#include "unit/CircuitUnit.h"
#include "CircuitAI.h"
#include "util/Utils.h"

#include "spring/SpringMap.h"

#include "Unit.h"
#include "UnitDef.h"
#include "MoveData.h"
#include "Log.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <queue>

namespace circuit {

using namespace springai;

const SFleeState::SExcl* SFleeState::FindExcl(ICoreUnit::Id id) const
{
	auto it = std::lower_bound(excluded.begin(), excluded.end(), id,
			[](const SExcl& e, ICoreUnit::Id v) { return e.id < v; });
	return ((it != excluded.end()) && (it->id == id)) ? &*it : nullptr;
}

CFleeReach::CFleeReach(CCircuitAI* circuit, const SConfig& cfg)
		: circuit(circuit)
		, cfg(cfg)
{
	for (const std::string& name : (cfg.mode != Mode::OFF) ? cfg.never : std::set<std::string>()) {
		CCircuitDef* cdef = circuit->GetCircuitDef(name.c_str());
		if (cdef != nullptr) {
			neverIds.insert(cdef->GetId());
		} else {
			circuit->LOG("CONFIG %s: quota.flee_reach.never has an unknown unit '%s', ignored",
					circuit->GetSetupManager()->GetConfigName().c_str(), name.c_str());
		}
	}
}

CFleeReach::~CFleeReach()
{
}

CFleeChasers::CFleeChasers(CCircuitAI* circuit, const AIFloat3& pos, float speed, float headStart)
		: pos(pos)
		, speed(std::max(speed, 1.f))
		, headStart(headStart)
{
	const int frame = circuit->GetLastFrame();
	const int memory = (headStart > 0.f) ? static_cast<int>(MEMORY_SEC * FRAMES_PER_SEC) : 0;
	const CFleeReach* fleeReach = circuit->GetMilitaryManager()->GetFleeReach();
	for (const auto& kv : circuit->GetEnemyInfos()) {
		CEnemyInfo* enemy = kv.second;
		const CCircuitDef* edef = enemy->GetCircuitDef();
		if ((edef == nullptr) || enemy->IsHidden() || (pos.SqDistance2D(enemy->GetPos()) >= SQUARE(SIGHT))
			|| (!edef->IsDynamicComm()
				&& ((edef->GetGroundRange() <= 0.f) || (edef->GetThreat() * edef->GetRaidThrMod() <= 0.f))))
		{
			continue;
		}
		const float read = fleeReach->GetReach(enemy, pos.y);
		const float reach = (read >= 0.f) ? read : CFleeReach::COMM_RANGE;
		if (!edef->IsMobile()) {
			turrets.push_back({enemy, enemy->GetPos(), reach + DEFAULT_SLACK, 0.f});  // seen once: still there
		} else if (enemy->IsRecentlySeen(frame, memory)) {
			const float unseenSec = enemy->IsInRadarOrLOS() ? 0.f
					: static_cast<float>(frame - enemy->GetData()->GetLastSeen()) / FRAMES_PER_SEC;
			(edef->IsAbleToFly() ? aircraft : chasers).push_back(
					{enemy, enemy->GetPos(), reach + edef->GetSpeed() * unseenSec, edef->GetSpeed()});
		}
	}
}

float CFleeChasers::GetLeadAt(const AIFloat3& p, float sec, float maxSpeed) const
{
	float lead = std::numeric_limits<float>::max();
	for (const SChaser& c : chasers) {
		lead = std::min(lead, p.distance2D(c.pos) - c.range - (sec + headStart) * std::min(c.speed, maxSpeed));
	}
	for (const SChaser& t : turrets) {  // not into its range, and no nearer than now when we are in it
		lead = std::min(lead, p.distance2D(t.pos) - std::min(t.range, pos.distance2D(t.pos) - 1.f));
	}
	return lead;
}

float CFleeChasers::GetFireAt(const AIFloat3& p, float sec, float maxSpeed) const
{
	float fire = 0.f;
	auto add = [&fire](float lead) { fire += (lead <= 0.f) ? 1.f - lead / CFleeReach::RUN_LEAD : 0.f; };
	for (const SChaser& c : chasers) {
		add(p.distance2D(c.pos) - c.range - (sec + headStart) * std::min(c.speed, maxSpeed));
	}
	for (const SChaser& t : turrets) {
		add(p.distance2D(t.pos) - std::min(t.range, pos.distance2D(t.pos) - 1.f));
	}
	return fire;
}

float CFleeChasers::GetLead(const AIFloat3& p) const
{
	const float run = pos.distance2D(p);
	const AIFloat3 way = p - pos;
	float lead = GetLeadAt(p, run / speed);
	if (run > MIN_RUN) {
		lead = std::min(lead, GetLeadAt(pos + way * (MIN_RUN / run), MIN_RUN / speed));
	}
	for (const SChaser& a : aircraft) {
		lead = std::min(lead, p.distance2D(a.pos) - a.range - (run / speed + headStart) * a.speed);
	}
	for (const SChaser& t : turrets) {
		// The nearest the way comes to it
		const AIFloat3 to = t.pos - pos;
		const float share = utils::clamp((to.x * way.x + to.z * way.z) / std::max(SQUARE(run), 1.f), 0.f, 1.f);
		lead = std::min(lead, AIFloat3(pos + way * share).distance2D(t.pos)
				- std::min(t.range, pos.distance2D(t.pos) - 1.f));
	}
	return lead;
}

bool CFleeReach::CanFireSoon(const CFleeChasers::SChaser& c, CCircuitUnit* unit, const AIFloat3& pos, const AIFloat3& vel)
{
	const int frame = circuit->GetLastFrame();
	SEnemyCache& cache = GetCache(c.enemy, frame);
	RecordHeading(c.enemy, cache, frame);
	const float speed = std::max(GetEnemySpeed(c.enemy, cache, frame), 1.f);
	const float sec = cfg.scoutWarnSec;
	// The scout moves on as it does now: what it closes by itself in that time (nothing moving away)
	const AIFloat3 to = c.pos - pos;
	const float dist = std::max(pos.distance2D(c.pos), 1.f);
	const float closing = std::max(0.f, (vel.x * to.x + vel.z * to.z) / dist) * sec;
	const float radius = c.range + MARGIN + (c.enemy->IsInLOS() ? 0.f : RADAR_MARGIN) + closing;
	const float gap = dist - radius;
	if ((gap > 0.f) && (gap >= speed * sec)) {
		return false;
	}
	return (gap <= 0.f) || ((gap / speed + GetTurnCredit(c.enemy, cache, pos, speed, gap, frame) < sec)
			&& (GetTerrainSec(c.enemy, unit, radius, speed, frame) < sec));  // -1: nothing in its way
}

// On the raid view, as the scout's target pick and the threat map: else it runs from the prey it chose
static bool IsThreat(const CFleeChasers::SChaser& c, float minThreat)
{
	return c.enemy->GetThreat() * c.enemy->GetCircuitDef()->GetRaidThrMod() >= minThreat;
}

bool CFleeReach::IsScoutDanger(CCircuitUnit* unit, const AIFloat3& pos, float minThreat)
{
	const CCircuitDef* cdef = unit->GetCircuitDef();
	if (cdef->IsAbleToFly() || cdef->IsRoleMine()) {  // a mobile bomb has to get close
		return false;
	}
	const AIFloat3 vel = unit->GetUnit()->GetVel() * FRAMES_PER_SEC;
	const CFleeChasers chasers(circuit, pos, cdef->GetSpeed());
	return std::any_of(chasers.GetMobile().begin(), chasers.GetMobile().end(), [&](const CFleeChasers::SChaser& c) {
		return IsThreat(c, minThreat) && CanFireSoon(c, unit, pos, vel);
	}) || IsCutOff(unit, chasers, pos, minThreat);
}

bool CFleeReach::IsCutOff(CCircuitUnit* unit, const CFleeChasers& chasers, const AIFloat3& pos, float minThreat)
{
	const int frame = circuit->GetLastFrame();
	const float speed = std::max(unit->GetCircuitDef()->GetSpeed(), 1.f);
	const float coneLen = speed * cfg.coneSec;
	const float coneEnd = RUN_HEAD_START + cfg.coneSec;
	static std::vector<SBlocker> blockers;  // NOTE: micro-opt
	blockers.clear();
	for (const CFleeChasers::SChaser& t : chasers.GetTurrets()) {
		blockers.push_back({t.pos, 0.f, std::min(t.range, pos.distance2D(t.pos) - 1.f)});  // as GetLeadAt
	}
	const auto cntTurrets = blockers.size();
	const CFleeChasers::SChaser* nearest = nullptr;
	for (const CFleeChasers::SChaser& c : chasers.GetMobile()) {
		const float reach = c.range + MARGIN + (c.enemy->IsInLOS() ? 0.f : RADAR_MARGIN);
		const float dist = pos.distance2D(c.pos);
		if ((c.speed >= cfg.catchRatio * speed) || (dist > coneLen + reach + c.speed * coneEnd) || !IsThreat(c, minThreat)
			|| (GetTerrainSec(c.enemy, unit, reach, std::max(c.speed, 1.f), frame) >= coneEnd))
		{
			continue;  // the last: a cliff or structures keep it from us for longer than we look ahead
		}
		blockers.push_back({c.pos, c.speed, reach});
		if ((nearest == nullptr) || (dist < pos.distance2D(nearest->pos))) {
			nearest = &c;
		}
	}
	if (nearest == nullptr) {
		return false;
	}
	if (grid == nullptr) {
		grid = std::make_unique<CFootprintGrid>(circuit);
	}
	grid->Refresh(frame);
	const STerrainMapMobileType* mt = GetMobileType(unit->GetCircuitDef());
	const AIFloat3 away = pos - nearest->pos;
	AIFloat3 outDir;
	const int run = CastCone(pos, away, mt, blockers, speed, RUN_HEAD_START, outDir);
	if (run * 180.f / (CONE_RAYS - 1) >= cfg.coneMinDeg) {
		return false;
	}
	blockers.erase(blockers.begin() + cntTurrets, blockers.end());  // at a map edge or a cliff there may never be more
	const bool isCutOff = run < CastCone(pos, away, mt, blockers, speed, RUN_HEAD_START, outDir);
	cntCutOff += isCutOff;
	return isCutOff;
}

float CFleeReach::GetLateThreatAt(CCircuitUnit* unit, const AIFloat3& pos)
{
	if (unit->GetCircuitDef()->IsAbleToFly()) {
		return 0.f;  // CFleeChasers has the ranges at ground units
	}
	const AIFloat3 vel = unit->GetUnit()->GetVel() * FRAMES_PER_SEC;
	const CFleeChasers chasers(circuit, pos, unit->GetCircuitDef()->GetSpeed());
	float threat = 0.f;
	for (const CFleeChasers::SChaser& c : chasers.GetMobile()) {
		const float drawn = circuit->GetThreatMap()->GetDrawnThreatAt(unit, c.enemy->GetId(), pos);
		if ((drawn > 0.f) && !CanFireSoon(c, unit, pos, vel)) {
			threat += drawn;
			++cntLate;
		}
	}
	return threat;
}

bool CFleeReach::IsActive(IFighterTask::FightType type) const
{
	if (cfg.mode == Mode::OFF) {
		return false;
	}
	switch (type) {
		case IFighterTask::FightType::RAID: return cfg.isRaid;
		case IFighterTask::FightType::RAID_DEFEND: return cfg.isRaidDefend;
		case IFighterTask::FightType::CLUSTER: return cfg.isCluster;
		default: return false;
	}
}

CFleeReach::SEnemyCache& CFleeReach::GetCache(CEnemyInfo* enemy, int frame)
{
	SEnemyCache& cache = enemyCache[enemy->GetId()];
	if (cache.cdef != enemy->GetCircuitDef()) {  // new, or its id now taken by another unit
		cache = SEnemyCache();
		cache.cdef = enemy->GetCircuitDef();
	}
	cache.seenFrame = frame;
	return cache;
}

float CFleeReach::GetEnemySpeed(CEnemyInfo* enemy, SEnemyCache& cache, int frame)
{
	// The type's speed x its speed changes, read in LOS (once a second): a slow only wears off, so it never counts
	// below 1; a commander's modules count (they may slow it), and the product errs fast if one includes the other
	CCircuitDef* edef = enemy->GetCircuitDef();
	if (enemy->IsInLOS() && (frame >= cache.speedFrame + FRAMES_PER_SEC)) {
		cache.speedFrame = frame;
		Unit* u = enemy->GetUnit();
		float mult = std::max(1.f, u->GetRulesParamFloat("totalMoveSpeedChange", 1.f));
		if (edef->IsRoleComm()) {
			const float upgrades = u->GetRulesParamFloat("upgradesSpeedMult", 1.f);
			mult *= (upgrades > 0.f) ? upgrades : 1.f;
		}
		cache.speedMult = mult;
	}
	return edef->GetSpeed() * cache.speedMult;
}

void CFleeReach::RecordHeading(CEnemyInfo* enemy, SEnemyCache& cache, int frame)
{
	const AIFloat3& vel = enemy->GetVel();
	const float v = vel.Length2D();
	if (enemy->IsInLOS() && (v > 0.01f) && ((cache.dirFrame[0] < 0) || (frame >= cache.dirFrame[0] + 4))) {
		cache.dir[1] = cache.dir[0];
		cache.dirFrame[1] = cache.dirFrame[0];
		cache.dir[0] = AIFloat3(vel.x / v, 0.f, vel.z / v);
		cache.dirFrame[0] = frame;
	}
}

float CFleeReach::GetReach(CEnemyInfo* enemy, float y) const
{
	CCircuitDef* edef = enemy->GetCircuitDef();
	CEnemyUnit* data = enemy->GetData();
	float reach;
	if (edef->IsDynamicComm()) {
		const CCircuitDef::SCommWeapons* weapons = data->GetCommWeapons(circuit);
		if (weapons == nullptr) {
			return -1.f;  // not read yet: its weapons are unknown
		}
		reach = weapons->reach;
	} else {
		reach = edef->GetGroundRange();
	}
	if (edef->IsAbleToJump()) {
		reach += edef->GetJumpReach();  // ready or not: it may be ready before it gets to us (its reload isn't seen)
	}
	return reach + std::max(0.f, enemy->GetPos().y - y);  // shooting down reaches further
}

float CFleeReach::GetTurnOmega(CCircuitDef* cdef)
{
	auto it = omegas.find(cdef->GetId());
	if (it == omegas.end()) {
		it = omegas.emplace(cdef->GetId(), fleemath::TurnRateToRad(cdef->GetDef()->GetTurnRate(), FRAMES_PER_SEC)).first;
	}
	return it->second;
}

const STerrainMapMobileType* CFleeReach::GetMobileType(CCircuitDef* cdef) const
{
	return circuit->GetTerrainManager()->GetMobileTypeById(cdef->GetMobileId());
}

float CFleeReach::GetTurnCredit(CEnemyInfo* enemy, SEnemyCache& cache, const AIFloat3& to, float speed, float gap,
		int frame)
{
	// Seen moving at over 40% of its speed, on a heading it held for a moment (a sample 4..45 frames old within 20
	// degrees: not a reading taken mid-turn); not a hover (they drift through turns)
	static constexpr float MIN_SPEED_SHARE = 0.4f;
	static constexpr float STEADY_COS = 0.9397f;  // cos 20
	static constexpr float REVERSE_SHARE = 0.33f;
	if (!cfg.isTurnCredit || !enemy->IsInLOS()) {
		return 0.f;
	}
	const AIFloat3& vel = enemy->GetVel();
	const float v = vel.Length2D();
	if (v * FRAMES_PER_SEC < MIN_SPEED_SHARE * speed) {
		return 0.f;
	}
	const STerrainMapMobileType* mt = GetMobileType(enemy->GetCircuitDef());
	if ((mt != nullptr) && mt->canHover) {
		return 0.f;
	}
	const float dx = vel.x / v;
	const float dz = vel.z / v;
	bool isSteady = false;
	for (int k = 0; k < 2; ++k) {
		const int age = frame - cache.dirFrame[k];
		if ((cache.dirFrame[k] >= 0) && (age >= 4) && (age <= 45)) {
			isSteady = (dx * cache.dir[k].x + dz * cache.dir[k].z) >= STEADY_COS;
			break;
		}
	}
	if (!isSteady) {
		return 0.f;
	}
	const AIFloat3& ePos = enemy->GetPos();
	float tx = to.x - ePos.x;
	float tz = to.z - ePos.z;
	const float len = std::sqrt(tx * tx + tz * tz);
	if (len < 1.f) {
		return 0.f;
	}
	const float cosPhi = utils::clamp((dx * tx + dz * tz) / len, -1.f, 1.f);
	const float phi0 = std::acos(cosPhi);
	const float omega = GetTurnOmega(enemy->GetCircuitDef());
	return fleemath::TurnCredit(phi0, speed, REVERSE_SHARE * speed, omega, gap);
}

float CFleeReach::GetTerrainSec(CEnemyInfo* enemy, CCircuitUnit* nearest, float radius, float speed, int frame)
{
	if (!cfg.isTerrainSearch || enemy->GetCircuitDef()->IsAbleToJump()) {
		return -1.f;  // a jumper goes over what we would route it round
	}
	const auto key = std::make_pair(enemy->GetId(), nearest->GetId());
	auto it = searches.find(key);
	if ((it != searches.end()) && (frame < it->second.frame + (int)(SEARCH_VALID_SEC * FRAMES_PER_SEC))) {
		const SSearch& s = it->second;
		return (s.sec < 0.f) ? -1.f : std::max(0.f, s.sec - (float)(frame - s.frame) / FRAMES_PER_SEC
				- std::max(0.f, radius - s.radius) / speed);  // asked for a longer reach: there that much sooner
	}
	if (frame != searchFrame) {
		searchFrame = frame;
		searchCount = 0;
	}
	if (searchCount >= SEARCH_CAP) {
		++cntSearchCapped;
		return -1.f;  // no discount for it this frame from terrain
	}
	++searchCount;
	if (grid == nullptr) {
		grid = std::make_unique<CFootprintGrid>(circuit);
	}
	grid->Refresh(frame);

	const bool isTimed = circuit->IsDebugLog();  // the log's timing only
	const auto t0 = isTimed ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
	CCircuitDef* edef = enemy->GetCircuitDef();
	const STerrainMapMobileType* mt = GetMobileType(edef);
	int ex, ez, ux, uz;
	grid->PosToCell(enemy->GetPos(), ex, ez);
	grid->PosToCell(nearest->GetPos(frame), ux, uz);
	auto passable = [this, mt](int x, int z) { return grid->IsEnemyPassable(x, z, mt); };
	float sec = -1.f;
	if (fleemath::IsSegmentBlocked(ex + .5f, ez + .5f, ux + .5f, uz + .5f, passable)) {
		// The goal: every cell with a point within radius of us. The window: as far as it can go in our reaction
		// time and a second more, and radius; past it, the route is at least that long
		constexpr float CELL = CFootprintGrid::CELL;
		const float rc = radius / CELL + 0.71f;
		const float sqRc = rc * rc;
		auto isGoal = [ux, uz, sqRc](int x, int z) { return SQUARE(x - ux) + SQUARE(z - uz) <= sqRc; };
		const int maxCells = std::min(SEARCH_MAX_CELLS,
				(int)std::ceil((speed * 3.f + radius) / CELL * fleemath::OCTILE_MAX) + 2);
		int visited;
		float len = fleemath::ShortestToGoal(grid->GetWidth(), grid->GetHeight(), ex, ez, maxCells, passable, isGoal,
				scratch, visited);
		if (len < 0.f) {
			len = (float)maxCells;  // none within the window: at least that long
		}
		const float elmos = std::max(0.f, (len / fleemath::OCTILE_MAX - 1.f) * CELL);
		sec = std::max(0.f, elmos / speed - STALE_SEC);
		++cntSearches;
		if (isTimed) {
			const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
			searchMs += ms;
			searchMaxMs = std::max(searchMaxMs, ms);
		}
	}
	searches[key] = SSearch{sec, frame, radius};
	return sec;
}

bool CFleeReach::FindRun(CCircuitUnit* unit, const CFleeChasers& chasers, const AIFloat3& aim, const AIFloat3& oldEnd,
		const std::function<bool (const AIFloat3&)>& isDanger, F3Vec& outWay)
{
	// Dijkstra over the threat map's squares around us, each edge walked on the footprint grid. A square where they get us
	// by the time we are there (or in danger now) costs RUN_CAUGHT_COST times its length more for each of them, twice that
	// for one RUN_LEAD ahead and so on: into it only to get out, and no deeper than need be.
	// A faster enemy counts as keeping pace: nobody outruns it, and it must not hide the ones we can
	struct SNode {
		float cost = std::numeric_limits<float>::max();
		float len = 0.f;  // elmos walked, climbing counted as the way that takes as long on level ground
		float caught = 0.f;  // of them, where they get us, for each of them and more the further it is ahead
		int from = -1;
		bool isClosed = false;
	};
	static constexpr int CELLS = 4;  // footprint cells a square
	static constexpr float SIZE = CELLS * CFootprintGrid::CELL;
	static constexpr int WIDTH = 2 * RUN_SQUARES + 1;
	static std::vector<SNode> nodes;  // NOTE: micro-opt
	if (grid == nullptr) {
		grid = std::make_unique<CFootprintGrid>(circuit);
	}
	const int frame = circuit->GetLastFrame();
	grid->Refresh(frame);
	const AIFloat3& pos = unit->GetPos(frame);
	CCircuitDef* cdef = unit->GetCircuitDef();
	const STerrainMapMobileType* mt = GetMobileType(cdef);
	const float slopeMod = (mt != nullptr) ? mt->moveData->GetSlopeMod() : 0.f;
	const float speed = std::max(cdef->GetSpeed(), 1.f);
	int cx, cz;
	grid->PosToCell(pos, cx, cz);
	auto getCell = [cx, cz](int i, int& x, int& z) {
		x = cx + (i % WIDTH - RUN_SQUARES) * CELLS;
		z = cz + (i / WIDTH - RUN_SQUARES) * CELLS;
	};
	auto getPos = [&](int i) {
		int x, z;
		getCell(i, x, z);
		return AIFloat3((x + 0.5f) * CFootprintGrid::CELL, pos.y, (z + 0.5f) * CFootprintGrid::CELL);
	};
	auto getLeg = [&](int i, int dx, int dz) {  // elmos of level ground that take as long; < 0: no way
		const float step = ((dx != 0) && (dz != 0)) ? CFootprintGrid::CELL * 1.41421356f : CFootprintGrid::CELL;
		float leg = 0.f;
		int x, z;
		getCell(i, x, z);
		for (int s = 1; s <= CELLS; ++s) {
			const int nx = x + dx * s;
			const int nz = z + dz * s;
			if ((nx < 0) || (nz < 0) || (nx >= grid->GetWidth()) || (nz >= grid->GetHeight())
				|| (!cdef->IsAbleToFly() && !grid->IsOwnPassable(nx, nz, mt)))
			{
				return -1.f;
			}
			leg += step * (1.f + ((slopeMod > 0.f) ? slopeMod * grid->GetClimb(nx - dx, nz - dz, nx, nz, mt) : 0.f));
		}
		return leg;
	};

	nodes.assign(WIDTH * WIDTH, SNode());
	const int start = RUN_SQUARES * WIDTH + RUN_SQUARES;
	nodes[start].cost = 0.f;
	using Entry = std::pair<float, int>;  // cost, square
	std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> open;
	open.push({0.f, start});
	int best = -1;
	bool isBestRun = false;  // RUN_MIN long
	float bestScore = 0.f;
	while (!open.empty()) {
		const int i = open.top().second;
		open.pop();
		if (nodes[i].isClosed) {
			continue;
		}
		nodes[i].isClosed = true;
		const SNode n = nodes[i];
		if (i != start) {
			// The end: a real run if there is any, with the most lead (RUN_LEAD is enough) for the least way under fire, a
			// little for the way it gets us toward aim, the old one unless another is clearly better
			const AIFloat3 p = getPos(i);
			const bool isRun = n.len >= RUN_MIN;
			const bool isOld = utils::is_valid(oldEnd) && (p.SqDistance2D(oldEnd) < SQUARE(SIZE * 1.5f));
			const float score = utils::clamp(chasers.GetLeadAt(p, n.len / speed, speed), 0.f, RUN_LEAD) - n.caught
					- p.distance2D(aim) * RUN_AIM_SHARE + (isOld ? SIZE : 0.f);
			if ((best < 0) || (isRun && !isBestRun) || ((isRun == isBestRun) && (score > bestScore))) {
				best = i;
				isBestRun = isRun;
				bestScore = score;
			}
		}
		for (int k = 0; k < 9; ++k) {
			const int dx = k % 3 - 1;
			const int dz = k / 3 - 1;
			const int x = i % WIDTH + dx;
			const int z = i / WIDTH + dz;
			const int to = z * WIDTH + x;
			if ((k == 4) || (x < 0) || (z < 0) || (x >= WIDTH) || (z >= WIDTH) || nodes[to].isClosed) {
				continue;
			}
			const float leg = (n.cost + SIZE < nodes[to].cost) ? getLeg(i, dx, dz) : -1.f;
			if ((leg < 0.f) || (n.cost + leg >= nodes[to].cost)) {
				continue;
			}
			const AIFloat3 p = getPos(to);
			const float fire = chasers.GetFireAt(p, (n.len + leg) / speed, speed);
			const float caught = leg * ((fire > 0.f) ? fire : isDanger(p) ? 1.f : 0.f);
			const float cost = n.cost + leg + caught * RUN_CAUGHT_COST;
			if (cost < nodes[to].cost) {
				nodes[to].cost = cost;
				nodes[to].len = n.len + leg;
				nodes[to].caught = n.caught + caught;
				nodes[to].from = i;
				open.push({cost, to});
			}
		}
	}
	outWay.clear();
	for (int i = best; (i >= 0) && (i != start); i = nodes[i].from) {
		AIFloat3 p = getPos(i);
		p.y = circuit->GetMap()->GetElevationAt(p.x, p.z);
		outWay.push_back(p);
	}
	std::reverse(outWay.begin(), outWay.end());
	return !outWay.empty();
}

void CFleeReach::Prune(int frame)
{
	if (frame < pruneFrame + FRAMES_PER_SEC * 10) {
		return;
	}
	pruneFrame = frame;
	std::erase_if(enemyCache, [frame](const auto& kv) { return frame >= kv.second.seenFrame + FRAMES_PER_SEC * 10; });
	std::erase_if(searches, [frame](const auto& kv) { return frame >= kv.second.frame + FRAMES_PER_SEC; });
}

int CFleeReach::CastCone(const AIFloat3& pos, const AIFloat3& havenDir, const STerrainMapMobileType* mt,
		const std::vector<SBlocker>& blockers, float speed, float tau, AIFloat3& outDir)
{
	const float len = speed * cfg.coneSec;
	const int steps = std::max(1, (int)(len / CONE_STEP));
	const float base = std::atan2(havenDir.z, havenDir.x);
	const float maxX = CTerrainManager::GetTerrainWidth();
	const float maxZ = CTerrainManager::GetTerrainHeight();
	std::vector<bool> open(CONE_RAYS, false);
	for (int i = 0; i < CONE_RAYS; ++i) {
		const float a = base + (i - CONE_RAYS / 2) * (fleemath::PI / 8.f);
		const float dx = std::cos(a);
		const float dz = std::sin(a);
		bool isOpen = true;
		for (int s = 1; (s <= steps) && isOpen; ++s) {
			const float dist = s * CONE_STEP;
			const AIFloat3 p(pos.x + dx * dist, pos.y, pos.z + dz * dist);
			if ((p.x < 0.f) || (p.z < 0.f) || (p.x >= maxX) || (p.z >= maxZ)) {
				isOpen = false;
				break;
			}
			int cx, cz;
			grid->PosToCell(p, cx, cz);
			if (!grid->IsOwnPassable(cx, cz, mt)) {
				isOpen = false;
				break;
			}
			const float t = tau + dist / speed;
			for (const SBlocker& b : blockers) {
				if (fleemath::TimeToFire(b.pos.distance2D(p), b.reach, 0.f, b.speed) < t) {
					isOpen = false;
					break;
				}
			}
		}
		open[i] = isOpen;
	}
	int mid;
	const int run = fleemath::WidestRun(open, mid);
	if (mid >= 0) {
		const float a = base + (mid - CONE_RAYS / 2) * (fleemath::PI / 8.f);
		outDir = AIFloat3(std::cos(a), 0.f, std::sin(a));
	}
	return run;
}

void CFleeReach::Evaluate(SFleeState& state, const std::set<CCircuitUnit*>& units, const AIFloat3& moveGoal,
		const AIFloat3& haven, int gapFrames, int frame)
{
	if ((frame == state.evalFrame) && !state.isForce) {
		return;
	}
	state.isForce = false;
	state.evalFrame = frame;
	state.wasHolding = state.IsHolding();
	std::erase_if(state.banned, [frame](const auto& kv) { return frame >= kv.second; });

	// The group: its slowest unit sets the pace, its slowest turner the turn round
	float speed = std::numeric_limits<float>::max();
	float omega = std::numeric_limits<float>::max();
	bool isHover = false;
	const STerrainMapMobileType* groupMt = nullptr;
	for (CCircuitUnit* u : units) {
		CCircuitDef* cdef = u->GetCircuitDef();
		if (cdef->IsAbleToFly()) {
			state.excluded.clear();  // not for aircraft groups
			return;
		}
		speed = std::min(speed, cdef->GetSpeed());
		omega = std::min(omega, GetTurnOmega(cdef));
		const STerrainMapMobileType* mt = GetMobileType(cdef);
		isHover |= (mt != nullptr) && mt->canHover;
		if (groupMt == nullptr) {
			groupMt = mt;
		}
	}
	if (units.empty() || (speed <= 0.f)) {
		state.excluded.clear();
		return;
	}
	const float gapSec = (float)gapFrames / FRAMES_PER_SEC;
	const float tau = gapSec + fleemath::TurnRoundSec(omega);
	const float turnRadius = fleemath::TurnRadius(speed, omega);
	state.tau = tau;
	state.speed = speed;

	// The enemies drawn where our units stand, each with our unit nearest to it
	CThreatMap* threatMap = circuit->GetThreatMap();
	const float sqSize = threatMap->GetSquareSize();
	static std::vector<CEnemyInfo*> cands;  // NOTE: micro-opt
	cands.clear();
	for (const auto& kv : threatMap->GetDrawnEnemies()) {
		const CThreatMap::SDrawnEnemy& d = kv.second;
		const float rangeElmos = (std::max(d.rangeLand, d.rangeWater) + 1.5f) * sqSize;
		if (rangeElmos <= 1.5f * sqSize) {
			continue;  // not drawn on the ground layers
		}
		bool isTouch = false;
		for (CCircuitUnit* u : units) {
			const AIFloat3& p = u->GetPos(frame);
			if (p.SqDistance2D(d.pos) <= SQUARE(rangeElmos) && (threatMap->GetDrawnThreatAt(u, kv.first, p) > 0.f)) {
				isTouch = true;
				break;
			}
		}
		CEnemyInfo* enemy = isTouch ? circuit->GetEnemyInfo(kv.first) : nullptr;
		if (enemy != nullptr) {
			cands.push_back(enemy);
		}
	}

	static std::vector<SFleeState::SExcl> newExcl;  // NOTE: micro-opt
	newExcl.clear();
	for (CEnemyInfo* enemy : cands) {
		const ICoreUnit::Id id = enemy->GetId();
		CCircuitDef* edef = enemy->GetCircuitDef();
		// Never left out: unknown type, statics, aircraft, the never list, out of radar and LOS (or hidden), a
		// commander seen only on radar (its modules unknown), one that hit us while left out
		if ((edef == nullptr) || !edef->IsMobile() || edef->IsAbleToFly() || (neverIds.count(edef->GetId()) != 0)
			|| enemy->IsHidden() || !enemy->IsInRadarOrLOS() || (edef->IsRoleComm() && !enemy->IsInLOS())
			|| (state.banned.count(id) != 0))
		{
			continue;
		}
		SEnemyCache& cache = GetCache(enemy, frame);
		const float vE = GetEnemySpeed(enemy, cache, frame);
		const AIFloat3& ePos = enemy->GetFightPos();
		if (vE >= cfg.catchRatio * speed) {
			++cntFast;  // it runs us down: its threat stands
			RecordHeading(enemy, cache, frame);
			continue;
		}
		// Judged against our unit nearest to where it is now
		CCircuitUnit* nearest = *units.begin();
		for (CCircuitUnit* u : units) {
			if (u->GetPos(frame).SqDistance2D(ePos) < nearest->GetPos(frame).SqDistance2D(ePos)) {
				nearest = u;
			}
		}
		const AIFloat3& uPos = nearest->GetPos(frame);
		const float reach = GetReach(enemy, uPos.y);
		if (reach < 0.f) {
			continue;
		}
		const float margin = MARGIN + (enemy->IsInLOS() ? 0.f : RADAR_MARGIN);
		const float d = uPos.distance2D(ePos);
		// Our closing speed on it: along the way to our goal (none moving away; all of it with no goal known)
		float closing = speed;
		if (utils::is_valid(moveGoal) && (d > 1.f)) {
			const float gx = moveGoal.x - uPos.x;
			const float gz = moveGoal.z - uPos.z;
			const float gl = std::sqrt(gx * gx + gz * gz);
			closing = (gl > 1.f) ? speed * std::max(0.f, (gx * (ePos.x - uPos.x) + gz * (ePos.z - uPos.z)) / (gl * d))
					: 0.f;
		}
		const float deltaU = (closing * gapSec + turnRadius) * (isHover ? 2.f : 1.f);
		const float gap = d - reach - margin - deltaU - vE * STALE_SEC;
		const bool wasExcl = state.FindExcl(id) != nullptr;
		const float need = tau + (wasExcl ? 0.f : cfg.grantSec);
		const float t = gap / vE;
		int how = 0;  // 1 straight, 2 after its turn, 3 round terrain or structures
		if (gap > 0.f) {
			if (t >= need) {
				how = 1;
			} else if (t + GetTurnCredit(enemy, cache, uPos, vE, gap, frame) >= need) {
				how = 2;
			} else {
				const float radius = reach + margin + deltaU + speed * SEARCH_VALID_SEC;
				if (GetTerrainSec(enemy, nearest, radius, vE, frame) >= need) {
					how = 3;
				}
			}
		}
		RecordHeading(enemy, cache, frame);
		if (how == 0) {
			continue;
		}
		(how == 1) ? ++cntStraight : (how == 2) ? ++cntTurn : ++cntTerrain;
		newExcl.push_back({id, ePos, vE, reach, margin});
	}

	if (!newExcl.empty()) {
		// The escape cone, per cluster of our units, cast from the one nearest a left-out enemy. Blockers: what stays
		// or comes slowly (statics, enemies slower than the catch ratio, the left-out ones, fakes, blips); faster
		// enemies aren't left out, so their threat already decides
		if (grid == nullptr) {
			grid = std::make_unique<CFootprintGrid>(circuit);
		}
		grid->Refresh(frame);
		AIFloat3 centre(0.f, 0.f, 0.f);
		for (CCircuitUnit* u : units) {
			centre += u->GetPos(frame);
		}
		centre /= units.size();
		float spread = 0.f;
		for (CCircuitUnit* u : units) {
			spread = std::max(spread, centre.distance2D(u->GetPos(frame)));
		}
		const float coneLen = speed * cfg.coneSec;
		const float coneEnd = tau + cfg.coneSec;
		static std::vector<SBlocker> blockers;  // NOTE: micro-opt
		blockers.clear();
		auto addBlocker = [&](const AIFloat3& p, float v, float reach, float margin) {
			if (centre.distance2D(p) <= spread + coneLen + reach + margin + v * coneEnd) {
				blockers.push_back({p, v, reach + margin});
			}
		};
		const float blipSpeed = cfg.catchRatio * speed;
		// A quick cull before any lookup: no blocker moves faster than blipSpeed, and none we know reaches 2000
		const float sqCull = SQUARE(spread + coneLen + blipSpeed * coneEnd + MARGIN + RADAR_MARGIN + 2000.f);
		for (const auto& kv : circuit->GetEnemyInfos()) {
			CEnemyInfo* enemy = kv.second;
			if (enemy->IsHidden() || (centre.SqDistance2D(enemy->GetPos()) > sqCull)) {
				continue;
			}
			CCircuitDef* edef = enemy->GetCircuitDef();
			const float margin = MARGIN + (enemy->IsInLOS() ? 0.f : RADAR_MARGIN);
			if (edef == nullptr) {
				if (enemy->IsInRadarOrLOS()) {
					addBlocker(enemy->GetPos(), blipSpeed, BLIP_RANGE, margin);
				}
				continue;
			}
			if (edef->IsAbleToFly()) {
				continue;
			}
			if (!edef->IsMobile()) {
				const float range = edef->GetGroundRange();
				if (range > 0.f) {
					addBlocker(enemy->GetPos(), 0.f, range, MARGIN);  // a ghost too: it is still there
				}
				continue;
			}
			if (!enemy->IsInRadarOrLOS()) {
				continue;
			}
			SEnemyCache& cache = GetCache(enemy, frame);
			const float vE = GetEnemySpeed(enemy, cache, frame);
			if (vE >= cfg.catchRatio * speed) {
				continue;
			}
			float reach = GetReach(enemy, centre.y);
			if (reach < 0.f) {
				reach = std::max(edef->GetGroundRange(), COMM_RANGE);
			}
			if (reach <= 0.f) {
				continue;  // unarmed
			}
			addBlocker(enemy->GetFightPos(), vE, reach, margin);
		}
		for (CEnemyFake* fake : circuit->GetMapManager()->GetEnemyFakes()) {
			CCircuitDef* edef = fake->GetCircuitDef();
			if ((edef == nullptr) || edef->IsAbleToFly()) {
				continue;
			}
			const float v = edef->IsMobile() ? std::min(edef->GetSpeed(), blipSpeed) : 0.f;
			addBlocker(fake->GetPos(), v, std::max(edef->GetGroundRange(), 0.f), RADAR_MARGIN);
		}

		// Clusters: units within CLUSTER_DIST of a cluster's first unit share its cone
		struct SCluster {
			AIFloat3 seed;
			CCircuitUnit* cast;
			float castDist;
		};
		static std::vector<SCluster> clusters;  // NOTE: micro-opt
		clusters.clear();
		for (CCircuitUnit* u : units) {
			const AIFloat3& p = u->GetPos(frame);
			float threatDist = std::numeric_limits<float>::max();
			for (const SFleeState::SExcl& e : newExcl) {
				threatDist = std::min(threatDist, p.distance2D(e.pos));
			}
			auto it = std::find_if(clusters.begin(), clusters.end(),
					[&p](const SCluster& c) { return c.seed.SqDistance2D(p) <= SQUARE(CLUSTER_DIST); });
			if (it == clusters.end()) {
				clusters.push_back({p, u, threatDist});
			} else if (threatDist < it->castDist) {
				it->cast = u;
				it->castDist = threatDist;
			}
		}
		const float rayDeg = 180.f / (CONE_RAYS - 1);
		const float minDeg = (state.wasHolding && state.isConeOpen) ? cfg.coneMinDeg * 0.5f : cfg.coneMinDeg;
		int minRun = CONE_RAYS + 1;
		AIFloat3 minDir(0.f, 0.f, 0.f);
		bool isOpen = true;
		for (const SCluster& c : clusters) {
			const AIFloat3& p = c.cast->GetPos(frame);
			AIFloat3 dir(0.f, 0.f, 0.f);
			if (utils::is_valid(haven) && (p.SqDistance2D(haven) > 1.f)) {
				dir = AIFloat3(haven.x - p.x, 0.f, haven.z - p.z);
			} else {
				// No haven: straight away from the nearest left-out enemy
				const SFleeState::SExcl* nearE = &newExcl.front();
				for (const SFleeState::SExcl& e : newExcl) {
					if (p.SqDistance2D(e.pos) < p.SqDistance2D(nearE->pos)) {
						nearE = &e;
					}
				}
				dir = AIFloat3(p.x - nearE->pos.x, 0.f, p.z - nearE->pos.z);
			}
			const float dl = std::sqrt(dir.x * dir.x + dir.z * dir.z);
			dir = (dl > 0.01f) ? AIFloat3(dir.x / dl, 0.f, dir.z / dl) : AIFloat3(1.f, 0.f, 0.f);
			AIFloat3 outDir = dir;
			const int run = CastCone(p, dir, groupMt, blockers, speed, tau, outDir);
			isOpen = isOpen && (run * rayDeg >= minDeg);
			if (run < minRun) {
				minRun = run;
				minDir = (run > 0) ? outDir : AIFloat3(0.f, 0.f, 0.f);  // the most exposed cluster's way out
			}
		}
		// A lapse's escape moves along it at once (GetEscapePos); none open: the path decides
		state.escapeDir = minDir;
		if (!isOpen) {
			++cntCone;
			newExcl.clear();
		}
		state.isConeOpen = isOpen;
	} else {
		state.isConeOpen = false;
	}

	std::sort(newExcl.begin(), newExcl.end(), [](const SFleeState::SExcl& a, const SFleeState::SExcl& b) {
		return a.id < b.id;
	});
	state.excluded = newExcl;
}

float CFleeReach::GetExclThreatAt(const SFleeState& state, CCircuitUnit* unit, const AIFloat3& pos,
		bool isTargetPick) const
{
	if (state.excluded.empty()) {
		return 0.f;
	}
	CThreatMap* threatMap = circuit->GetThreatMap();
	const CRaidDefence* raidDefence = circuit->GetMilitaryManager()->GetRaidDefence();
	float threat = 0.f;
	for (const SFleeState::SExcl& e : state.excluded) {
		if (raidDefence->IsRiotFreeEnemy(unit, e.id) || (isTargetPick && raidDefence->IsFreeEnemy(e.id))) {
			continue;  // already left out there: not twice
		}
		threat += threatMap->GetDrawnThreatAt(unit, e.id, pos);
	}
	return threat;
}

float CFleeReach::GetExclThreatAtSpot(const SFleeState& state, CCircuitUnit* unit, const AIFloat3& cellPos,
		const AIFloat3& spot, float sec, bool isTargetPick) const
{
	if (state.excluded.empty()) {
		return 0.f;
	}
	CThreatMap* threatMap = circuit->GetThreatMap();
	const CRaidDefence* raidDefence = circuit->GetMilitaryManager()->GetRaidDefence();
	// Positions are as old as the evaluation: that time is gone from each enemy's
	const float elapsed = (float)(circuit->GetLastFrame() - state.evalFrame) / FRAMES_PER_SEC;
	float threat = 0.f;
	for (const SFleeState::SExcl& e : state.excluded) {
		if (raidDefence->IsRiotFreeEnemy(unit, e.id) || (isTargetPick && raidDefence->IsFreeEnemy(e.id))) {
			continue;
		}
		const float t = fleemath::TimeToFire(e.pos.distance2D(spot), e.reach, e.margin, e.speed) - elapsed - STALE_SEC;
		if (t >= sec) {
			threat += threatMap->GetDrawnThreatAt(unit, e.id, cellPos);
		}
	}
	return threat;
}

void CFleeReach::OnDangerCheck(SFleeState& state, const std::set<CCircuitUnit*>& units, bool isRawDanger,
		bool isDanger, int frame)
{
	const bool isCounted = (frame != state.checkFrame);
	state.checkFrame = frame;
	if (isCounted && isRawDanger && state.IsHolding()) {
		++cntChecks;
		if (!isDanger) {
			++cntAvoided;
		}
	}
	state.isLapsed = isDanger && state.wasHolding;
	state.lastDanger = isDanger;
	if (!circuit->IsDebugLog()) {
		state.isEpisode = false;  // episodes are for the log only
		return;
	}
	if (isRawDanger && !isDanger) {
		if (!state.isEpisode) {
			state.isEpisode = true;
			state.episodeFrame = frame;
			state.dealt = 0.f;
			state.lostToExcl = 0;
			state.startValues.clear();
			for (CCircuitUnit* u : units) {
				state.startValues.push_back({u->GetId(), std::max(0.f, u->GetHealthPercent()) * u->GetCircuitDef()->GetCostM()});
			}
		}
	} else if (state.isEpisode) {
		EndEpisode(state, isRawDanger && isDanger, frame);
	}
}

void CFleeReach::EndEpisode(SFleeState& state, bool isFlee, int frame)
{
	state.isEpisode = false;
	float taken = 0.f;
	int lost = 0;
	for (const auto& kv : state.startValues) {
		CCircuitUnit* u = circuit->GetTeamUnit(kv.first);
		if (u == nullptr) {
			++lost;
			taken += kv.second;
		} else {
			taken += std::max(0.f, kv.second - std::max(0.f, u->GetHealthPercent()) * u->GetCircuitDef()->GetCostM());
		}
	}
	++cntEpisodes;
	cntEpisodeFlee += isFlee ? 1 : 0;
	epDealt += state.dealt;
	epTaken += taken;
	epLost += lost;
	epLostToExcl += state.lostToExcl;
	state.startValues.clear();
}

void CFleeReach::OnUnitDamaged(SFleeState& state, CEnemyInfo* attacker, int frame)
{
	if ((attacker != nullptr) && (state.FindExcl(attacker->GetId()) != nullptr)) {
		state.banned[attacker->GetId()] = frame + BAN_FRAMES;  // our reading of it was wrong: its threat counts
		state.isForce = true;
	}
}

void CFleeReach::OnUnitDestroyed(SFleeState& state, CEnemyInfo* attacker)
{
	if (state.isEpisode && (attacker != nullptr) && (state.FindExcl(attacker->GetId()) != nullptr)) {
		++state.lostToExcl;
	}
}

void CFleeReach::OnEnemyDamaged(SFleeState& state, CEnemyInfo* enemy, float damage)
{
	if (!state.isEpisode) {
		return;
	}
	CCircuitDef* edef = enemy->GetCircuitDef();
	if ((edef == nullptr) || (edef->GetHealth() <= 0.f)) {
		return;
	}
	state.dealt += std::min(damage, edef->GetHealth()) / edef->GetHealth() * enemy->GetCost();
}

bool CFleeReach::IsReengageAllowed(SFleeState& state, ICoreUnit::Id targetId, int frame) const
{
	std::erase_if(state.reengaged, [frame](const auto& kv) { return frame >= kv.second.second + REENGAGE_FRAMES; });
	auto it = state.reengaged.find(targetId);
	if (it == state.reengaged.end()) {
		state.reengaged[targetId] = {1, frame};
		return true;
	}
	if (it->second.first >= REENGAGE_MAX) {
		return false;
	}
	++it->second.first;
	return true;
}

AIFloat3 CFleeReach::GetEscapePos(const SFleeState& state, const AIFloat3& pos) const
{
	if (state.escapeDir.SqLength2D() < 0.25f) {
		return -RgtVector;
	}
	const float len = state.speed * cfg.coneSec;
	AIFloat3 dest(pos.x + state.escapeDir.x * len, pos.y, pos.z + state.escapeDir.z * len);
	dest.x = utils::clamp(dest.x, (float)SQUARE_SIZE, (float)CTerrainManager::GetTerrainWidth() - SQUARE_SIZE);
	dest.z = utils::clamp(dest.z, (float)SQUARE_SIZE, (float)CTerrainManager::GetTerrainHeight() - SQUARE_SIZE);
	return dest;
}

void CFleeReach::Log()
{
	if (!circuit->IsDebugLog() || (cfg.mode == Mode::OFF)) {
		return;
	}
	circuit->DLOG("FLEE_REACH last 60 s (mode %s): %i danger checks with an enemy to leave out, %i of them out of"
			" danger after it; left out %i on the straight time, %i after their turn, %i round terrain or structures;"
			" %i cancelled by the cone; %i too fast to leave out; %i polls; %i terrain searches (avg %.2f ms, max %.2f"
			" ms), %i skipped at the cap; %i enemies a scout stood near without danger (can't fire in time);"
			" %i scout checks with the ways out closing; %i episodes: dealt %.0f metal, took %.0f, lost %i units (%i to"
			" left-out enemies), %i ended in a flee",
			(cfg.mode == Mode::ON) ? "on" : "log", cntChecks, cntAvoided, cntStraight, cntTurn, cntTerrain, cntCone,
			cntFast, cntPolls, cntSearches, (cntSearches > 0) ? searchMs / cntSearches : 0.0, searchMaxMs,
			cntSearchCapped, cntLate, cntCutOff, cntEpisodes, epDealt, epTaken, epLost, epLostToExcl, cntEpisodeFlee);
	cntChecks = cntAvoided = cntStraight = cntTerrain = cntTurn = cntCone = cntFast = cntPolls = cntLate = cntCutOff = 0;
	cntSearches = cntSearchCapped = cntEpisodes = cntEpisodeFlee = epLost = epLostToExcl = 0;
	searchMs = searchMaxMs = 0.0;
	epDealt = epTaken = 0.f;
}

} // namespace circuit
