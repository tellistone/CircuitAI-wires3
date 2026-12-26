/*
 * RaidTask.cpp
 *
 *  Created on: Jan 6, 2016
 *      Author: rlcevg
 */

#include "task/fighter/RaidTask.h"
#include "task/fighter/FleeReach.h"
#include "task/fighter/FleeMath.h"
#include "task/fighter/ScoutTask.h"
#include "task/TaskManager.h"
#include "map/InfluenceMap.h"
#include "map/ThreatMap.h"
#include "map/MapManager.h"
#include "module/FactoryManager.h"
#include "module/MilitaryManager.h"
#include "module/Protect.h"
#include "module/RaidDefence.h"
#include "module/SetPiece.h"
#include "setup/SetupManager.h"
#include "terrain/ChokeMap.h"
#include "terrain/TerrainManager.h"
#include "terrain/path/PathFinder.h"
#include "terrain/path/QueryPathSingle.h"
#include "terrain/path/QueryPathMulti.h"
#include "unit/action/MoveAction.h"
#include "unit/action/FightAction.h"
#include "unit/enemy/EnemyUnit.h"
#include "unit/CircuitUnit.h"
#include "CircuitAI.h"
#include "util/Utils.h"

#include "spring/SpringMap.h"

#include <algorithm>

#include "AISCommands.h"

// quota.raid_rally joiners
#define CHASE_TRAVEL_SEC	30.f  // chase a bigger group only within this many seconds of straight travel...
#define CHASE_KEEP_SEC	36.f  // ...and keep chasing it out to this (no flip-flop at the edge)
#define CHASE_PATH_RANGE	300.f  // the chase route ends this near the group's leader (merging needs 1000)
#define CHASE_ROUTE_FRAMES	(FRAMES_PER_SEC * 6)  // a chase route is kept this long...
#define CHASE_ROUTE_SLACK	0.1f  // ...while the chased leader moved less than this share of the way...
#define CHASE_ROUTE_SLACK_MIN	200.f  // ...or than this many elmos (near the end 10% is a few elmos)
#define CHASE_FAILS	3  // empty chase routes in a row before...
#define CHASE_RETRY_FRAMES	(FRAMES_PER_SEC * 15)  // ...raiding normally for this long
#define CHASE_NEAR_MOVE	100.f  // beside the chased group: the Fight order is re-sent once its leader moved this far...
#define CHASE_NEAR_FRAMES	(FRAMES_PER_SEC * 3)  // ...or this long after the last one

