/*
 * ClusterAttackTask.cpp
 *
 *  Created on: Dec 17, 2026
 *      Author: Claude
 */

#include "task/fighter/ClusterAttackTask.h"
#include "module/ClusterPlanner.h"
#include "module/MilitaryManager.h"
#include "task/TaskManager.h"
#include "terrain/TerrainManager.h"
#include "terrain/path/PathFinder.h"
#include "terrain/path/QueryPathSingle.h"
#include "unit/action/TravelAction.h"
#include "unit/enemy/EnemyUnit.h"
#include "unit/CircuitUnit.h"
#include "CircuitAI.h"
#include "util/Utils.h"

#include "spring/SpringMap.h"

#include <algorithm>
#include <limits>
#include <map>

namespace circuit {

using namespace springai;

namespace {
const float FALLBACK_SPREAD   = 150.f;  // falling back, each unit keeps its offset from the centre up to this
const float FALLBACK_NEW_GOAL = 64.f;   // a fallback point this far from the last one is sent again at once
const int   FALLBACK_RESEND   = FRAMES_PER_SEC * 2;  // else the move is sent again this often
const float PICK_STICK        = 1.25f;  // the current target's score counts this much more (no flicker)
const float PICK_DIST         = 400.f;  // a target's score halves at this distance from the centre
const float PICK_HIT_SHARE    = 0.5f;   // a target: one the units holding this share of the strength can go after
const float PICK_CONTACT      = 1.25f;  // x a fighter's range: an enemy this near one is in contact (runners are shot)
}  // namespace

const char* CClusterAttackTask::VerdictName(Verdict v)
{
	static const char* names[] = {"HOLD", "FIGHT", "FALL BACK"};
	return names[static_cast<size_t>(v)];
}

CClusterAttackTask::CClusterAttackTask(ITaskManager* mgr, int id)
		: CAttackTask(mgr, 0.f, 1.f)
{
	fightType = FightType::CLUSTER;  // never among attack groups (merges, reinforcing, the floor, the balance)
	view.id = id;
	view.formFrame = mgr->GetCircuit()->GetLastFrame();
}

CClusterAttackTask::~CClusterAttackTask()
{
}

void CClusterAttackTask::AssignTo(CCircuitUnit* unit)
{
	CAttackTask::AssignTo(unit);
	view.isUpdateDue = true;  // its orders at the next poll at the latest (a new cluster's: in the pass that forms it)
}

void CClusterAttackTask::RemoveAssignee(CCircuitUnit* unit)
{
	// As CAttackTask::RemoveAssignee, but a cluster never ends itself when empty: the planner ends it
	const bool isComm = (unit == comm);
	const CommEnd reason = commEnd;
	if (isComm) {
		comm = nullptr;
		commEnd = CommEnd::NONE;
	}
	ISquadTask::RemoveAssignee(unit);
	fallbackSent.erase(unit);
	if (isComm) {
		HandCommBack(unit, (reason != CommEnd::NONE) ? reason : CommEnd::TAKEN);
	}
	GetMilitaryMgr()->GetClusterPlanner()->OnClusterLeave(this, unit);
	if (leader != nullptr) {
		UpdateHighestRange();
		UpdateEscortMode(manager->GetCircuit()->GetLastFrame());
	}
}

void CClusterAttackTask::Start(CCircuitUnit* unit)
{
	// Its orders come with the cluster's update: in the same pass for a new cluster, at the next poll for a newcomer.
	// Till then it keeps its last order (lending doesn't stop it)
}

void CClusterAttackTask::Update()
{
	++updCount;
	const int frame = manager->GetCircuit()->GetLastFrame();
	view.isUpdateDue = false;
	// The commander's own end (leash, time, hide, disarm, morph): it leaves, the cluster goes on
	if ((comm != nullptr) && UpdateComm(frame) && (IsDead() || units.empty())) {
		return;
	}
	if (units.empty() || (leader == nullptr)) {
		return;  // the planner ends it
	}
	UpdateEscortMode(frame);
	UpdateScoots(frame);  // reload_scoot
	switch (view.verdict) {
		case Verdict::FIGHT: {
			Fight(frame);
		} break;
		case Verdict::FALL_BACK: {
			FallBack(frame);
		} break;
		default: break;  // HOLD: the planner releases everyone in this pass
	}
}

void CClusterAttackTask::Fight(int frame)
{
	state = State::ENGAGE;
	fallbackGoal = -RgtVector;
	CEnemyInfo* enemy = PickTarget(frame);
	if (enemy == nullptr) {
		// Nothing in reach it can hit, or every target is held (no safe spot on it, or stalled): its units keep their
		// last orders (firing spots, holds) rather than walk into the enemies' centre
		SetTarget(nullptr);
		return;
	}
	SetTarget(enemy);
	// The attack group's fight: firing spots (joint), melee spots and spread, kiting, escorts, scoots. Members far from
	// the target walk straight to their spots (IsOutOfReach: never), so every unit the ratio counted comes
	Attack(frame);
	// No safe firing spot for anyone, or the group stalls on it: pass on it a while (heldBans), the next pick takes
	// another target in reach
	if (IsAllHolding() || IsGroupStalled()) {
		Ban(heldBans, target, -1, frame);
		ResetStalls(frame);
		view.isUpdateDue = true;
	}
	// Single exposed units back to the safe ones; the rest fight on. When most of its strength is exposed the ratio has
	// already judged that fight: nobody is pulled
	if (!IsInDanger(frame, GetMilitaryMgr()->GetAttackFleeShare()) && IsAnyEndangered()) {
		PullBackEndangered(frame, true);
	}
}

void CClusterAttackTask::FallBack(int frame)
{
	state = State::DISENGAGE;
	SetTarget(nullptr);
	const AIFloat3& goal = view.fallbackPos;
	if (!utils::is_valid(goal)) {
		return;
	}
	const bool isNewGoal = !utils::is_valid(fallbackGoal) || (goal.SqDistance2D(fallbackGoal) > SQUARE(FALLBACK_NEW_GOAL));
	if (!isNewGoal && (frame < fallbackOrderFrame + FALLBACK_RESEND)) {
		return;
	}
	if (isNewGoal) {
		fallbackGoal = goal;
		++fallbackEpoch;  // late paths to the last point are dropped
		fallbackSent.clear();
	}
	fallbackOrderFrame = frame;
	// The attack group's escape path (threat as cost, no cap: the least-threat way out, never straight through the
	// enemy), one per move type from its unit nearest the centre: a cluster mixes bots, vehicles and hovers. As the
	// attack group's escape, a unit keeps its current orders until its path comes back. At a resend only units with no
	// path yet (newcomers, a straight move after no path was found)
	std::map<STerrainMapMobileType::Id, CCircuitUnit*> heads;
	for (CCircuitUnit* unit : units) {
		if ((unit->Blocker() != nullptr) || (fallbackSent.find(unit) != fallbackSent.end())) {
			continue;
		}
		CCircuitUnit*& head = heads[unit->GetCircuitDef()->GetMobileId()];
		if ((head == nullptr)
			|| (unit->GetPos(frame).SqDistance2D(view.centre) < head->GetPos(frame).SqDistance2D(view.centre)))
		{
			head = unit;
		}
	}
	CCircuitAI* circuit = manager->GetCircuit();
	CPathFinder* pathfinder = circuit->GetPathfinder();
	const int epoch = fallbackEpoch;
	for (const auto& kv : heads) {
		CCircuitUnit* head = kv.second;
		const STerrainMapMobileType::Id mobileId = kv.first;
		std::shared_ptr<IPathQuery> query = pathfinder->CreatePathSingleQuery(
				head, circuit->GetThreatMap(), frame, head->GetPos(frame), goal, pathfinder->GetSquareSize());
		SetRouteThreat(query.get(), AttackRoute::FLEE);  // as the attack group's escape (Flee)
		pathQueries[head] = query;  // a newer query for the head drops this one (IsQueryAlive)
		query->HoldTask(this);
		pathfinder->RunQuery(query, [this, mobileId, epoch](const IPathQuery* query) {
			if (this->IsQueryAlive(query)) {
				this->ApplyFallbackPath(mobileId, static_cast<const CQueryPathSingle*>(query), epoch);
			}
		});
	}
}

void CClusterAttackTask::ApplyFallbackPath(STerrainMapMobileType::Id mobileId, const CQueryPathSingle* query, int epoch)
{
	// Only while still falling back to that point (a FIGHT or a new point since drops it)
	if ((view.verdict != Verdict::FALL_BACK) || (epoch != fallbackEpoch)) {
		return;
	}
	CTerrainManager* terrainMgr = manager->GetCircuit()->GetTerrainManager();
	const int frame = manager->GetCircuit()->GetLastFrame();
	const std::shared_ptr<PathInfo>& path = query->GetPathInfo();
	for (CCircuitUnit* unit : units) {
		if ((unit->Blocker() != nullptr) || (unit->GetCircuitDef()->GetMobileId() != mobileId)
			|| (fallbackSent.find(unit) != fallbackSent.end()))
		{
			continue;
		}
		// Each unit to its own place round the point (its offset from the centre, capped), so they don't pile up
		AIFloat3 offset = unit->GetPos(frame) - view.centre;
		offset.y = 0.f;
		const float len = offset.Length2D();
		if (len > FALLBACK_SPREAD) {
			offset *= FALLBACK_SPREAD / len;
		}
		AIFloat3 p = fallbackGoal + offset;
		CTerrainManager::CorrectPosition(p);
		if (!terrainMgr->CanMoveToPos(unit->GetArea(), p)) {
			p = fallbackGoal;
		}
		if (path->posPath.empty()) {
			// No way found: a straight move, sent again at the next resend
			unit->GetTravelAct()->StateWait();
			MoveUnitTo(unit, p, frame);
			continue;
		}
		// The type's path, joined at its nearest step (ITravelAction::AdvancePathIterator), ending at its own place
		std::shared_ptr<PathInfo> own = std::make_shared<PathInfo>(*path);
		own->posPath.back() = p;
		fallbackSent.insert(unit);
		unit->GetTravelAct()->SetPath(own, NO_SPEED_LIMIT);  // each at its own pace
		unit->GetTravelAct()->StateActivate();
	}
}

bool CClusterAttackTask::CanGoAfter(const CCircuitDef* cdef, const CCircuitDef* edef)
{
	if (edef == nullptr) {
		return true;
	}
	const int ecat = edef->GetCategory();
	return ((cdef->GetTargetCategory() & ecat) != 0) && ((cdef->GetNoChaseCategory() & ecat) == 0)
		&& !(edef->IsAbleToFly() && !cdef->HasAntiAir()) && !(cdef->IsAttrAntiStat() && edef->IsMobile());
}

CEnemyInfo* CClusterAttackTask::PickTarget(int frame)
{
	CCircuitAI* circuit = manager->GetCircuit();
	CMilitaryManager* militaryMgr = GetMilitaryMgr();
	CMap* map = circuit->GetMap();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	const AIFloat3& centre = utils::is_valid(view.centre) ? view.centre : leader->GetPos(frame);
	// Its fighters: not unarmed or anti-air only units (the planner's escorts), whose weapons don't make the group's
	// target
	static std::vector<SPickFighter> fighters;  // NOTE: micro-opt
	fighters.clear();
	float total = 0.f;
	for (CCircuitUnit* unit : units) {
		const CCircuitDef* cdef = unit->GetCircuitDef();
		if (IsArmedUnit(cdef) && !IsAntiAirOnly(cdef)) {
			fighters.push_back({unit, cdef->GetPower() + 1e-3f, unit->GetPos(frame)});
			total += fighters.back().power;
		}
	}
	const float groundRange = GetGroundFireRange();  // the runner rule's "outranges us"
	const float contactCap = GetContactCap();
	const float siegeBonus = militaryMgr->GetAttackCells().siegeBonus;
	// Reach by move type, worked out once per enemy (a cluster mixes a few move types)
	static std::vector<SReachCache> reachable;  // NOTE: micro-opt
	CEnemyInfo* best = nullptr;
	float bestScore = 0.f;
	for (ICoreUnit::Id id : view.reach) {
		CEnemyInfo* enemy = circuit->GetEnemyInfo(id);
		if ((enemy == nullptr) || enemy->IsHidden() || IsBanned(heldBans, id, frame)
			|| (view.fled.find(id) != view.fled.end()))
		{
			continue;
		}
		CCircuitDef* edef = enemy->GetCircuitDef();
		const AIFloat3& ePos = enemy->GetPos();
		const CCircuitDef::RangeType rt = CCircuitDef::GetRangeType(edef, ePos);
		// The attack group's target checks (FindTarget), per fighter: a type it may go after, at a height its weapons
		// reach (under water too), on ground its move type gets within range of (a cliff top, across water)
		const float elevation = map->GetElevationAt(ePos.x, ePos.z);
		const float height = ePos.y - elevation;
		// In contact (the attack group's IsInContact): within a fighter's range, or the enemy's own range reaches one
		// (an outranging skirmisher stepping back as it shoots us is fought, not let go as a runner)
		float eRange = 0.f;
		if ((edef == nullptr) || !IsGroundDangerDef(edef, false, eRange)) {
			eRange = 0.f;
		}
		const float eReach = std::min(eRange, contactCap) + DEFAULT_SLACK;
		reachable.clear();
		float hit = 0.f;
		float hitSpeed = 0.f;
		bool isContact = false;
		for (const SPickFighter& f : fighters) {
			const CCircuitDef* cdef = f.unit->GetCircuitDef();
			const float range = f.unit->GetFireRange(rt);
			if ((range <= 0.f) || (height > range) || !CanGoAfter(cdef, edef) || !IsYReachable(cdef, edef, elevation, ePos)
				|| !IsGroundReachable(terrainMgr, f.unit->GetArea(), ePos, range, reachable))
			{
				continue;
			}
			hit += f.power;
			hitSpeed += f.power * cdef->GetSpeed();
			isContact = isContact || (f.pos.SqDistance2D(ePos) <= SQUARE(std::max(range * PICK_CONTACT, eReach)));
		}
		// Most of the fighters can go after it: never a flier only an escort or one unit can shoot at
		if ((hit <= 0.f) || (hit < PICK_HIT_SHARE * total)) {
			continue;
		}
		// The attack group's runner rule: out of contact, an enemy moving away faster than the strength that would
		// chase it (or nearly as fast, and outranging us) is let go, so a raider or scout that pokes us and runs doesn't
		// draw the cluster after it. In contact it is shot at as it goes
		const float chaseSpeed = hitSpeed / hit;
		if (!isContact && IsRunningAway(enemy, centre, SQUARE(chaseSpeed * CHASE_SPEED_MOD / FRAMES_PER_SEC),
				SQUARE(chaseSpeed * OUTRANGE_CHASE_SPEED_MOD / FRAMES_PER_SEC), groundRange))
		{
			continue;
		}
		float value = (edef != nullptr) ? std::max(edef->GetCostM(), 10.f) : 50.f;
		if (enemy->GetThreat() > 0.f) {
			value *= 2.f;  // what fights back first
		}
		if (view.isRaidHeavy && (edef != nullptr) && militaryMgr->IsRaidPreferred(edef)) {
			value *= 2.f;  // the raid preferences (raid_target): their builders, their commander
		}
		// The attack group's ranking: the type's target_dist_mod (behaviour.json) counts unwanted types as farther, the
		// siege bonus (quota.attack_static_cells.siege_bonus) artillery as nearer
		float dist = centre.distance2D(ePos) * ((edef != nullptr) ? edef->GetTargetDistMod() : 1.f);
		if (IsSiegeTarget(enemy, frame)) {
			dist /= siegeBonus;
		}
		float score = value / (1.f + dist / PICK_DIST);
		if (enemy == target) {
			score *= PICK_STICK;
		}
		if (score > bestScore) {
			bestScore = score;
			best = enemy;
		}
	}
	return best;
}

bool CClusterAttackTask::IsYReachable(const CCircuitDef* cdef, CCircuitDef* edef, float elevation, const AIFloat3& ePos)
{
	// As FindTarget: under water only with anti-water weapons (a Duck on the sea bed), an unknown blip just below the
	// surface counts as reachable
	if (cdef->HasAntiWater()) {
		return true;
	}
	return (edef != nullptr) ? edef->IsYTargetable(elevation, ePos.y) : (ePos.y >= -SQUARE_SIZE * 5);
}

bool CClusterAttackTask::IsGroundReachable(CTerrainManager* terrainMgr, STerrainMapArea* area, const AIFloat3& ePos,
		float range, std::vector<SReachCache>& cache)
{
	if (area == nullptr) {
		return true;  // a flier
	}
	// Reach grows with range: a yes holds for longer ranges, a no for shorter ones (one engine-free look per move type
	// and range band, not per unit)
	auto it = std::find_if(cache.begin(), cache.end(), [area](const SReachCache& c) { return c.area == area; });
	if (it == cache.end()) {
		it = cache.insert(cache.end(), {area, std::numeric_limits<float>::max(), -1.f});
	}
	if (range >= it->yesRange) {
		return true;
	}
	if (range <= it->noRange) {
		return false;
	}
	const bool isOk = terrainMgr->CanMobileReachAt(area, ePos, range);
	if (isOk) {
		it->yesRange = range;
	} else {
		it->noRange = range;
	}
	return isOk;
}

void CClusterAttackTask::OnUnitIdle(CCircuitUnit* unit)
{
	ISquadTask::OnUnitIdle(unit);  // a coward goes to its retreat
	if (units.find(unit) != units.end()) {
		view.isUpdateDue = true;  // new orders at the next poll
	}
}

void CClusterAttackTask::OnUnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker)
{
	if (unit == comm) {
		OnCommDamaged(unit);  // the builder retreat
		return;
	}
	// May send it to its retreat: its loan ends. A member's first hit polls the cluster (CClusterPlanner::OnUnitDamaged)
	IFighterTask::OnUnitDamaged(unit, attacker);
}

void CClusterAttackTask::OnUnitDestroyed(CCircuitUnit* unit, CEnemyInfo* attacker)
{
	if (unit == comm) {
		EndComm(unit->IsMorphing() ? CommEnd::MORPH : CommEnd::DEATH);
	}
	ISquadTask::OnUnitDestroyed(unit, attacker);  // RemoveAssignee: its loan ends
}

} // namespace circuit
