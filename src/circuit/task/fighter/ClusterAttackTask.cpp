/*
 * ClusterAttackTask.cpp
 *
 *  Created on: Dec 17, 2026
 *      Author: Claude
 */

#include "task/fighter/ClusterAttackTask.h"
#include "task/fighter/ClusterRaidTask.h"
#include "module/ClusterPlanner.h"
#include "module/AttackBalance.h"
#include "module/MilitaryManager.h"
#include "module/Protect.h"
#include "map/ThreatMap.h"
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
const float FALLBACK_AT       = 200.f;  // the centre this near its fallback point: there (the planner's FALLBACK_ARRIVE)
const int   MOVE_RETRY        = FRAMES_PER_SEC * 2;  // a move type with no path (pending or none found) asks again
const int   MOVE_REPLAN       = FRAMES_PER_SEC * 2;  // a move's paths are planned anew this often (the threat moved)
const float OFF_PATH_DIST     = 300.f;  // a unit this far from its type's path asks for its own (it heads the next ask)
const float PICK_COMM_ATTACKER = 3.f;   // quota.protect: an enemy that hit our commander lately ranks this x nearer
const float APPROACH_FAR      = 300.f;  // a member farther than its range + this from the target walks a route in
const float APPROACH_NEAR     = 150.f;  // ... till within its range + this: then its firing spot
const float APPROACH_NEW_GOAL = 128.f;  // an approach goal this far from the last one: a new route
const int   CELL_REPLAN       = FRAMES_PER_SEC * 2;  // a cell target's firing cell is worked out again this often
const float PICK_STICK        = 1.25f;  // the current target's score counts this much more (no flicker)
const float PICK_DIST         = 400.f;  // a target's score halves at this distance from the centre
const float PICK_HIT_SHARE    = 0.5f;   // a target: one the units holding this share of the strength can go after
const float PICK_CONTACT      = 1.25f;  // x a fighter's range: an enemy this near one is in contact (runners are shot)
const size_t PICK_WINDOWS     = 32;     // quota.attack_window: only the best this many targets are judged (FindTarget's cap)
const float PICK_KEEP         = 1.25f;  // x that for the current target (no flip at the edge)
}  // namespace

/*
 * CCluster (task/fighter/Cluster.h)
 */

const char* CCluster::VerdictName(Verdict v)
{
	static const char* names[] = {"HOLD", "FIGHT", "FALL BACK"};
	return names[static_cast<size_t>(v)];
}

CCluster::CCluster(int id, int frame)
{
	view.id = id;
	view.formFrame = frame;
}

void CCluster::SetTask(CClusterAttackTask* t)
{
	task = t;
	attack = t;
	raid = nullptr;
}

void CCluster::SetTask(CClusterRaidTask* t)
{
	task = t;
	attack = nullptr;
	raid = t;
}

/*
 * CClusterAttackTask
 */