namespace circuit {

using namespace springai;

// Waiting at a spot (WaitAt)
static constexpr float PARK_RADIUS = 300.f;  // the leader this near the spot: wait there
static constexpr int PARK_ORDER_FRAMES = FRAMES_PER_SEC * 10;  // wait orders sent again at least this often
static constexpr int ROAM_KEEP_FRAMES = FRAMES_PER_SEC * 3;  // a roam route walked safely is kept this long

CRaidTask::CRaidTask(ITaskManager* mgr, float maxPower, float powerMod)
		: CRaidTask(mgr, FightType::RAID, maxPower, powerMod)
{
}

CRaidTask::CRaidTask(ITaskManager* mgr, FightType type, float maxPower, float powerMod)
		: ISquadTask(mgr, type, powerMod)
		, chaseTask(nullptr)
		, chaseFails(0)
		, chaseRetryFrame(-FRAMES_PER_SEC * 60)
		, isChaseSkip(false)
		, chaseRouteFrame(-FRAMES_PER_SEC * 60)
		, chaseGoal(-RgtVector)
		, isChaseDest(false)
		, nearFightFrame(-FRAMES_PER_SEC * 60)
		, nearFightPos(-RgtVector)
		, isParked(false)
		, parkPos(-RgtVector)
		, parkFrame(-FRAMES_PER_SEC * 60)
		, parkCount(0)
		, maxPower(maxPower)
		, fleeFrame(0)
		, fleePathFrame(0)
		, fleeQueryId(-1)
		, fleeDest(-RgtVector)
		, isFightPending(false)
		, isContestedRoute(false)
		, contestedFailFrame(-FRAMES_PER_SEC * 60)
		, isContestedDest(false)
		, raidSpot(-RgtVector)
		, raidSpotPos(-RgtVector)
		, raidSpotFailFrame(-FRAMES_PER_SEC * 60)
		, roamPathFrame(-FRAMES_PER_SEC * 60)
		, roamGoal(-RgtVector)
		, engageFrame(-FRAMES_PER_SEC * 60)
{
	isRaidView = true;  // CThreatMap raid layers
	isNewcomerOn = true;  // newcomers never make the group stop for them (ISquadTask::IsNewcomer)
	CCircuitAI* circuit = manager->GetCircuit();
	float x = rand() % circuit->GetTerrainManager()->GetTerrainWidth();
	float z = rand() % circuit->GetTerrainManager()->GetTerrainHeight();
	position = AIFloat3(x, circuit->GetMap()->GetElevationAt(x, z), z);
}

CRaidTask::~CRaidTask()
{
}

CMilitaryManager* CRaidTask::GetMilitaryMgr() const
{
	return static_cast<CMilitaryManager*>(manager);
}

bool CRaidTask::CanAssignTo(CCircuitUnit* unit) const
{
	// Distance first: during a raid rally every group checks every other one every 2 updates, and most are far
	const int frame = manager->GetCircuit()->GetLastFrame();
	if (leader->GetPos(frame).SqDistance2D(unit->GetPos(frame)) > SQUARE(1000.f)) {
		return false;
	}
	CCircuitDef* udef = unit->GetCircuitDef();
	if (!udef->IsRoleRaider()) {
		return false;
	}
	// Our type only; during a raid rally (quota.raid_rally) any raider that moves like us. A group of our type that
	// is mixed since a rally must still have all its speeds within the ratio of ours
	if ((udef != leader->GetCircuitDef())
		? ((GetMilitaryMgr()->GetRaidRallyHost() == nullptr) || !IsRallyCompatible(unit))
		: !IsSpeedSpreadOk(unit))
	{
		return false;
	}
	return HasRoom();
}

bool CRaidTask::IsRallyCompatible(CCircuitUnit* unit) const
{
	const CCircuitDef* udef = unit->GetCircuitDef();
	const float speedRatio = GetMilitaryMgr()->GetAttackMerge().speedRatio;  // quota.attack_merge.speed_ratio
	if (!udef->IsRoleRaider() || udef->IsAbleToFly() || !IsMoveCompatible(unit, speedRatio)) {
		return false;
	}
	return IsSpeedSpreadOk(unit);
}

bool CRaidTask::IsSpeedSpreadOk(CCircuitUnit* unit) const
{
	// Leading a raid group: all its units' speeds and ours within the ratio, not only the leaders' (merges in a chain
	// would otherwise widen the spread a step at a time). Groups of one type always pass
	const CCircuitDef* udef = unit->GetCircuitDef();
	const float speedRatio = GetMilitaryMgr()->GetAttackMerge().speedRatio;  // quota.attack_merge.speed_ratio
	float slowest = udef->GetSpeed();
	float fastest = slowest;
	IUnitTask* task = unit->GetTask();
	if ((task != nullptr) && (task->GetType() == IUnitTask::Type::FIGHTER)
		&& (static_cast<IFighterTask*>(task)->GetFightType() == fightType))  // a group of our kind
	{
		const CRaidTask* group = static_cast<const CRaidTask*>(task);
		if (group->GetLeader() == unit) {
			slowest = group->lowestSpeed;
			fastest = group->highestSpeed;
		}
	}
	return std::max(fastest, highestSpeed) <= std::min(slowest, lowestSpeed) * speedRatio;
}

bool CRaidTask::HasRoom() const
{
	if (attackPower <= maxPower) {
		return true;
	}
	// A raid rally lets the group grow until its strength reaches the rally's goal, the measure the rally ends on
	const float goal = GetMilitaryMgr()->GetRaidRallyGoal();  // 0 without a rally
	return GetRallyStrength() * GetCountPowerMod() < goal;
}

bool CRaidTask::IsInRally() const
{
	const CMilitaryManager* militaryMgr = GetMilitaryMgr();
	const CRaidTask* host = militaryMgr->GetRaidRallyHost();
	return (host != nullptr) && ((host == this) || militaryMgr->IsRaidRallyJoiner(this));
}

ISquadTask* CRaidTask::GetRaidMergeTask()
{
	// GetMergeTask runs on updates where updCount % 32 == 1, which are among these
	if ((updCount % 2 == 1) && IsInRally()) {
		return CheckMergeTask();
	}
	return GetMergeTask();
}

bool CRaidTask::IsSafeMergeLine(const ISquadTask* host) const
{
	if (!IsInRally()) {
		return ISquadTask::IsSafeMergeLine(host);
	}
	const int frame = manager->GetCircuit()->GetLastFrame();
	const float safeThreat = GetSafeThreat();
	return IsLineSafe(leader->GetPos(frame), host->GetLeaderPos(frame), std::numeric_limits<float>::max(),
			[this, safeThreat](const AIFloat3& p, float) { return GetSafeThreatAt(p, safeThreat); });
}

float CRaidTask::GetPathThreatMod() const
{
	return IsCautious(manager->GetCircuit()->GetLastFrame()) ? 0.75f : 1.f;
}

void CRaidTask::AssignTo(CCircuitUnit* unit)
{
	ISquadTask::AssignTo(unit);
	CCircuitDef* cdef = unit->GetCircuitDef();
	highestRange = std::max(highestRange, cdef->GetLosRadius());
	highestRange = std::max(highestRange, cdef->GetJumpRange());

	int squareSize = manager->GetCircuit()->GetPathfinder()->GetSquareSize();
	ITravelAction* travelAction;
	if (cdef->IsAttrSiege()) {
		travelAction = new CFightAction(unit, squareSize);
	} else {
		travelAction = new CMoveAction(unit, squareSize);
	}
	unit->PushTravelAct(travelAction);
	travelAction->StateWait();
	unit->SetAllowedToJump(cdef->IsAbleToJump() && cdef->IsAttrJump());
}

void CRaidTask::RemoveAssignee(CCircuitUnit* unit)
{
	GetMilitaryMgr()->EndScoutStint(unit);  // left raiding (a merge moves units without this: the stint goes along)
	ISquadTask::RemoveAssignee(unit);
	if (leader == nullptr) {
		OnEmpty();  // ends, or waits dormant for units on loan to a cluster
	} else {
		highestRange = std::max(highestRange, leader->GetCircuitDef()->GetLosRadius());
		highestRange = std::max(highestRange, leader->GetCircuitDef()->GetJumpRange());
	}
}

void CRaidTask::Start(CCircuitUnit* unit)
{
	if ((State::REGROUP == state) || (State::ENGAGE == state)) {
		return;
	}
	if (isParked) {
		ParkUnit(unit, manager->GetCircuit()->GetLastFrame());  // the group waits: so does it, no old route
		return;
	}
	if (!pPath->posPath.empty()) {
		unit->GetTravelAct()->SetPath(pPath);
		unit->GetTravelAct()->StateActivate();
	}
}

void CRaidTask::Update()
{
	++updCount;
	if (leader == nullptr) {
		return;  // dormant (all units on loan to a cluster, quota.cluster): nothing to merge, flee or attack with
	}

	/*
	 * Merge tasks if possible
	 */
	ISquadTask* task = GetRaidMergeTask();
	if (task != nullptr) {
		task->Merge(this);
		units.clear();
		manager->AbortTask(this);
		return;
	}

	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();

	/*
	 * Escape: checked on every update (not just every decision), also while engaging or regrouping
	 */
	const float fleeShare = GetMilitaryMgr()->GetRaidFleeShare();
	const bool isInDanger = IsFleeDanger(frame, fleeShare);
	if (UpdateScoutStints(frame, isInDanger)) {
		return;
	}
	// Fleeing from a fight the pick still accepts: for a turret just seen, the flee grace (quota.raid_flee_grace)
	// re-spots first; if the group flees anyway, it passes on the target for HELD_SEC, or the next pick sends it
	// straight back
	const bool isMismatch = isInDanger && (frame >= fleeFrame) && IsFightOn(frame);
	const bool isGrace = IsInFleeGrace(frame, isMismatch, GetMilitaryMgr()->GetRaidFleeGrace(), fleeShare);
	if (isInDanger && !isGrace && !IsEscapeOff()) {
		const ICoreUnit::Id fledId = isMismatch ? target->GetId() : -1;  // Flee lets it go
		// quota.flee_reach.soft_flee: a lapse's escape may come back for it (at most twice in 30 s)
		const bool isSoft = isMismatch && IsSoftFlee()
				&& GetMilitaryMgr()->GetFleeReach()->IsReengageAllowed(*fleeState, fledId, frame);
		if (Flee(frame)) {
			if (isMismatch && !isSoft) {
				heldTargets[fledId] = frame + FRAMES_PER_SEC * HELD_SEC;
			}
			return;
		}
	}
	UpdateScoots(frame);  // reload_scoot: step out of reach right after a shot
	if (isFightPending) {
		SendPendingFight(frame);
	}
	if (isGrace) {
		if (frame == graceFrame) {
			attackFrame = frame - attackRepeat;  // orders again now: spots avoid the new danger
		}
		Attack(frame, true);
	}
	PullBackEndangered(frame, isGrace);  // in grace: those without a fresh spot
	if (isGrace || (frame < fleeFrame)) {
		return;  // fleeing: keep running along the escape path for a moment instead of turning straight back
	}

	/*
	 * Regroup if required
	 */
	bool wasRegroup = (State::REGROUP == state);
	bool mustRegroup = IsMustRegroup();
	if (leader == nullptr) {  // all units released as stuck: task aborted
		return;
	}
	if (utils::is_valid(raidSpot)) {
		// Still working our spot (on the way, regrouping or fighting there): other groups keep off it and its cluster
		// (quota.raider_spot.mex), even after claim_time
		GetMilitaryMgr()->HoldRaidSpot(leader, raidSpot);
	}
	if (State::REGROUP == state) {
		if (mustRegroup) {
			isParked = false;  // the regroup's orders replace the wait orders
			for (CCircuitUnit* unit : units) {
				HoldUnit(unit, groupPos, frame);
			}
		}
		return;
	}

	// Decide about once a second (was every 2nd update and at least 1s), sooner when the path ahead turned dangerous
	bool isExecute = (frame >= lastTouched + FRAMES_PER_SEC)
		|| (isPathAheadUnsafe && (frame >= lastTouched + FRAMES_PER_SEC / 2));
	if (!isExecute) {
		for (CCircuitUnit* unit : units) {
			isExecute |= unit->IsForceUpdate(frame);
		}
		if (!isExecute) {
			if (wasRegroup && !pPath->posPath.empty()) {
				ActivePath();
			}
			return;
		}
	}
	lastTouched = frame;

	// quota.set_piece: stepping back from an early contact, it fights nothing on the way: straight back to its point
	if (GetMilitaryMgr()->GetSetPiece()->IsSteppingBack(this)) {
		SetTarget(nullptr);
		state = State::ROAM;
		WaitAt(frame, GetWaitPos());
		return;
	}

	/*
	 * Update target
	 */
	const bool isTargetsFound = FindTarget();
	// Raid rally joiner: with no target in range (FindTarget picks only those) and no enemy at our base to defend,
	// head for the bigger group
	// quota.protect, quota.set_piece: not while committed to a central fight, or gathering for one
	if ((target == nullptr) && urgentPositions.empty() && !IsCommitted() && IsChaseAllowed()) {
		const CRaidTask* chase = UpdateChase(frame);
		if (chase != nullptr) {
			wasRouting = false;  // quota.raid_route_range: chasing, not routing to the goals it found
			state = State::ROAM;
			isParked = false;
			Chase(frame, chase);
			return;
		}
	}
	nearFightPos = -RgtVector;  // not staying beside a chased group: other orders follow

	state = State::ROAM;
	if (target != nullptr) {
		state = State::ENGAGE;
		engageFrame = frame;
		position = target->GetPos();
		if (leader->GetCircuitDef()->IsAbleToFly()) {
			if (target->GetUnit()->IsCloaked()) {
				for (CCircuitUnit* unit : units) {
					if (unit->Blocker() != nullptr) {
						continue;  // Do not interrupt current action
					}
					unit->GetTravelAct()->StateWait();

					const AIFloat3& pos = target->GetPos();
					TRY_UNIT(circuit, unit,
						unit->CmdAttackGround(pos, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, frame + FRAMES_PER_SEC * 60);
					)
				}
			} else {
				for (CCircuitUnit* unit : units) {
					if (unit->Blocker() != nullptr) {
						continue;  // Do not interrupt current action
					}
					unit->GetTravelAct()->StateWait();

					TRY_UNIT(circuit, unit,
						unit->CmdAttack(target, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, frame + FRAMES_PER_SEC * 60);
						unit->CmdSetTarget(target);
					)
				}
			}
		} else {
			if (IsMoving(target)) {
				// Moving target (fleeing builder etc.): a firing spot goes stale at once, chase it directly
				AttackDirect(frame);
			} else {
				// Firing spot per unit (in range, close, low threat), plain move there then Attack: keeps FindTarget's priority
				Attack(frame, true);
				const float unsafeShare = GetUnsafeSpotShare(frame);
				if (IsAllHolding()) {
					// Every ranged unit holds (no safe spot in range) while the target is out of reach: the group would
					// stand still for as long as FindTarget keeps choosing it. Pass on it for a while instead.
					heldTargets[target->GetId()] = frame + FRAMES_PER_SEC * HELD_SEC;
				} else if ((unsafeShare > 0.f) && (unsafeShare >= GetMilitaryMgr()->GetRaidFleeShare())) {
					// Units holding raid_flee_share of our strength have no safe firing spot (a turret's range covers them
					// all, as they stand too far apart to back each other up): the rest would fight without them, and the
					// group's escape, judged on all of us, would let it stand there losing units one by one. Pass on it,
					// longer each time in a row (5, 10, 20, 40 s), as on a stall
					const int skip = CountStall(target->GetId(), frame, FRAMES_PER_SEC * HELD_SEC, HELD_STALL_SHIFT);
					circuit->DLOG("UNSAFE raid #%i: %.0f%% without a safe spot, passed for %i s", leader->GetId(),
							unsafeShare * 100.f, skip / FRAMES_PER_SEC);
					heldTargets[target->GetId()] = frame + skip;
					GetMilitaryMgr()->AddRaidUnsafePass();
				} else if (IsGroupStalled()) {
					// Stalled on it (quota.fight_stall: in range, not firing): the same pass, longer each stall in a row
					// (5, 10, 20, 40 s), so a fast raid doesn't come straight back to stand there again
					const int skip = CountStall(target->GetId(), frame, FRAMES_PER_SEC * HELD_SEC, HELD_STALL_SHIFT);
					circuit->DLOG("STALL raid #%i: passed for %i s", leader->GetId(), skip / FRAMES_PER_SEC);
					heldTargets[target->GetId()] = frame + skip;
					ResetStalls(frame);
				}
			}
		}
		return;
	}

	if (!IsQueryReady(leader)) {
		return;
	}

	// quota.set_piece: a group waiting for its release doesn't route to enemies out of range, it waits at its point
	if (!isTargetsFound || utils::is_valid(GetWaitPos())) {  // urgentPositions.empty() && enemyPositions.empty()
		OnNoTarget(true);
		return;
	}

	CCircuitDef* cdef = leader->GetCircuitDef();
	CThreatMap* threatMap = circuit->GetThreatMap();
	const AIFloat3& startPos = leader->GetPos(frame);
	const float pathRange = std::max(std::min(cdef->GetMaxRange(), cdef->GetLosRadius()), (float)threatMap->GetSquareSize());

	// Uniform cap along the path: the strictest thr_mod.distance value of start and goals
	const F3Vec& goals = !urgentPositions.empty() ? urgentPositions : enemyPositions;
	if (IsMoveAtOnce()) {  // straight at the nearest meet point while the route there is planned, when that one is new
		const AIFloat3& nearest = *std::min_element(goals.begin(), goals.end(),
				[&startPos](const AIFloat3& a, const AIFloat3& b) {
					return startPos.SqDistance2D(a) < startPos.SqDistance2D(b);
				});
		if (!utils::is_valid(targetDash) || (nearest.SqDistance2D(targetDash) >= SQUARE(GetRepathDist()))) {
			targetDash = nearest;
			MoveAtOnce(nearest, frame);
		}
	}
	float pathMod = GetThrDistModAt(startPos);
	for (const AIFloat3& g : goals) {
		pathMod = std::max(pathMod, GetThrDistModAt(g));
	}
	CPathFinder* pathfinder = circuit->GetPathfinder();
	std::shared_ptr<IPathQuery> query = pathfinder->CreatePathMultiQuery(
			leader, threatMap, frame,
			startPos, pathRange, goals, GetHitTest(), GetSafeThreat() / pathMod);
	SetRouteAllowance(query.get(), GetSafeThreat(), /*isDynamic*/ false, /*isMargin*/ true);
	pathQueries[leader] = query;
	query->HoldTask(this);

	pathfinder->RunQuery(query, [this](const IPathQuery* query) {
		if (this->IsQueryAlive(query)) {
			this->ApplyTargetPath(static_cast<const CQueryPathMulti*>(query));
		}
	});
}

void CRaidTask::OnUnitIdle(CCircuitUnit* unit)
{
	ISquadTask::OnUnitIdle(unit);
	if (units.empty()) {
		return;
	}

	CCircuitAI* circuit = manager->GetCircuit();
	const float maxDist = std::max<float>(lowestRange, circuit->GetPathfinder()->GetSquareSize());
	// A planted unit's idle is the planting Stop ("plant"), not an arrival
	if (!isParked && !unit->IsPlanted() && (position.SqDistance2D(leader->GetPos(circuit->GetLastFrame())) < SQUARE(maxDist))) {
		CTerrainManager* terrainMgr = circuit->GetTerrainManager();
		float x = rand() % terrainMgr->GetTerrainWidth();
		float z = rand() % terrainMgr->GetTerrainHeight();
		position = AIFloat3(x, circuit->GetMap()->GetElevationAt(x, z), z);
		position = terrainMgr->GetMovePosition(leader->GetArea(), position);
		isContestedDest = false;
		raidSpot = -RgtVector;  // arrived: quota.raider_spot (if on) picks the next spot instead of this random point
	}

	if (units.find(unit) != units.end()) {
		Start(unit);  // NOTE: Not sure if it has effect
	}
}

bool CRaidTask::IsStintWarned(CCircuitUnit* unit, int frame) const
{
	if (!GetMilitaryMgr()->IsScoutStint(unit) || IsInSetPiece()) {
		return false;
	}
	const AIFloat3& pos = unit->GetPos(frame);
	const float power = std::max(manager->GetCircuit()->GetThreatMap()->GetUnitThreat(unit), THREAT_MIN) * powerMod;
	return GetMilitaryMgr()->GetFleeReach()->IsScoutDanger(unit, pos, power / GetThrDistModAt(pos));
}

bool CRaidTask::UpdateScoutStints(int frame, bool isInDanger)
{
	CMilitaryManager* militaryMgr = GetMilitaryMgr();
	if (!militaryMgr->HasScoutStints()) {
		return false;
	}
	static std::vector<std::pair<CCircuitUnit*, bool>> leaving;  // in danger; NOTE: micro-opt
	leaving.clear();
	// A set piece's group keeps its scouts until it lets the group go (it waits at its point with no target)
	const bool isIdle = !IsInSetPiece() && (target == nullptr) && (frame >= fleeFrame);
	for (CCircuitUnit* unit : units) {
		const int endFrame = militaryMgr->GetScoutStintEnd(unit);
		if (endFrame < 0) {
			continue;
		}
		const bool isWarned = isInDanger || IsStintWarned(unit, frame);
		if (isWarned || (isIdle && (frame >= endFrame))) {
			leaving.push_back({unit, isWarned});
		}
	}
	for (const auto& [unit, isWarned] : leaving) {
		CScoutTask* task = static_cast<CScoutTask*>(militaryMgr->EnqueueTask(FightType::SCOUT));
		if (isWarned) {
			task->DelayRaidStint();  // its flee runs first: no stint straight back into the danger
		}
		manager->AssignTask(unit, task);  // RemoveAssignee ends the stint; the last unit leaving aborts us
	}
	// The last unit leaving aborts us, or (units on loan to a cluster, quota.cluster) leaves us dormant: no units, no
	// leader, not dead. Either way there is nothing left to update
	return IsDead() || units.empty();
}

bool CRaidTask::FindTarget()
{
	CCircuitAI* circuit = manager->GetCircuit();
	CMap* map = circuit->GetMap();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	CThreatMap* threatMap = circuit->GetThreatMap();
	CInfluenceMap* inflMap = circuit->GetInflMap();
	const AIFloat3& pos = leader->GetPos(circuit->GetLastFrame());
	STerrainMapArea* area = leader->GetArea();
	CCircuitDef* cdef = leader->GetCircuitDef();
	const bool isAntiStatic = cdef->IsAttrAntiStat();
	const bool notAW = !cdef->HasAntiWater();
	const bool notAA = !cdef->HasAntiAir();
	const float sqMaxSpeed = SQUARE(highestSpeed * CHASE_SPEED_MOD / FRAMES_PER_SEC);
	// A runner that outranges us is dropped at a lower speed, near base too: we would only catch it inside its range
	const float sqOutrangeSpeed = SQUARE(highestSpeed * OUTRANGE_CHASE_SPEED_MOD / FRAMES_PER_SEC);
	// Current health, same measure as the escape check; for 4s after an escape demand a 25% margin,
	// so the group doesn't pick a target at the edge of the danger it just left and bounce back and forth
	const float maxPower = GetSafeThreat() * (IsCautious(circuit->GetLastFrame()) ? 0.75f : 1.f);
	const float weaponRange = cdef->GetMaxRange();
	// IsClaimedByNearer: already in reach. The current target keeps it out to 1.25x (as the attack task's
	// TARGET_KEEP), so an enemy at the edge isn't picked and dropped by turns
	const float sqClaimFree = SQUARE(weaponRange + DEFAULT_SLACK);
	const float sqClaimFreeKeep = sqClaimFree * SQUARE(1.25f);
	const CEnemyInfo* prevTarget = target;
	const int canTargetCat = cdef->GetTargetCategory();
	const int noChaseCat = cdef->GetNoChaseCategory();
	const float range = std::max(leader->GetUnit()->GetMaxRange() + threatMap->GetSquareSize() * 2,
								 cdef->GetLosRadius());
	const float sqPickRange = SQUARE(range);
	float minSqDist = sqPickRange;
	float maxThreat = 0.f;
	float minPower = maxPower;
	// quota.raid_turret_first: the in-range pick again, with the turrets that hit us as the only preferred targets
	// (IsPreferredTarget's isTurretMode). It wins only if one of those turrets passed it: a turret we can't take
	// (too strong, held, claimed, out of reach) leaves the usual preferred targets as they are
	CEnemyInfo* turretBest = nullptr;
	float turretMinSqDist = minSqDist;
	bool isTurretPassed = false;

	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	const AIFloat3& basePos = circuit->GetSetupManager()->GetBasePos();
	const float baseRange = militaryMgr->GetBaseDefRange();
	const float sqBaseRange = SQUARE(baseRange);
	const bool isDefender = basePos.SqDistance2D(pos) < sqBaseRange;
	// quota.raid_skip_home_raiders (while raid defence is on: it deals with raids at home), else raid_home_raiders
	// (IsTargetAllowed; a raid defence group overrides it)
	raiderRule = (militaryMgr->IsRaidSkipHomeRaiders() && militaryMgr->GetRaidDefence()->IsOn()) ? RaiderRule::AWAY
			: !militaryMgr->IsRaidHomeRaiders() ? RaiderRule::OFF
			: IsOnHomeGround(pos) ? RaiderRule::HOME : RaiderRule::AWAY;
	sqRaiderPickRange = minSqDist;
	isRaiderSkipped = false;
	isWayFilled = false;  // IsInTheWay builds wayAhead on its first ask
	isWayPassed = false;
	UpdateTurretFire(pos, prevTarget);
	std::erase_if(homeRaiderFrames, [frame = circuit->GetLastFrame()](const auto& kv) {
		return frame >= kv.second + HOME_RAIDER_KEEP;
	});

	SetTarget(nullptr);  // make adequate enemy->GetTasks().size()
	CEnemyInfo* bestTarget = nullptr;
	CEnemyInfo* worstTarget = nullptr;
	urgentPositions.clear();
	enemyPositions.clear();
	threatMap->SetThreatType(leader);  // shared threat-map state: set on every pick
	// Contested clusters (threat there blocks our mex expansion) that this group can take: an enemy there counts
	// quota.contested.bonus times closer as a route goal
	static std::vector<CMilitaryManager::SContestedSpot> contested;  // NOTE: micro-opt
	contested.clear();
	if (IsContestedAllowed()) {
		militaryMgr->GetTakeableContested(leader, highestRange,
				[this, maxPower](const AIFloat3& p, float) { return GetSafeThreatAt(p, maxPower); }, contested);
	}
	const float contestedBonus = militaryMgr->GetContested().bonus;
	F3Vec contestedPositions;
	float sqContestedDist = std::numeric_limits<float>::max();
	float sqOtherDist = std::numeric_limits<float>::max();
	// quota.protect: committed to the commander's fight, only the enemies in its zone (and those within our reach). They
	// pass other groups' claims and the 3-group cap, and are judged with the strength present near the commander
	// (GetSafeThreatAt); those that hit it lately are preferred targets. quota.set_piece: the same for its target's
	// members, once released; else only what is in its weapon range (+ slack), not its sight (a scout's wide sight sent
	// it after an enemy near the target, and into the target, while it waited), and whose weapons reach it (IsHeldFire:
	// a mex or constructor by the target drew it in)
	const CProtect* protect = militaryMgr->GetProtect();
	const bool isProtect = IsProtecting();
	const CSetPiece* setPiece = militaryMgr->GetSetPiece();
	const bool isSetPiece = setPiece->Has(this);
	const float sqCommitRange = isSetPiece ? sqClaimFree : SQUARE(range);
	// quota.raid_route_range: a raid group routes only to enemies this near its leader, x ROUTE_KEEP while its last pick
	// routed (an enemy pacing the edge doesn't flip it between a route and its raid spot each decision), and never
	// less than the pick range (all an in-range pick may take). With none near enough, it roams its raid spots
	const float routeRange = (behaviourType == FightType::RAID) ? militaryMgr->GetRaidRouteRange() : 0.f;
	const float sqRouteRange = (routeRange > 0.f)
			? std::max(SQUARE(routeRange * (wasRouting ? ROUTE_KEEP : 1.f)), sqPickRange) : 0.f;
	bool isRouteCut = false;  // an enemy was left out for raid_route_range (RAID log)
	const CCircuitAI::EnemyInfos& enemies = circuit->GetEnemyInfos();
	for (auto& kv : enemies) {
		CEnemyInfo* enemy = kv.second;
		const bool isZone = (isProtect && protect->IsZoneEnemy(this, enemy))
				|| (isSetPiece && setPiece->IsTargetMember(this, enemy));
		if ((isProtect || isSetPiece) && !isZone && ((pos.SqDistance2D(enemy->GetPos()) > sqCommitRange)
			|| (isSetPiece && setPiece->IsHeldFire(this, enemy))))
		{
			continue;  // set piece, waiting: no shot at an enemy whose weapons don't reach us (it starts together)
		}
		// Not one another raid group already targets from clearly nearer, unless within our fire range + 64 elmos
		// (IsClaimedByNearer)
		if (enemy->IsHidden() || ((enemy->GetTasks().size() > 2) && !isZone)
			|| (!isZone && IsClaimedByNearer(enemy, pos, (enemy == prevTarget) ? sqClaimFreeKeep : sqClaimFree,
				/*isRaidClaim*/ true, /*isAttackClaim*/ false, circuit->GetLastFrame())))
		{
			continue;
		}
		auto itHeld = heldTargets.find(enemy->GetId());
		if (itHeld != heldTargets.end()) {
			if (circuit->GetLastFrame() < itHeld->second) {
				continue;  // no safe firing spot last time, or fled from it: pass on it for a while
			}
			heldTargets.erase(itHeld);
		}

		const AIFloat3& ePos = enemy->GetPos();
		const bool isEnemyUrgent = isDefender && (inflMap->GetAllyDefendInflAt(ePos) > INFL_EPS);
		const float sqDist = pos.SqDistance2D(ePos);
		// quota.raid_route_range, before the costlier checks: beyond it, neither a target nor a route goal. Enemies at
		// our base and those of a fight we are committed to always count
		if ((sqRouteRange > 0.f) && (sqDist > sqRouteRange) && !isEnemyUrgent && !isZone) {
			isRouteCut = true;
			continue;
		}
		if ((!isEnemyUrgent && !urgentPositions.empty())
			|| !terrainMgr->CanMobileReachAt(area, ePos, highestRange)
			|| !IsTargetAllowed(enemy, isZone, enemy == prevTarget))  // the hook last: it may read a travel map
		{
			continue;
		}

		const float sqEBDist = basePos.SqDistance2D(ePos);
		const float boost = militaryMgr->GetCommitBoost(this, ePos);  // quota.protect, quota.set_piece
		const float distMod = GetThrDistModAt(ePos) / boost;  // thr_mod.distance curve at the enemy's spot
		float checkPower = maxPower / distMod;
		float sqCheckSpeed = sqMaxSpeed;
		if (sqEBDist < sqBaseRange) {
			checkPower *= circuit->GetMilitaryManager()->GetBaseThrBonus(sqEBDist);  // quota.thr_mod.base_bonus near base
			sqCheckSpeed *= 2.f;
		}
		// quota.flee_reach: our current target, judged without the left-out enemies that can't reach us before it dies
		const float keep = (enemy == prevTarget) ? GetFleeKeepExcl(enemy, ePos, true) : 0.f;
		const float power = (keep > 0.f)
				? GetTaskThreatExcl(leader, ePos, GetFreeThreatAt(leader, ePos) + GetIgnoredThreatAt(leader, ePos) + keep)
				: GetTargetThreatAt(leader, ePos);
		if (checkPower <= power) {
			continue;
		}
		// The near-base doubling (sqCheckSpeed) is not for a runner that outranges us
		if (IsRunningAway(enemy, pos, sqCheckSpeed, sqOutrangeSpeed, highestRange, cdef->IsAttrNoChase())) {
			continue;
		}

		int targetCat;
		float defThreat;
		bool isBuilder;
		bool isTurretPref = false;  // isBuilder of the turret pick
		CCircuitDef* edef = enemy->GetCircuitDef();
		if (edef != nullptr) {
			if (isAntiStatic && edef->IsMobile()) {
				continue;
			}
			targetCat = edef->GetCategory();
			if (((targetCat & canTargetCat) == 0)
				|| (edef->IsAbleToFly() && notAA))
			{
				continue;
			}
			float elevation = map->GetElevationAt(ePos.x, ePos.z);
			if ((notAW && !edef->IsYTargetable(elevation, ePos.y))
				|| (ePos.y - elevation > weaponRange))
			{
				continue;
			}
			defThreat = edef->GetPower();
			// quota.protect
			const bool isZonePref = isZone && protect->IsRecentAttacker(enemy->GetId(), circuit->GetLastFrame());
			isBuilder = IsPreferredTarget(enemy, edef, false) || isZonePref;  // configurable preferred target
			isTurretPref = isTurretFire && (IsPreferredTarget(enemy, edef, true) || isZonePref);
		} else {
			if (notAW && (ePos.y < -SQUARE_SIZE * 5)) {
				continue;
			}
			targetCat = UNKNOWN_CATEGORY;
			defThreat = enemy->GetThreat();
			isBuilder = false;
		}

		// The turret pick: the same test as below, for its preferred targets only (the nearest wins). Its other picks
		// would matter only with none of those, and then the turret pick isn't taken. Any turret that hit us and passes
		// counts, whether or not a nearer preferred target is already in hand (the scan's order must not decide)
		if (isTurretPref && (minPower / distMod > power) && (sqDist < sqPickRange) && enemy->IsInRadarOrLOS()
			&& ((targetCat & noChaseCat) == 0) && !enemy->IsBeingBuilt())
		{
			if (turretMinSqDist > sqDist) {
				turretBest = enemy;
				turretMinSqDist = sqDist;
			}
			isTurretPassed |= turretHits.find(enemy->GetId()) != turretHits.end();
		}
		if ((minPower / distMod > power) && (minSqDist > sqDist)) {
			if (enemy->IsInRadarOrLOS()) {
				if (((targetCat & noChaseCat) == 0) && !enemy->IsBeingBuilt()) {
					if (isBuilder) {
						bestTarget = enemy;
						minSqDist = sqDist;
						maxThreat = std::numeric_limits<float>::max();
					} else if (maxThreat <= defThreat) {
						bestTarget = enemy;
//						minSqDist = sqDist;
						maxThreat = defThreat;
					}
//					minPower = power;
				} else if (bestTarget == nullptr) {
					worstTarget = enemy;
				}
			}
			continue;
		}

		const AIFloat3 goal = GetLeadPos(enemy, pos, lowestSpeed);  // where we meet it
		if (isEnemyUrgent) {
			urgentPositions.push_back(goal);
		} else {
			enemyPositions.push_back(goal);
			if (CMilitaryManager::IsInContested(contested, ePos)) {
				contestedPositions.push_back(goal);
				sqContestedDist = std::min(sqContestedDist, sqDist);
			} else {
				sqOtherDist = std::min(sqOtherDist, sqDist);
			}
		}
	}
	if (isTurretPassed) {
		bestTarget = turretBest;  // a turret firing on us that we can take: first
	} else if (bestTarget == nullptr) {
		bestTarget = worstTarget;
	}
	if (isRaiderSkipped) {
		militaryMgr->AddRaidHomeSkip();  // RAID log
	}
	if (isWayPassed) {
		militaryMgr->AddRaidWayPass();
	}
	if (isTurretPassed) {
		militaryMgr->AddRaidTurretPick();
	}
	if (isRouteCut && (bestTarget == nullptr) && urgentPositions.empty() && enemyPositions.empty()) {
		militaryMgr->AddRaidRouteCut();  // nothing near enough: it roams its raid spots instead
	}
	// The route goes to the nearest goal it reaches: route only to contested enemies when the nearest of them,
	// counted quota.contested.bonus times closer, is at least as near as the nearest other enemy.
	// Not for 10 s after such a route came back empty: then all goals again
	isContestedRoute = urgentPositions.empty() && !contestedPositions.empty()
			&& (sqContestedDist <= sqOtherDist * SQUARE(contestedBonus))
			&& (circuit->GetLastFrame() >= contestedFailFrame + FRAMES_PER_SEC * 10);
	if (isContestedRoute) {
		enemyPositions.swap(contestedPositions);
	}

	wasRouting = (bestTarget == nullptr) && (!urgentPositions.empty() || !enemyPositions.empty());
	if (bestTarget != nullptr) {
		SetTarget(bestTarget);
		return true;
	}

	if (urgentPositions.empty() && enemyPositions.empty()) {
		return false;
	}

	return true;
	// Return: target, startPos=leader->pos, urgentPositions and enemyPositions
}

bool CRaidTask::IsTargetAllowed(const CEnemyInfo* enemy, bool isZone, bool isCurrent) const
{
	if (isZone) {
		return true;
	}
	const CCircuitDef* edef = enemy->GetCircuitDef();
	const float eRange = (edef != nullptr) ? edef->GetGroundRange() : 0.f;
	// quota.raid_defence: its groups deal with the raids it tracks; a raid group leaves them be unless in contact or in
	// its way, and goes on its own way out
	if (GetMilitaryMgr()->GetRaidDefence()->IsTrackedMember(enemy->GetId()) && !IsInContact(enemy, isCurrent)
		&& !IsInTheWay(enemy, eRange))
	{
		return false;
	}
	if ((raiderRule == RaiderRule::OFF) || isCurrent || (edef == nullptr) || !edef->IsRaiderOrScout()) {
		return true;
	}
	const int frame = manager->GetCircuit()->GetLastFrame();
	const AIFloat3& ePos = enemy->GetPos();
	if (raiderRule == RaiderRule::HOME) {
		// Any in pick range; beyond it a route goal only on our ground too, or there within HOME_RAIDER_KEEP (one pacing
		// the edge of our ground doesn't flip the route each decision)
		if (leader->GetPos(frame).SqDistance2D(ePos) <= sqRaiderPickRange) {
			return true;
		}
		if (IsOnHomeGround(ePos)) {
			homeRaiderFrames[enemy->GetId()] = frame;
			return true;
		}
		auto it = homeRaiderFrames.find(enemy->GetId());
		return (it != homeRaiderFrames.end()) && (frame < it->second + HOME_RAIDER_KEEP);
	}
	// AWAY: only in contact, within GetContactReach of any of our units (the group spreads well past its leader)
	for (CCircuitUnit* unit : units) {
		if (unit->GetPos(frame).SqDistance2D(ePos) <= SQUARE(GetContactReach(unit->GetCircuitDef(), edef))) {
			return true;
		}
	}
	if (IsInTheWay(enemy, eRange)) {
		return true;
	}
	isRaiderSkipped = true;
	return false;
}

bool CRaidTask::IsInTheWay(const CEnemyInfo* enemy, float eRange) const
{
	const float slack = GetMilitaryMgr()->GetRaidClearWay();
	const AIFloat3& ePos = enemy->GetPos();
	const int frame = manager->GetCircuit()->GetLastFrame();
	if ((slack <= 0.f) || (leader->GetPos(frame).SqDistance2D(ePos) > sqRaiderPickRange)) {
		return false;  // beyond the pick range it would be a route goal: the route is not changed
	}
	if (!isWayFilled) {
		FillWayAhead();
	}
	const AIFloat3& pos = wayAhead.front();
	const float sqReach = SQUARE(std::max(leader->GetCircuitDef()->GetMaxRange(), eRange) + slack);
	// Between the leader and that way's far end (its projection on the chord strictly inside): the reach around either
	// end would else take in those behind and beside the leader, and those past a near destination (raiders coming to
	// the mex we shoot); a way with no length, none
	auto isBetween = [&ePos, &pos](const AIFloat3& end) {
		const float dx = end.x - pos.x;
		const float dz = end.z - pos.z;
		const float proj = (ePos.x - pos.x) * dx + (ePos.z - pos.z) * dz;
		return (proj > 0.f) && (proj < dx * dx + dz * dz);
	};
	bool isWay = isBetween(wayLineEnd) && (utils::sq_dist_to_segment_2d(ePos, pos, wayLineEnd) <= sqReach);
	if (!isWay && isBetween(wayAhead.back())) {
		for (size_t i = 1; (i < wayAhead.size()) && !isWay; ++i) {
			isWay = utils::sq_dist_to_segment_2d(ePos, wayAhead[i - 1], wayAhead[i]) <= sqReach;
		}
	}
	isWayPassed |= isWay;
	return isWay;
}

void CRaidTask::FillWayAhead() const
{
	isWayFilled = true;
	wayAhead.clear();
	const AIFloat3& pos = leader->GetPos(manager->GetCircuit()->GetLastFrame());
	wayAhead.push_back(pos);
	const ITravelAction* travel = leader->GetTravelAct();
	const PathInfo* path = travel->IsActive() ? travel->GetPath().get() : nullptr;
	if ((path != nullptr) && !path->posPath.empty()) {
		// As IsInDanger's path ahead: from the point nearest the leader on (one every 64 elmos is enough)
		const F3Vec& pts = path->posPath;
		auto it = std::min_element(pts.begin(), pts.end(), [&pos](const AIFloat3& a, const AIFloat3& b) {
			return a.SqDistance2D(pos) < b.SqDistance2D(pos);
		});
		for (; (it != pts.end()) && (it->SqDistance2D(pos) <= sqRaiderPickRange); ++it) {
			if (it->SqDistance2D(wayAhead.back()) >= SQUARE(64.f)) {
				wayAhead.push_back(*it);
			}
		}
	}
	// The straight line toward 'position' as well: a route bends round an enemy group near our strength
	// (quota.danger_margin) that the pick still takes
	wayLineEnd = utils::is_valid(position)
			? utils::get_step_2d(pos, position, std::min(std::sqrt(sqRaiderPickRange), pos.distance2D(position)))
			: pos;
}

bool CRaidTask::IsOnHomeGround(const AIFloat3& pos) const
{
	return IsHomeGround(manager->GetCircuit(), pos);
}

bool CRaidTask::IsHomeGround(CCircuitAI* circuit, const AIFloat3& pos)
{
	const float baseRange = circuit->GetMilitaryManager()->GetBaseDefRange();
	if (circuit->GetSetupManager()->GetBasePos().SqDistance2D(pos) < SQUARE(baseRange)) {
		return true;  // the base defence radius
	}
	CChokeMap* chokeMap = circuit->GetChokeMap();
	chokeMap->Request();  // built on request (as the raid defence and the set piece ask for it); once only
	if (!chokeMap->IsReady()) {
		return true;
	}
	const int region = chokeMap->GetRegionAt(pos);
	if (region != CRegionGraph::NO_REGION) {
		return chokeMap->IsOursOrContested(region);
	}
	AIFloat3 p = pos;
	CTerrainManager::CorrectPosition(p);
	return circuit->GetInflMap()->IsAllyTerritory(p, INFL_EPS);
}

void CRaidTask::ApplyTargetPath(const CQueryPathMulti* query)
{
	pPath = query->GetPathInfo();

	if (!pPath->posPath.empty()) {
		position = pPath->posPath.back();
		ActivePath();
	} else {
		wasRouting = false;  // quota.raid_route_range: no route, so no wider range to keep
		if (isContestedRoute) {
			contestedFailFrame = manager->GetCircuit()->GetLastFrame();
		}
		// Not to a contested cluster: the capped route just failed, and the roam path has no cap
		OnNoTarget(false);
	}
}

void CRaidTask::FallbackRaid(bool isContestedAllowed)
{
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	// quota.set_piece: waiting for its release, at its point
	const AIFloat3 wait = GetWaitPos();
	if (utils::is_valid(wait)) {
		WaitAt(frame, wait);
		return;
	}
	isParked = false;
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	CThreatMap* threatMap = circuit->GetThreatMap();
	const AIFloat3& pos = leader->GetPos(frame);
	const AIFloat3& threatPos = leader->GetTravelAct()->IsActive() ? position : pos;
	const float safeThreat = GetSafeThreat();
	// Nothing to hunt: go to the nearest contested cluster we can take (its threat blocks our mex expansion),
	// unless we're already there; else the usual mex-spot roaming. quota.protect: committed with nothing to hunt,
	// head for the protect's goal (the commander); quota.set_piece: for its target
	const bool isProtect = IsProtecting() || IsInSetPiece();
	static std::vector<CMilitaryManager::SContestedSpot> contested;  // NOTE: micro-opt
	contested.clear();
	threatMap->SetThreatType(leader);  // shared threat-map state: set on every pick
	if (isContestedAllowed && !isProtect) {
		const float cautionMod = IsCautious(frame) ? 0.75f : 1.f;  // same as FindTarget
		militaryMgr->GetTakeableContested(leader, highestRange,
				[this, safeThreat, cautionMod](const AIFloat3& p, float) { return GetSafeThreatAt(p, safeThreat * cautionMod); },
				contested);
	}
	const CMilitaryManager::SContestedSpot* bestContested = nullptr;
	float sqBestDist = std::numeric_limits<float>::max();
	for (const CMilitaryManager::SContestedSpot& c : contested) {
		const float sqDist = pos.SqDistance2D(c.pos);
		if ((sqDist > c.sqRadius) && (sqDist < sqBestDist)) {
			sqBestDist = sqDist;
			bestContested = &c;
		}
	}
	// A contested destination from before is dropped too when contested ones aren't allowed now, and so is a raid
	// rally chase goal (where a group's leader was)
	const bool mustRepick = (!isContestedAllowed && isContestedDest) || isChaseDest;
	isChaseDest = false;
	isContestedDest = (bestContested != nullptr);
	const bool isDanger = (safeThreat / GetThrDistModAt(threatPos) <= GetTaskThreatAt(leader, threatPos));
	// quota.raider_spot: roam between scored spots instead of the shared mex list
	bool isSpotDest = false;
	bool isSpotDone = false;
	if ((bestContested == nullptr) && !isProtect && militaryMgr->IsRaidSpotOn()) {
		isSpotDest = UpdateRaidSpot(safeThreat, mustRepick, isDanger, isSpotDone);
	} else {
		raidSpot = -RgtVector;
	}
	if (isProtect) {
		// The goal moves with the commander: the route is kept while it stays within a few squares of the last one
		const AIFloat3 goal = terrainMgr->GetMovePosition(leader->GetArea(), GetCommitGoal());
		position = (utils::is_valid(roamGoal) && (goal.SqDistance2D(roamGoal) < SQUARE(DEFAULT_SLACK * 2))) ? roamGoal : goal;
	} else if (bestContested != nullptr) {
		position = terrainMgr->GetMovePosition(leader->GetArea(), bestContested->pos);
	} else if (isSpotDest) {
		// heading to a scored spot (UpdateRaidSpot)
	} else if (mustRepick || isDanger || isSpotDone) {
		// Try a few candidates and keep the first one that passes the same check. Taking the next spot
		// unchecked made raids hop to a new (often equally dangerous, far = strict curve) spot every update.
		AIFloat3 candidate = -RgtVector;
		for (int i = 0; i < 8; ++i) {
			candidate = militaryMgr->GetRaidPosition(leader);
			if (!utils::is_valid(candidate)
				|| (safeThreat / GetThrDistModAt(candidate) > GetTaskThreatAt(leader, candidate)))
			{
				break;
			}
			candidate = -RgtVector;  // all tried spots dangerous: fall through to a random point
		}
		position = candidate;
	}

	if (!utils::is_valid(position)) {
		float x = rand() % terrainMgr->GetTerrainWidth();
		float z = rand() % terrainMgr->GetTerrainHeight();
		position = AIFloat3(x, circuit->GetMap()->GetElevationAt(x, z), z);
		position = terrainMgr->GetMovePosition(leader->GetArea(), position);
	}

	PlanRoamRoute(frame, !isDanger);
}

void CRaidTask::PlanRoamRoute(int frame, bool isKeep)
{
	if (isKeep && !isPathAheadUnsafe && endangered.empty() && (position.SqDistance2D(roamGoal) < 1.f)
		&& (frame < roamPathFrame + ROAM_KEEP_FRAMES) && (roamPath != nullptr)
		&& leader->GetTravelAct()->IsActive() && (leader->GetTravelAct()->GetPath() == roamPath))
	{
		pPath = roamPath;  // a failed target route may have replaced it, and Start() and regrouping re-send pPath
		return;
	}
	const bool isNewGoal = !utils::is_valid(roamGoal) || (position.SqDistance2D(roamGoal) >= SQUARE(GetRepathDist()));
	roamGoal = position;
	roamPathFrame = frame;
	roamPath = nullptr;  // set again when this route arrives: an older route must not pass for it
	targetDash = -RgtVector;  // a route at enemies after this one moves at once again
	if (isNewGoal && IsMoveAtOnce()) {
		MoveAtOnce(position, frame);
	}

	CCircuitAI* circuit = manager->GetCircuit();
	CPathFinder* pathfinder = circuit->GetPathfinder();
	std::shared_ptr<IPathQuery> query = pathfinder->CreatePathSingleQuery(
			leader, circuit->GetThreatMap(), frame,
			leader->GetPos(frame), position, pathfinder->GetSquareSize());
	SetRouteAllowance(query.get(), GetSafeThreat(), /*isDynamic*/ false, /*isMargin*/ true);
	pathQueries[leader] = query;
	query->HoldTask(this);

	pathfinder->RunQuery(query, [this](const IPathQuery* query) {
		if (this->IsQueryAlive(query)) {
			this->ApplyRaidPath(static_cast<const CQueryPathSingle*>(query));
		}
	});
}

void CRaidTask::MoveAtOnce(const AIFloat3& pos, int frame)
{
	for (CCircuitUnit* unit : units) {
		if ((unit->Blocker() == nullptr) && !IsScooting(unit)) {
			unit->GetTravelAct()->StateWait();
			TRY_UNIT(manager->GetCircuit(), unit,
				unit->CmdMoveTo(pos, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, frame + FRAMES_PER_SEC * 60);
			)
		}
	}
}

void CRaidTask::WaitAt(int frame, const AIFloat3& spot)
{
	const AIFloat3 dest = manager->GetCircuit()->GetTerrainManager()->GetMovePosition(leader->GetArea(), spot);
	if (leader->GetPos(frame).SqDistance2D(dest) <= SQUARE(PARK_RADIUS)) {
		Park(frame, dest);
		return;
	}
	isParked = false;
	const bool isSameGoal = utils::is_valid(roamGoal) && (dest.SqDistance2D(roamGoal) < SQUARE(GetRepathDist()));
	position = isSameGoal ? roamGoal : dest;
	PlanRoamRoute(frame, true);
}

void CRaidTask::Park(int frame, const AIFloat3& dest)
{
	if (isParked && (dest.SqDistance2D(parkPos) < SQUARE(GetRepathDist())) && (engageFrame < parkFrame)
		&& (fleeFrame <= parkFrame) && (units.size() == parkCount) && !leader->GetTravelAct()->IsActive()
		&& (frame < parkFrame + PARK_ORDER_FRAMES))
	{
		return;
	}
	isParked = true;
	parkPos = dest;
	parkFrame = frame;
	parkCount = units.size();
	position = dest;
	isFightPending = false;
	roamPath = nullptr;
	pPath = std::make_shared<PathInfo>();  // nothing to walk: a regroup or Start doesn't send an old route again
	for (CCircuitUnit* unit : units) {
		if ((unit->Blocker() == nullptr) && !IsScooting(unit)) {
			ParkUnit(unit, frame);
		}
	}
}

void CRaidTask::ParkUnit(CCircuitUnit* unit, int frame)
{
	HoldUnit(unit, parkPos, frame);
}

void CRaidTask::HoldUnit(CCircuitUnit* unit, const AIFloat3& pos, int frame)
{
	// Its own fixed spot by pos, and a patrol on that very spot: it stands still, still fights what comes in range,
	// and never goes idle
	const AIFloat3 spot = utils::get_ring_pos(pos, SQUARE_SIZE * 8, unit->GetId());
	const int timeout = frame + FRAMES_PER_SEC * 60;
	unit->GetTravelAct()->StateWait();
	TRY_UNIT(manager->GetCircuit(), unit,
		unit->CmdMoveTo(spot, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, timeout);
		unit->CmdPatrolTo(spot, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY | UNIT_COMMAND_OPTION_SHIFT_KEY, timeout);
	)
}

bool CRaidTask::UpdateRaidSpot(float safeThreat, bool mustRepick, bool isDanger, bool& isSpotDone)
{
	CCircuitAI* circuit = manager->GetCircuit();
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	const int frame = circuit->GetLastFrame();
	isSpotDone = false;
	const bool isOwnDest = utils::is_valid(raidSpot) && (position.SqDistance2D(raidSpotPos) < 1.f);
	if (isOwnDest) {
		if (isDanger) {
			militaryMgr->BlockRaidSpot(raidSpot, FRAMES_PER_SEC * 10);  // don't re-pick it straight away
		} else if (!mustRepick && !circuit->GetMapManager()->IsInLOS(raidSpot)) {
			return true;  // keep heading to it
		}
	} else if (!mustRepick && !isDanger && (frame < raidSpotFailFrame + FRAMES_PER_SEC * 5)) {
		return false;  // no spot qualified a moment ago: keep the current destination, score again in a while
	}

	const AIFloat3 spot = militaryMgr->PickRaidSpot(leader, safeThreat);
	raidSpotPos = utils::is_valid(spot)
			? circuit->GetTerrainManager()->GetMovePosition(leader->GetArea(), spot) : AIFloat3(-RgtVector);
	if (utils::is_valid(raidSpotPos)) {
		raidSpot = spot;
		position = raidSpotPos;
		return true;
	}
	raidSpot = -RgtVector;
	raidSpotFailFrame = frame;
	isSpotDone = isOwnDest;  // the spot we were heading to is done and there's no next one: move on the old way
	return false;
}

void CRaidTask::ApplyRaidPath(const CQueryPathSingle* query)
{
	pPath = query->GetPathInfo();

	if (pPath->path.size() > 2) {
//		position = path.back();
		ActivePath();
		roamPath = pPath;  // FallbackRaid may keep walking it for a while
		return;
	}

	// Short path: plain Fight order, sent from Update(). Path callbacks can run during an allied AI's turn,
	// and orders sent from there go out under the wrong team and are dropped.
	isFightPending = true;
}

/*
 * Raid rally joiner (quota.raid_rally)
 */

CRaidTask* CRaidTask::UpdateChase(int frame)
{
	CMilitaryManager* militaryMgr = GetMilitaryMgr();
	if (!militaryMgr->IsRaidRallyJoiner(this)) {
		chaseTask = nullptr;
		chaseFails = 0;
		return nullptr;
	}
	if (frame < chaseRetryFrame) {
		chaseTask = nullptr;
		return nullptr;  // CHASE_FAILS empty routes in a row: raid normally for a while
	}
	if (isChaseSkip) {
		isChaseSkip = false;
		return nullptr;  // the last chase route came back empty: raid normally this time, never wait
	}
	// Keep the group we chase while it is still bigger and in reach (it may be gone: look it up first)
	const std::set<IFighterTask*>& tasks = militaryMgr->GetTasks(fightType);
	auto it = tasks.find(const_cast<CRaidTask*>(chaseTask));
	const bool isKeep = (it != tasks.end()) && IsChaseable(chaseTask, frame, SQUARE(CHASE_KEEP_SEC * lowestSpeed));
	if (!isKeep) {
		chaseTask = FindChaseTask(frame);
	}
	if ((chaseTask != nullptr) && utils::is_valid(raidSpot)) {
		militaryMgr->ReleaseRaidSpot(leader);  // no longer heading for our raid spot: free it for other groups
		raidSpot = -RgtVector;
	}
	return const_cast<CRaidTask*>(chaseTask);
}

const CRaidTask* CRaidTask::FindChaseTask(int frame) const
{
	// The nearest bigger one within CHASE_TRAVEL_SEC
	const AIFloat3& pos = leader->GetPos(frame);
	const CRaidTask* best = nullptr;
	float minSqDist = SQUARE(CHASE_TRAVEL_SEC * lowestSpeed);
	for (IFighterTask* t : GetMilitaryMgr()->GetTasks(fightType)) {
		const CRaidTask* group = static_cast<const CRaidTask*>(t);
		if ((group == this) || (group->GetLeader() == nullptr)) {
			continue;
		}
		const float sqDist = pos.SqDistance2D(group->GetLeader()->GetPos(frame));
		if ((sqDist < minSqDist) && IsChaseable(group, frame, minSqDist)) {
			minSqDist = sqDist;
			best = group;
		}
	}
	return best;
}

bool CRaidTask::IsChaseable(const CRaidTask* group, int frame, float sqMaxDist) const
{
	CCircuitUnit* gLeader = group->GetLeader();
	// Bigger than us, with room for us (it may grow up to the rally's goal; a full group would only be escorted)
	if (group->IsDead() || (gLeader == nullptr) || !group->HasRoom()
		|| !CMilitaryManager::IsRankedAbove(group->GetAttackPower(), gLeader, attackPower, leader))
	{
		return false;
	}
	const AIFloat3& gPos = gLeader->GetPos(frame);
	return (leader->GetPos(frame).SqDistance2D(gPos) < sqMaxDist) && group->IsRallyCompatible(leader)
			&& manager->GetCircuit()->GetTerrainManager()->CanMoveToPos(leader->GetArea(), gPos);
}

void CRaidTask::Chase(int frame, const CRaidTask* group)
{
	isContestedDest = false;
	isFightPending = false;
	const AIFloat3& startPos = leader->GetPos(frame);
	const AIFloat3 goal = group->GetLeader()->GetPos(frame);
	position = goal;
	isChaseDest = true;  // FallbackRaid picks a new destination once we raid again
	if (startPos.SqDistance2D(goal) < SQUARE(CHASE_PATH_RANGE)) {
		// Beside it already (merging waits for a safe line): stay with it. A Fight order every second would make the
		// units stutter and turn: re-send it only once the leader moved on, or now and then (other orders since)
		if ((goal.SqDistance2D(nearFightPos) > SQUARE(CHASE_NEAR_MOVE)) || (frame >= nearFightFrame + CHASE_NEAR_FRAMES)) {
			SendPendingFight(frame);
			nearFightPos = goal;
			nearFightFrame = frame;
		}
		return;
	}
	nearFightPos = -RgtVector;  // walking a route again: the next near Fight goes out at once
	if (!IsQueryReady(leader)) {
		return;
	}
	// Still walking a fresh route to where the group's leader is now (it moved less than CHASE_ROUTE_SLACK of the way)
	if ((chaseRoute != nullptr) && (frame < chaseRouteFrame + CHASE_ROUTE_FRAMES)
		&& (goal.SqDistance2D(chaseGoal)
			< SQUARE(std::max(CHASE_ROUTE_SLACK * startPos.distance2D(chaseGoal), CHASE_ROUTE_SLACK_MIN)))
		&& leader->GetTravelAct()->IsActive() && (leader->GetTravelAct()->GetPath() == chaseRoute))
	{
		pPath = chaseRoute;  // Start() and regrouping re-send pPath
		return;
	}
	chaseRouteFrame = frame;
	chaseGoal = goal;
	chaseRoute = nullptr;  // set again when this route arrives
	// Capped like target routes (GetPathThreatCap: our strength, distance curve, base bonus; caution: GetPathThreatMod)
	QueryPath(leader, goal, CHASE_PATH_RANGE, true, [this](const CQueryPathSingle* query) {
		this->ApplyChasePath(query);
	});
}

void CRaidTask::ApplyChasePath(const CQueryPathSingle* query)
{
	pPath = query->GetPathInfo();
	if (!pPath->posPath.empty()) {
		chaseFails = 0;
		chaseRoute = pPath;
		ActivePath();
		return;
	}
	// No safe route: raid normally at once (the next update decides), never wait for one
	const int frame = manager->GetCircuit()->GetLastFrame();
	isChaseSkip = true;
	lastTouched = frame - FRAMES_PER_SEC;
	if (++chaseFails >= CHASE_FAILS) {
		chaseFails = 0;
		chaseRetryFrame = frame + CHASE_RETRY_FRAMES;
	}
}

float CRaidTask::GetLeadSec() const
{
	return GetMilitaryMgr()->GetRaidLeadSec();
}

AIFloat3 CRaidTask::GetLeadPos(const CEnemyInfo* enemy, const AIFloat3& from, float speed) const
{
	return enemy->GetInterceptPos(from, speed, GetLeadSec());
}

void CRaidTask::AttackDirect(int frame)
{
	// Same re-order rule as IFighterTask::Attack, without firing spots on the group's target. A unit out of range of
	// the target, while the group leads (GetLeadSec), fights its way to where it meets it instead, ordered afresh each
	// time (no tile: the plain attack follows once in range). Melee units as Attack sends them: over the target's cap
	// (AssignMeleeTargets) to a safe close spot by another enemy; on a blast they outrange, the plain attack from
	// weapon range, not a walk onto it
	const int targetTile = manager->GetCircuit()->GetInflMap()->Pos2Index(target->GetFightPos());
	const bool isRepeatAttack = (frame >= attackFrame + attackRepeat);
	attackFrame = isRepeatAttack ? frame : attackFrame;
	const float leadSec = GetLeadSec();
	const int timeout = frame + FRAMES_PER_SEC * 60;
	std::vector<SFireClaim> claims;
	for (const SUnitStrength& s : GetUnitStrengths()) {
		claims.push_back({s.unit, s.unit->GetPos(frame), s.power});
	}
	std::map<CCircuitUnit*, CEnemyInfo*> meleeTargets;
	AssignMeleeTargets(claims, frame, meleeTargets);
	const float safeThreat = GetEscapeSafeThreat();
	for (size_t i = 0; i < claims.size(); ++i) {
		CCircuitUnit* unit = claims[i].unit;
		if ((unit->Blocker() != nullptr) || IsScooting(unit)) {
			continue;
		}
		unit->GetTravelAct()->StateWait();
		auto mit = meleeTargets.find(unit);
		if (mit != meleeTargets.end()) {
			if ((unit->GetTarget() == mit->second) && !isRepeatAttack) {
				continue;  // on its way there
			}
			if (AttackMeleeOther(claims, i, safeThreat, mit->second, timeout)) {
				continue;
			}
		}  // else no safe spot by that enemy: the group's target after all
		fireSpots.erase(unit);
		const AIFloat3& uPos = unit->GetPos(frame);
		const CCircuitDef* cdef = unit->GetCircuitDef();
		const bool isBlastKeep = IsBlastOutranged(unit, target);
		if ((leadSec > 0.f) && !isBlastKeep && (uPos.SqDistance2D(target->GetPos()) > SQUARE(cdef->GetMaxRange()))) {
			unit->Attack(GetLeadPos(target, uPos, cdef->GetSpeed()), target, -1, timeout);
		} else if (isRepeatAttack || (unit->GetTarget() != target) || (unit->GetTargetTile() != targetTile)) {
			if (isBlastKeep) {
				LogBlastKeep(unit, target);
				unit->AttackInRange(target, targetTile, timeout);
			} else {
				unit->Attack(target, targetTile, timeout,  // past the cap (closeOverflow): from range
						IsCloseIn(unit, target) && (closeOverflow.find(unit) == closeOverflow.end()));
			}
		}
	}
}

void CRaidTask::SendPendingFight(int frame)
{
	isFightPending = false;
	CCircuitAI* circuit = manager->GetCircuit();
	for (CCircuitUnit* unit : units) {
		TRY_UNIT(circuit, unit,
			unit->CmdFightTo(position, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, frame + FRAMES_PER_SEC * 60);
		)
		unit->GetTravelAct()->StateWait();
	}
}

float CRaidTask::GetSafeThreatAt(const AIFloat3& pos, float safeThreat) const
{
	// quota.protect, quota.set_piece: a committed group judges its fight with the strength present
	const float boost = GetMilitaryMgr()->GetCommitBoost(this, pos);
	return GetBaseSafeThreatAt(pos, safeThreat * boost);
}

float CRaidTask::GetBaseSafeThreatAt(const AIFloat3& pos, float safeThreat) const
{
	// Same allowances as FindTarget: near-base bonus and the distance curve at this spot
	CCircuitAI* circuit = manager->GetCircuit();
	const AIFloat3& basePos = circuit->GetSetupManager()->GetBasePos();
	const float sqDist = basePos.SqDistance2D(pos);
	return safeThreat * circuit->GetMilitaryManager()->GetBaseThrBonus(sqDist) / GetThrDistModAt(pos);
}

bool CRaidTask::IsFightOn(int frame) const
{
	// Only where Update gives firing spots: a ground group, a target standing still
	if ((State::ENGAGE != state) || (target == nullptr) || leader->GetCircuitDef()->IsAbleToFly() || IsMoving(target)) {
		return false;
	}
	// As FindTarget judges it (cautious after an escape)
	const AIFloat3& tPos = target->GetPos();
	const float power = GetSafeThreat() * (IsCautious(frame) ? 0.75f : 1.f);
	const float keep = GetFleeKeepExcl(target, tPos, false);  // quota.flee_reach
	const float threat = (keep > 0.f) ? GetTaskThreatExcl(leader, tPos, GetIgnoredThreatAt(leader, tPos) + keep)
			: GetTaskThreatAt(leader, tPos);
	return threat < GetSafeThreatAt(tPos, power);
}

bool CRaidTask::IsInContact(const CEnemyInfo* enemy, bool isCurrent) const
{
	const float reach = GetContactReach(leader->GetCircuitDef(), enemy->GetCircuitDef());
	const float contact = reach * (isCurrent ? TARGET_KEEP : 1.f);
	return leader->GetPos(manager->GetCircuit()->GetLastFrame()).SqDistance2D(enemy->GetPos()) <= SQUARE(contact);
}

float CRaidTask::GetContactReach(const CCircuitDef* cdef, const CCircuitDef* edef)
{
	const float eRange = (edef != nullptr) ? std::min(edef->GetGroundRange(), cdef->GetLosRadius()) : 0.f;
	return std::max(cdef->GetMaxRange(), eRange) + CONTACT_SLACK;
}

bool CRaidTask::IsPreferredTarget(const CEnemyInfo* enemy, const CCircuitDef* edef, bool isTurretMode) const
{
	// quota.raid_turret_first: under turret fire, the turrets firing on us, and nothing else
	return isTurretMode ? (turretHits.find(enemy->GetId()) != turretHits.end()) : GetMilitaryMgr()->IsRaidPreferred(edef);
}

void CRaidTask::OnUnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker)
{
	// quota.raid_turret_first; before the base, which may send the unit to retreat
	if ((attacker != nullptr) && (GetMilitaryMgr()->GetRaidTurretFirst() > 0)) {
		const CCircuitDef* edef = attacker->GetCircuitDef();
		if ((edef != nullptr) && !edef->IsMobile()) {
			turretHits[attacker->GetId()] = manager->GetCircuit()->GetLastFrame();
		}
	}
	ISquadTask::OnUnitDamaged(unit, attacker);
}

void CRaidTask::UpdateTurretFire(const AIFloat3& pos, const CEnemyInfo* prevTarget)
{
	isTurretFire = false;
	if (turretHits.empty()) {
		return;
	}
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	if (prevTarget != nullptr) {
		if (auto it = turretHits.find(prevTarget->GetId()); it != turretHits.end()) {
			it->second = frame;  // the turret we shoot stays first till it dies or we drop it
		}
	}
	const int keep = GetMilitaryMgr()->GetRaidTurretFirst();
	std::erase_if(turretHits, [&](const auto& kv) {
		// Gone, aged out, or its id now taken by a unit that is no turret (ids are reused)
		const CEnemyInfo* enemy = circuit->GetEnemyInfo(kv.first);
		const CCircuitDef* edef = (enemy != nullptr) ? enemy->GetCircuitDef() : nullptr;
		if ((edef == nullptr) || edef->IsMobile() || (frame >= kv.second + keep)) {
			return true;
		}
		// Artillery from beyond our pick range doesn't count: we couldn't pick it
		isTurretFire |= pos.SqDistance2D(enemy->GetPos()) <= sqRaiderPickRange;
		return false;
	});
}

AIFloat3 CRaidTask::GetFleeHaven() const
{
	const int frame = manager->GetCircuit()->GetLastFrame();
	const AIFloat3& pos = leader->GetPos(frame);
	const AIFloat3 refuge = GetMilitaryMgr()->GetFleeRefuge(leader, GetTaskThreatAt(leader, pos), this);
	if (pos.SqDistance2D(refuge) < SQUARE(FLEE_HOME_DIST)) {
		return refuge;  // beside it already: stand there (Flee)
	}
	const AIFloat3 run = (frame < fleeFrame + FRAMES_PER_SEC) ? fleeDest : AIFloat3(-RgtVector);  // as wasFleeing in Flee
	const AIFloat3 mexPos = GetMilitaryMgr()->GetFleeMex(leader,
			CFleeChasers(manager->GetCircuit(), pos, lowestSpeed), run);
	return utils::is_valid(mexPos) ? mexPos : refuge;  // the best run is the next raid
}