CClusterAttackTask::CClusterAttackTask(ITaskManager* mgr, const std::shared_ptr<CCluster>& cluster)
		: CAttackTask(mgr, 0.f, 1.f)
		, cluster(cluster)
		, view(cluster->GetView())
{
	fightType = FightType::CLUSTER;  // never among attack groups (merges, reinforcing, the floor, the balance)
	behaviourType = FightType::CLUSTER;  // its own thr_mod.distance curve and flee_reach entry, not the attack group's
	cluster->SetTask(this);  // holds the cluster's units from now on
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
	move.sent.erase(unit);
	approachers.erase(unit);
	approachFailed.erase(unit);
	if (isComm) {
		HandCommBack(unit, (reason != CommEnd::NONE) ? reason : CommEnd::TAKEN);
	}
	GetMilitaryMgr()->GetClusterPlanner()->OnClusterLeave(cluster.get(), unit);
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
	// A unit whose orders were dropped ("plant": unplanted, every move it got while planted was dropped) or that asked
	// for new ones: its move is sent again (Attack orders it anew by itself: its target was cleared)
	for (CCircuitUnit* unit : units) {
		if (unit->IsForceUpdate(frame)) {
			move.sent.erase(unit);
		}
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

void CClusterAttackTask::Fight(int frame, bool isHold)
{
	state = State::ENGAGE;
	if (move.kind == Move::FALL_BACK) {
		EndMove();  // units on its paths get their firing spots below
	}
	CEnemyInfo* enemy = PickTarget(frame, isHold);
	if (enemy == nullptr) {
		// Nothing in reach it can hit, or every target is held (no safe spot on it, or stalled): its units keep their
		// last orders (firing spots, holds, routes in) rather than walk into the enemies' centre
		SetTarget(nullptr);
		if (move.kind == Move::APPROACH) {
			EndMove();
		}
		return;
	}
	SetTarget(enemy);
	// Members far from the target: a route in first (IsOutOfReach while on it). Holding at its fall back point: none,
	// its target is one in contact
	if (!isHold) {
		UpdateApproach(frame);
	} else if (move.kind == Move::APPROACH) {
		EndMove();
	}
	// The attack group's fight: firing spots (joint), melee spots and spread, kiting, escorts, scoots. Every unit the
	// ratio counted comes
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

bool CClusterAttackTask::IsInFleeDanger(int frame, float fleeShare, bool isDiscount)
{
	if (leader == nullptr) {
		return false;
	}
	if (!isDiscount) {
		return IsInDanger(frame, fleeShare);  // as its own check, fresher
	}
	// Its own checks' results (endangered, the path ahead: UpdateApproach, PullBackEndangered) stay without the discount
	const std::vector<CCircuitUnit*> ownEndangered = endangered;
	const bool isOwnPathAheadUnsafe = isPathAheadUnsafe;
	isFleeExclOn = true;
	const bool isDanger = IsInDanger(frame, fleeShare);
	isFleeExclOn = false;
	endangered = ownEndangered;
	isPathAheadUnsafe = isOwnPathAheadUnsafe;
	return isDanger;
}

void CClusterAttackTask::FallBack(int frame)
{
	const AIFloat3& goal = view.fallbackPos;
	// At its point with nowhere further to go (the planner picks the next one once it's there; this is still it: the
	// haven, or nothing farther from the enemy): it fights from here rather than stand idle under fire. Nowhere at all:
	// the same
	if (!utils::is_valid(goal)
		|| (utils::is_valid(view.centre) && (view.centre.SqDistance2D(goal) <= SQUARE(FALLBACK_AT))))
	{
		Fight(frame, true);  // only what is in contact: no walk back into the fight it left
		return;
	}
	state = State::DISENGAGE;
	SetTarget(nullptr);
	// The attack group's escape route (threat as cost, no cap: the least-threat way out, never straight through the
	// enemy). As its escape, a unit keeps its current orders until its path comes back
	// Planned anew every MOVE_REPLAN, as the attack group's escape (the threat moves while we run)
	SetMove(Move::FALL_BACK, goal, FALLBACK_NEW_GOAL, IsReplanDue(Move::FALL_BACK, frame));
	SendMove(AttackRoute::FLEE, nullptr, frame);
}

void CClusterAttackTask::UpdateApproach(int frame)
{
	const AIFloat3& tPos = target->GetPos();
	const bool isNewTarget = (approachTargetId != target->GetId());
	if (isNewTarget) {
		approachTargetId = target->GetId();
		approachFailed.clear();
	}
	// Pulled back from danger at the last check (PullBackEndangered): its firing spot (threat-scored) from now on, not
	// a route back into what it was pulled from
	for (CCircuitUnit* unit : endangered) {
		if (units.find(unit) == units.end()) {
			continue;  // left since (the list is the last check's)
		}
		if (approachers.erase(unit) > 0) {
			move.sent.erase(unit);
		}
		approachFailed.insert(unit);
	}
	// Near now (its range + APPROACH_NEAR), or its route ended short of that: its firing spot (Attack)
	for (auto it = approachers.begin(); it != approachers.end();) {
		CCircuitUnit* unit = *it;
		const bool isNear = unit->GetPos(frame).SqDistance2D(tPos) <= SQUARE(GetFireRange(unit) + APPROACH_NEAR);
		const bool isStopped = (move.kind == Move::APPROACH) && (move.sent.find(unit) != move.sent.end())
				&& !unit->GetTravelAct()->IsActive();
		if (isNear || isStopped) {
			if (isStopped && !isNear) {
				approachFailed.insert(unit);
			}
			move.sent.erase(unit);
			it = approachers.erase(it);
		} else {
			++it;
		}
	}
	// Far from it: a route in rather than a straight walk across the fight. Not escorts (they keep to their discs)
	for (CCircuitUnit* unit : units) {
		if ((unit->Blocker() != nullptr) || (approachers.find(unit) != approachers.end())
			|| (approachFailed.find(unit) != approachFailed.end()) || IsEscortUnit(unit) || IsScooting(unit))
		{
			continue;
		}
		const float range = GetFireRange(unit);
		if ((range > 0.f) && (unit->GetPos(frame).SqDistance2D(tPos) > SQUARE(range + APPROACH_FAR))) {
			approachers.insert(unit);  // not one that can't shoot it (anti-air only): Attack places it as before
		}
	}
	if (approachers.empty()) {
		if (move.kind == Move::APPROACH) {
			EndMove();
		}
		return;
	}
	// Planned anew every MOVE_REPLAN (the attack group re-plans a route whose way ahead turned unsafe)
	SetMove(Move::APPROACH, GetApproachGoal(frame), APPROACH_NEW_GOAL,
			isNewTarget || IsReplanDue(Move::APPROACH, frame));
	SendMove(AttackRoute::TARGET, &approachers, frame);
}

AIFloat3 CClusterAttackTask::GetApproachGoal(int frame)
{
	AIFloat3 anchor;
	int epoch;
	if (!GetCellAnchor(target, frame, anchor, epoch)) {
		return target->GetPos();
	}
	if ((cellTargetId == target->GetId()) && (cellEpoch == epoch) && (frame < cellFrame + CELL_REPLAN)) {
		return approachCell;
	}
	cellTargetId = target->GetId();
	cellEpoch = epoch;
	cellFrame = frame;
	approachCell = anchor;
	// The attack group's firing cells (FillFiringCells): reachable points in range that see the target, below the threat
	// allowance at our strength. The ratio already took the fight, so with none safe the route goes to the target itself
	static std::vector<SFiringCell> cells;  // NOTE: micro-opt
	bool isNoLof;
	if (FillFiringCells(target, anchor, GetPickStrength(frame), 0.f, target->GetCircuitDef()->IsMobile(), cells, isNoLof)) {
		const AIFloat3& centre = utils::is_valid(view.centre) ? view.centre : leader->GetPos(frame);
		float minSqDist = std::numeric_limits<float>::max();
		for (const SFiringCell& cell : cells) {
			const float sqDist = cell.pos.SqDistance2D(centre);
			if (sqDist < minSqDist) {
				minSqDist = sqDist;
				approachCell = cell.pos;
			}
		}
	}
	return approachCell;
}

bool CClusterAttackTask::SetMove(Move kind, const AIFloat3& goal, float newGoalDist, bool isForce)
{
	if (!isForce && (move.kind == kind) && (move.goal.SqDistance2D(goal) <= SQUARE(newGoalDist))) {
		return false;
	}
	if (kind != Move::APPROACH) {
		approachers.clear();
	}
	move.kind = kind;
	move.goal = goal;
	move.startFrame = manager->GetCircuit()->GetLastFrame();
	++move.epoch;
	move.sent.clear();
	move.retryFrame.clear();
	return true;
}

bool CClusterAttackTask::IsReplanDue(Move kind, int frame) const
{
	return (move.kind == kind) && (frame >= move.startFrame + MOVE_REPLAN);
}

void CClusterAttackTask::SendMove(AttackRoute route, const std::set<CCircuitUnit*>* only, int frame)
{
	// Each move type's unit nearest the centre asks for the type, unless its type waits on a path or found none lately
	const AIFloat3& centre = utils::is_valid(view.centre) ? view.centre : leader->GetPos(frame);
	std::map<STerrainMapMobileType::Id, CCircuitUnit*> heads;
	for (CCircuitUnit* unit : units) {
		if ((unit->Blocker() != nullptr) || (move.sent.find(unit) != move.sent.end())
			|| ((only != nullptr) && (only->find(unit) == only->end())))
		{
			continue;
		}
		const STerrainMapMobileType::Id mobileId = unit->GetCircuitDef()->GetMobileId();
		auto it = move.retryFrame.find(mobileId);
		if ((it != move.retryFrame.end()) && (frame < it->second)) {
			continue;
		}
		CCircuitUnit*& head = heads[mobileId];
		if ((head == nullptr) || (unit->GetPos(frame).SqDistance2D(centre) < head->GetPos(frame).SqDistance2D(centre))) {
			head = unit;
		}
	}
	CCircuitAI* circuit = manager->GetCircuit();
	CPathFinder* pathfinder = circuit->GetPathfinder();
	const Move kind = move.kind;
	const int epoch = move.epoch;
	for (const auto& kv : heads) {
		CCircuitUnit* head = kv.second;
		const STerrainMapMobileType::Id mobileId = kv.first;
		std::shared_ptr<IPathQuery> query = pathfinder->CreatePathSingleQuery(
				head, circuit->GetThreatMap(), frame, head->GetPos(frame), move.goal, pathfinder->GetSquareSize());
		SetRouteThreat(query.get(), route);  // the attack group's weights for that route
		pathQueries[head] = query;  // a newer query for the head drops this one (IsQueryAlive)
		query->HoldTask(this);
		pathfinder->RunQuery(query, [this, kind, epoch, mobileId](const IPathQuery* query) {
			if (this->IsQueryAlive(query)) {
				this->ApplyMove(kind, epoch, mobileId, static_cast<const CQueryPathSingle*>(query));
			}
		});
		move.retryFrame[mobileId] = frame + MOVE_RETRY;  // asked again if the path never comes back (its head left)
	}
}

void CClusterAttackTask::ApplyMove(Move kind, int epoch, STerrainMapMobileType::Id mobileId, const CQueryPathSingle* query)
{
	if ((move.kind != kind) || (move.epoch != epoch)) {
		return;  // another move since
	}
	CCircuitAI* circuit = manager->GetCircuit();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	const int frame = circuit->GetLastFrame();
	const std::shared_ptr<PathInfo>& path = query->GetPathInfo();
	const bool isPath = !path->posPath.empty();
	// A path: the type's newcomers ask at once. None: again in a while (straight moves meanwhile)
	move.retryFrame[mobileId] = isPath ? frame : frame + MOVE_RETRY;
	const AIFloat3& centre = utils::is_valid(view.centre) ? view.centre : leader->GetPos(frame);
	for (CCircuitUnit* unit : units) {
		if ((unit->Blocker() != nullptr) || (unit->GetCircuitDef()->GetMobileId() != mobileId)
			|| (move.sent.find(unit) != move.sent.end())
			|| ((kind == Move::APPROACH) && (approachers.find(unit) == approachers.end())))
		{
			continue;
		}
		if (!isPath && (kind == Move::APPROACH)) {
			approachers.erase(unit);  // no route in: straight to its firing spot (Attack)
			approachFailed.insert(unit);
			continue;
		}
		// Far off this path (the head's, from near the centre): walking straight to join it could cross the danger it
		// goes round. It keeps its orders, and heads its type's next ask (SendMove, at once: retryFrame), its own path
		if (isPath && (unit != query->GetUnit()) && !IsNearPath(unit->GetPos(frame), path->posPath)) {
			view.isUpdateDue = true;  // its own ask at the next poll (0.2 s), not the next round of updates
			continue;  // (its head always takes it: a path that starts off it, say from the nearest open cell)
		}
		// Each unit to its own place round the goal (its offset from the centre, capped), so they don't pile up
		AIFloat3 offset = unit->GetPos(frame) - centre;
		offset.y = 0.f;
		const float len = offset.Length2D();
		if (len > FALLBACK_SPREAD) {
			offset *= FALLBACK_SPREAD / len;
		}
		AIFloat3 p = move.goal + offset;
		CTerrainManager::CorrectPosition(p);
		if (!terrainMgr->CanMoveToPos(unit->GetArea(), p)) {
			p = move.goal;
		}
		if (!isPath) {
			unit->GetTravelAct()->StateWait();
			MoveUnitTo(unit, p, frame);
			continue;
		}
		// The type's path, joined at its nearest step (ITravelAction::AdvancePathIterator), ending at its own place
		std::shared_ptr<PathInfo> own = std::make_shared<PathInfo>(*path);
		own->posPath.back() = p;
		move.sent.insert(unit);
		unit->GetTravelAct()->SetPath(own, NO_SPEED_LIMIT);  // each at its own pace
		unit->GetTravelAct()->StateActivate();
	}
}

bool CClusterAttackTask::IsNearPath(const AIFloat3& pos, const std::vector<AIFloat3>& path)
{
	for (const AIFloat3& p : path) {
		if (pos.SqDistance2D(p) <= SQUARE(OFF_PATH_DIST)) {
			return true;
		}
	}
	return false;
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

CEnemyInfo* CClusterAttackTask::PickTarget(int frame, bool isContactOnly)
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
	const CProtect* protect = militaryMgr->GetProtect();
	static std::vector<SPickTarget> found;  // the best kind so far (in contact, or none is), NOTE: micro-opt
	found.clear();
	bool isFoundContact = false;
	for (ICoreUnit::Id id : view.reach) {
		CEnemyInfo* enemy = circuit->GetEnemyInfo(id);
		if ((enemy == nullptr) || enemy->IsHidden() || IsBanned(heldBans, id, frame)) {
			continue;
		}
		CCircuitDef* edef = enemy->GetCircuitDef();
		const AIFloat3& ePos = enemy->GetPos();
		const CCircuitDef::RangeType rt = CCircuitDef::GetRangeType(edef, ePos);
		// The attack group's target checks (FindTarget), per fighter: a type it may go after, at a height its weapons
		// reach (a flier, above the land or water under it), at a depth they reach (under water), on ground its move
		// type gets within range of (a cliff top, across water). The elevation is an engine call: only when needed
		const bool isFlier = (edef != nullptr) && edef->IsAbleToFly();
		const bool isUnder = (ePos.y < 0.f);
		const float elevation = (isFlier || isUnder) ? map->GetElevationAt(ePos.x, ePos.z) : 0.f;
		const float height = isFlier ? ePos.y - std::max(elevation, 0.f) : 0.f;
		// In contact (the attack group's IsInContact): within a fighter's range, or the enemy's own range reaches one
		// (an outranging skirmisher stepping back as it shoots us is fought, not let go as a runner)
		float eRange = 0.f;
		if ((edef == nullptr) || !IsGroundDangerDef(edef, false, eRange)) {
			eRange = 0.f;
		}
		const float eReach = std::min(eRange, contactCap) + DEFAULT_SLACK;
		const float keep = (enemy == target) ? PICK_KEEP : 1.f;
		float hit = 0.f;
		float hitSpeed = 0.f;
		float hitNoChase = 0.f;  // the "no_chase" units' part of hit
		bool isContact = false;
		for (const SPickFighter& f : fighters) {
			const CCircuitDef* cdef = f.unit->GetCircuitDef();
			const float range = f.unit->GetFireRange(rt);
			if ((range <= 0.f) || (height > range) || !CanGoAfter(cdef, edef)
				|| (isUnder && !IsYReachable(cdef, edef, elevation, ePos))
				|| !terrainMgr->CanMobileReachAt(f.unit->GetArea(), ePos, range))  // cached per move type
			{
				continue;
			}
			hit += f.power;
			hitSpeed += f.power * cdef->GetSpeed();
			hitNoChase += cdef->IsAttrNoChase() ? f.power : 0.f;
			// The current target stays in contact out to PICK_KEEP x (the attack group's TARGET_KEEP): an enemy at the
			// edge doesn't flip the pick by turns
			isContact = isContact
					|| (f.pos.SqDistance2D(ePos) <= SQUARE(std::max(range * PICK_CONTACT, eReach) * keep));
		}
		// Most of the fighters can go after it: never a flier only an escort or one unit can shoot at
		if ((hit <= 0.f) || (hit < PICK_HIT_SHARE * total)) {
			continue;
		}
		// What its members fled from lately (the flee memory): passed on while out of contact, so the cluster doesn't
		// turn straight back into it. In contact it is fought: it followed us to the fall back point (or into the fight
		// the cluster re-formed for), and a cluster that let it go would stand there and be shot
		if (!isContact && (view.fled.find(id) != view.fled.end())) {
			continue;
		}
		// The attack group's runner rule: out of contact, an enemy moving away faster than the strength that would
		// chase it (or nearly as fast, and outranging us) is let go, so a raider or scout that pokes us and runs doesn't
		// draw the cluster after it. In contact it is shot at as it goes
		const float chaseSpeed = hitSpeed / hit;
		if (!isContact && IsRunningAway(enemy, centre, SQUARE(chaseSpeed * CHASE_SPEED_MOD / FRAMES_PER_SEC),
				SQUARE(chaseSpeed * OUTRANGE_CHASE_SPEED_MOD / FRAMES_PER_SEC), groundRange,
				hitNoChase * 2.f > hit))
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
		if (protect->IsRecentAttacker(id, frame)) {
			dist /= PICK_COMM_ATTACKER;  // quota.protect: the commander's attackers first, as a committed attack group
		}
		// The attack group's rule while engaged: enemies in contact come first, so the cluster finishes the fight it is
		// in before it walks off to another target (the current one too, once out of contact)
		if (isContact && !isFoundContact) {
			found.clear();
			isFoundContact = true;
		}
		if (isContact == isFoundContact) {
			found.push_back({enemy, value, dist, chaseSpeed});
		}
	}
	if (found.empty() || (isContactOnly && !isFoundContact)) {
		return nullptr;
	}
	static std::vector<float> pushes;  // NOTE: micro-opt
	pushes.clear();
	if (!isFoundContact) {
		GetWindowPushes(found, frame, pushes);
	}
	CEnemyInfo* best = nullptr;
	float bestScore = 0.f;
	for (size_t i = 0; i < found.size(); ++i) {
		const float score = GetScore(found[i], found[i].enemy == target, pushes.empty() ? 1.f : pushes[i]);
		if ((best == nullptr) || (score > bestScore)) {
			bestScore = score;
			best = found[i].enemy;
		}
	}
	return best;
}

float CClusterAttackTask::GetScore(const SPickTarget& t, bool isTarget, float push)
{
	return t.value / (1.f + t.dist * push / PICK_DIST) * (isTarget ? PICK_STICK : 1.f);
}

void CClusterAttackTask::GetWindowPushes(std::vector<SPickTarget>& found, int frame, std::vector<float>& outPushes)
{
	CMilitaryManager* militaryMgr = GetMilitaryMgr();
	const CArrivalMap::SWindowConfig& cfg = militaryMgr->GetWindowCfg();
	const CArrivalMap* map = (cfg.isOn && IsBalanceOn() && (found.size() > 1)) ? GetArrivalMap() : nullptr;
	if (map == nullptr) {
		return;
	}
	// The cluster has no route map on the arrival map, but its targets are a few seconds off: its own arrival is timed
	// on the straight line, from its centre, at the speed of the units that go after the target
	const AIFloat3& centre = utils::is_valid(view.centre) ? view.centre : leader->GetPos(frame);
	CArrivalMap::SOwn own;
	militaryMgr->GetClusterPlanner()->FillOwn(units, *map, own);
	CAttackBalance* balance = GetBalance();
	const CThreatMap* threatMap = manager->GetCircuit()->GetThreatMap();
	// The best first. Those by our base core get no push and aren't judged, as in FindTarget; past the cap: no window
	std::stable_sort(found.begin(), found.end(), [this](const SPickTarget& a, const SPickTarget& b) {
		return GetScore(a, a.enemy == target, 1.f) > GetScore(b, b.enemy == target, 1.f);
	});
	std::vector<size_t> judged;
	std::vector<float> windows;
	CAttackBalance::SWindowPick pick;
	float least = cfg.fullSec, most = 0.f;
	for (size_t i = 0; i < found.size(); ++i) {
		const SPickTarget& t = found[i];
		if (IsInBaseCore(t.enemy->GetPos())) {
			continue;
		}
		judged.push_back(i);
		if (judged.size() > PICK_WINDOWS) {
			windows.push_back(0.f);
			continue;
		}
		const AIFloat3 F = GetFirePos(t.enemy->GetPos(), frame);
		CAttackBalance::SForce force;
		GetForceAt(F, force);  // the turrets and aircraft that reach F, and our own force
		const CArrivalMap::SWindow w = map->GetWindowAt(F, threatMap->IsWaterAt(F), centre.distance2D(F) / std::max(t.speed, 1.f), force.own,
				force.statics + force.air, force.cover,
				balance->GetLine((t.enemy == target) ? CAttackBalance::Line::KEEP : CAttackBalance::Line::PICK), own);
		windows.push_back(w.window);
		++pick.judged;
		pick.none += (w.window <= 0.f) ? 1 : 0;
		pick.shorts += ((w.window > 0.f) && (w.window < cfg.fullSec)) ? 1 : 0;
		least = std::min(least, w.window);
		most = std::max(most, std::min(w.window, cfg.fullSec));
	}
	if (judged.empty()) {
		return;
	}
	std::vector<float> pushes;
	arrival::SetPushes(windows, cfg.fullSec, cfg.weight, pushes);
	outPushes.assign(found.size(), 1.f);
	for (size_t k = 0; k < judged.size(); ++k) {
		outPushes[judged[k]] = pushes[k];
	}
	size_t after = 0;
	for (size_t i = 1; i < found.size(); ++i) {
		if (GetScore(found[i], found[i].enemy == target, outPushes[i])
			> GetScore(found[after], found[after].enemy == target, outPushes[after]))
		{
			after = i;
		}
	}
	pick.isAlike = most - least < 1.f;
	pick.isChanged = after != 0;
	auto windowOf = [&judged, &windows](size_t i) {
		const auto it = std::find(judged.begin(), judged.end(), i);
		return (it != judged.end()) ? windows[it - judged.begin()] : -1.f;
	};
	pick.before = windowOf(0);
	pick.after = windowOf(after);
	balance->NoteWindowPick(pick, CAttackBalance::WindowUser::CLUSTER);
	if (cfg.isLogOnly) {
		outPushes.clear();
	}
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

void CClusterAttackTask::OnUnitIdle(CCircuitUnit* unit)
{
	ISquadTask::OnUnitIdle(unit);  // a coward goes to its retreat
	if (units.find(unit) != units.end()) {
		view.isUpdateDue = true;  // new orders at the next poll
		if (view.verdict == Verdict::FALL_BACK) {
			GetMilitaryMgr()->GetClusterPlanner()->OnFallBackIdle(unit);  // idle in a fall back: back to its squad
		}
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