bool CRaidTask::Flee(int frame)
{
	if (leader == nullptr) {
		return false;  // no units left (the last ones left in this update): GetFleeHaven reads the leader
	}
	CCircuitAI* circuit = manager->GetCircuit();
	const AIFloat3 dest = GetFleeHaven();
	if (leader->GetPos(frame).SqDistance2D(dest) < SQUARE(FLEE_HOME_DIST)) {
		// End the "keep running" hold, but keep the 4 s cautious window of the last escape
		fleeFrame = std::min(fleeFrame, frame);
		return false;  // danger at home: running gets us nowhere
	}

	SetTarget(nullptr);
	state = State::ROAM;
	isFightPending = false;  // the escape replaces any pending roam order
	nearFightPos = -RgtVector;  // and any Fight order beside a chased group
	const bool wasFleeing = (frame < fleeFrame + FRAMES_PER_SEC);  // grace: still in the same escape
	if (!wasFleeing && (behaviourType == FightType::RAID)) {
		GetMilitaryMgr()->AddRaidEscape();  // for tuning raid_thr_mod (RAID log): raid groups only
		if (utils::is_valid(raidSpot) && !IsSoftFlee()) {
			// As a scout's flee: other groups don't pick it for a while, nor get its mex bonus (quota.raider_spot.mex)
			GetMilitaryMgr()->BlockRaidSpot(raidSpot, FRAMES_PER_SEC * 10);
		}
	}
	if (!wasFleeing && IsFleeLapse()) {
		MoveEscape(frame);  // our reaction time counted on it: no wait for the path
	}
	fleeFrame = frame + FLEE_HOLD_FRAMES;
	if (wasFleeing && (frame < fleePathFrame + FRAMES_PER_SEC)) {
		return true;  // escape path is fresh
	}
	if (wasFleeing && IsFleeQueryPending() && (frame < fleePathFrame + FRAMES_PER_SEC * 5)) {
		return true;  // a slow pathfinder: don't cancel the pending way out with a new request (gives up after 5 s)
	}
	fleePathFrame = frame;
	lastTouched = frame;

	// No straight move home while the path is computed: a straight line can run through the threat,
	// and a one-reading danger blip would send the whole group home. Units keep their orders until the
	// least-threat path arrives; only if no path is found do they take the straight move (ApplyFleePath).
	fleeDest = dest;

	CPathFinder* pathfinder = circuit->GetPathfinder();
	std::shared_ptr<IPathQuery> query = pathfinder->CreatePathSingleQuery(
			leader, circuit->GetThreatMap(), frame,
			leader->GetPos(frame), dest, pathfinder->GetSquareSize());  // threat as cost, no cap: least-threat way out
	pathQueries[leader] = query;  // supersedes any pending target/raid path
	fleeQueryId = query->GetId();
	query->HoldTask(this);

	pathfinder->RunQuery(query, [this](const IPathQuery* query) {
		if (this->IsQueryAlive(query)) {
			this->fleeQueryId = -1;
			this->ApplyFleePath(static_cast<const CQueryPathSingle*>(query));
		}
	});
	return true;
}

bool CRaidTask::IsFleeDanger(int frame, float fleeShare)
{
	isFleeExclOn = false;
	const bool isRawDanger = IsInDanger(frame, fleeShare);
	CFleeReach* fleeReach = GetActiveFleeReach();
	if (fleeReach == nullptr) {
		return isRawDanger;
	}
	SFleeState& fs = UseFleeState();
	if (!isRawDanger) {
		fs.excluded.clear();  // nothing to leave out
		fs.wasHolding = false;
		fs.isForce = false;  // a hit's re-check: nothing to check
		fleeReach->OnDangerCheck(fs, units, false, false, frame);
		return false;
	}
	if (frame >= fs.havenFrame + FRAMES_PER_SEC) {
		fs.haven = GetFleeHaven();
		fs.havenFrame = frame;
	}
	const AIFloat3& goal = (target != nullptr) ? target->GetPos() : position;
	fleeReach->Evaluate(fs, units, goal, fs.haven, fleeReach->GetConfig().pollFrames, frame);
	if (!fs.IsHolding()) {
		fleeReach->OnDangerCheck(fs, units, true, true, frame);
		return true;
	}
	isFleeExclOn = true;
	const bool isDanger = IsInDanger(frame, fleeShare);
	fleeReach->OnDangerCheck(fs, units, true, isDanger, frame);
	if (!fleeReach->IsOn()) {
		isFleeExclOn = false;  // log mode: counted, not applied
		IsInDanger(frame, fleeShare);  // endangered and the path ahead as without it
		return true;
	}
	return isDanger;
}

bool CRaidTask::PollFlee(int frame)
{
	CFleeReach* fleeReach = GetActiveFleeReach();
	if ((fleeReach == nullptr) || (leader == nullptr) || units.empty() || (frame < fleeFrame)) {
		return false;
	}
	SFleeState& fs = UseFleeState();
	if (!fs.isForce && (frame < fs.pollFrame + fleeReach->GetConfig().pollFrames)) {
		return false;
	}
	fs.pollFrame = frame;
	fleeReach->AddPoll();
	const bool wasDanger = fs.lastDanger;
	return (IsFleeDanger(frame, GetMilitaryMgr()->GetRaidFleeShare()) && !wasDanger)
		|| std::any_of(units.begin(), units.end(), [this, frame](CCircuitUnit* unit) { return IsStintWarned(unit, frame); });
}

float CRaidTask::GetFleeKeepExcl(const CEnemyInfo* enemy, const AIFloat3& ePos, bool isTargetPick) const
{
	if (!isFleeExclOn || (fleeState == nullptr) || !fleeState->IsHolding() || (leader == nullptr)) {
		return 0.f;
	}
	// Our firing spot: our range short of it on our way in. We hold it until the target dies at the group's dps
	CCircuitAI* circuit = manager->GetCircuit();
	const AIFloat3& pos = leader->GetPos(circuit->GetLastFrame());
	const float range = leader->GetCircuitDef()->GetMaxRange();
	const float dist = pos.distance2D(ePos);
	const AIFloat3 spot = (dist > range) ? AIFloat3(ePos + (pos - ePos) * (range / dist)) : pos;
	float dps = 0.f;
	for (CCircuitUnit* unit : units) {
		dps += unit->GetCircuitDef()->GetDps();
	}
	// Its health is read in LOS only: out of it, at least its type's full health (the last reading may be old)
	const CCircuitDef* edef = enemy->GetCircuitDef();
	if (!enemy->IsInLOS() && (edef == nullptr)) {
		return 0.f;
	}
	const float health = enemy->IsInLOS() ? enemy->GetHealth() : std::max(enemy->GetHealth(), edef->GetHealth());
	const float arrive = std::max(dist - range, 0.f) / std::max(fleeState->speed, 1.f);
	const float kill = (dps > 0.f) ? health / dps : fleemath::NEVER;
	return GetMilitaryMgr()->GetFleeReach()->GetExclThreatAtSpot(*fleeState, leader, ePos, spot,
			arrive + kill + fleeState->tau, isTargetPick);
}

bool CRaidTask::IsFleeLapse() const
{
	const CFleeReach* fleeReach = GetActiveFleeReach();
	return (fleeReach != nullptr) && fleeReach->IsOn() && (fleeState != nullptr) && fleeState->isLapsed;
}

bool CRaidTask::IsSoftFlee() const
{
	return IsFleeLapse() && GetActiveFleeReach()->GetConfig().isSoftFlee;
}

void CRaidTask::MoveEscape(int frame)
{
	CCircuitAI* circuit = manager->GetCircuit();
	const AIFloat3 dest = GetMilitaryMgr()->GetFleeReach()->GetEscapePos(*fleeState, leader->GetPos(frame));
	if (!utils::is_valid(dest)) {
		return;
	}
	for (CCircuitUnit* unit : units) {
		if (unit->Blocker() != nullptr) {
			continue;
		}
		unit->GetTravelAct()->StateWait();
		TRY_UNIT(circuit, unit,
			unit->CmdMoveTo(dest, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, frame + FRAMES_PER_SEC * 60);
			unit->CmdWantedSpeed(NO_SPEED_LIMIT);
		)
	}
}

bool CRaidTask::IsFleeQueryPending() const
{
	if (fleeQueryId < 0) {
		return false;
	}
	const auto it = pathQueries.find(leader);
	return (it != pathQueries.end()) && (it->second != nullptr) && (it->second->GetId() == fleeQueryId)
			&& !it->second->IsLost();  // dropped by a pathfinder handover: its callback never comes
}

void CRaidTask::ApplyFleePath(const CQueryPathSingle* query)
{
	// Keep the raid destination in 'position': once the escape ends, FallbackRaid re-checks it
	// (and picks another if it is dangerous) instead of the group walking all the way home
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	if (frame >= fleeFrame) {
		return;  // late result: the escape is over and the group may have engaged again, don't drag it home
	}
	pPath = query->GetPathInfo();
	if (pPath->posPath.empty()) {
		// No way out found: fall back to the straight move to the haven (or base)
		for (CCircuitUnit* unit : units) {
			if (unit->Blocker() != nullptr) {
				continue;
			}
			unit->GetTravelAct()->StateWait();
			TRY_UNIT(circuit, unit,
				unit->CmdMoveTo(fleeDest, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, frame + FRAMES_PER_SEC * 60);
				unit->CmdWantedSpeed(NO_SPEED_LIMIT);
			)
		}
		return;
	}
	ActivePath();
}

} // namespace circuit
