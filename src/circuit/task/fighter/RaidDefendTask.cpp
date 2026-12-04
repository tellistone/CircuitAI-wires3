/*
 * RaidDefendTask.cpp
 *
 *  Created on: Nov 27, 2026
 *      Author: Claude
 */

#include "task/fighter/RaidDefendTask.h"
#include "module/MilitaryManager.h"
#include "module/Protect.h"
#include "unit/action/TravelAction.h"
#include "unit/enemy/EnemyUnit.h"
#include "unit/CircuitUnit.h"
#include "CircuitAI.h"
#include "util/Utils.h"

namespace circuit {

using namespace springai;

static constexpr float NEW_GOAL_DIST = 200.f;  // a goal moved this far: the next update decides again

CRaidDefendTask::CRaidDefendTask(ITaskManager* mgr, float powerMod)
		: CRaidTask(mgr, FightType::RAID_DEFEND, 0.f, powerMod)
{
}

CRaidDefendTask::~CRaidDefendTask()
{
}

bool CRaidDefendTask::CanAssignTo(CCircuitUnit* unit) const
{
	const int frame = manager->GetCircuit()->GetLastFrame();
	if ((leader->GetPos(frame).SqDistance2D(unit->GetPos(frame)) > SQUARE(1000.f))
		|| !IsOnFightTask(unit, FightType::RAID_DEFEND))
	{
		return false;
	}
	// A merge: two groups of one body, or committed to the same protect ward, become one
	CMilitaryManager* militaryMgr = GetMilitaryMgr();
	const CRaidDefendTask* group = static_cast<const CRaidDefendTask*>(unit->GetTask());
	return (group->GetLeader() == unit) && !militaryMgr->IsScouting(unit)
			&& IsMoveCompatible(unit, militaryMgr->GetAttackMerge().speedRatio) && IsSpeedSpreadOk(unit)
			&& ((group->GetOrder().body == order.body) || militaryMgr->GetProtect()->IsSameCommit(this, group));
}

void CRaidDefendTask::Update()
{
	CRaidTask::Update();
	CCircuitAI* circuit = manager->GetCircuit();
	if (circuit->IsDebugLog() && !IsDead() && (leader != nullptr)) {
		TallyTime(circuit->GetLastFrame());
	}
}

void CRaidDefendTask::TallyTime(int frame)
{
	// RAIDDEF groups: what it does now, for the time since its last sample, en route to its goal or there; how far its
	// leader got against the group's pace, toward the goal and toward its move destination
	using Doing = CRaidDefence::Doing;
	const AIFloat3& pos = leader->GetPos(frame);
	float routeLen = 0.f, routeStraight = 0.f;  // a new route to walk: its length against the straight line
	if ((pPath.get() != tallyPath) && (pPath->posPath.size() > 2)) {
		const F3Vec& route = pPath->posPath;
		for (size_t i = 1; i < route.size(); ++i) {
			routeLen += route[i - 1].distance2D(route[i]);
		}
		routeStraight = route.front().distance2D(route.back());
	}
	tallyPath = pPath.get();
	if ((leader == tallyLeader) && (frame - tallyFrame <= FRAMES_PER_SEC * 2) && utils::is_valid(order.goal)) {
		const Doing doing = (frame < fleeFrame) ? Doing::FLEE
				: (State::REGROUP == state) ? Doing::REGROUP
				: (target != nullptr) ? Doing::ENGAGE
				: isParked ? Doing::PARK
				: leader->GetTravelAct()->IsActive() ? Doing::MOVE : Doing::STAND;
		const float sec = float(frame - tallyFrame) / FRAMES_PER_SEC;
		GetMilitaryMgr()->GetRaidDefence()->AddGroupTime({
				pos.SqDistance2D(order.goal) > SQUARE(CRaidDefence::FIGHT_RADIUS), order.raidId >= 0, doing,
				sec * units.size(), lowestSpeed * sec, tallyPos.distance2D(pos),
				tallyPos.distance2D(order.goal) - pos.distance2D(order.goal),
				tallyPos.distance2D(tallyDest) - pos.distance2D(tallyDest), routeLen, routeStraight});
	}
	tallyFrame = frame;
	tallyLeader = leader;
	tallyPos = pos;
	tallyDest = position;
}

void CRaidDefendTask::OnUnitIdle(CCircuitUnit* unit)
{
	ISquadTask::OnUnitIdle(unit);  // not the raid's: no random destination
	if (units.find(unit) != units.end()) {
		Start(unit);
	}
}

void CRaidDefendTask::SetOrder(const CRaidDefence::SOrder& value)
{
	const bool isNew = (value.body != order.body) || (value.raidId != order.raidId) || (value.isFight != order.isFight)
			|| (value.goal.SqDistance2D(order.goal) > SQUARE(NEW_GOAL_DIST));
	order = value;
	if (isNew) {  // decide at the next update, not a second later
		lastTouched = std::min(lastTouched, manager->GetCircuit()->GetLastFrame() - FRAMES_PER_SEC);
	}
}

float CRaidDefendTask::GetPlanBoost(const AIFloat3& pos) const
{
	return (pos.SqDistance2D(order.goal) <= SQUARE(CRaidDefence::FIGHT_RADIUS)) ? order.boost : 1.f;
}

ISquadTask* CRaidDefendTask::GetRaidMergeTask()
{
	// A new recruit starts alone: while waiting, merge often (there are few defence groups)
	return isParked ? GetMergeTask(MERGE_PARK_UPDATES) : GetMergeTask();
}

bool CRaidDefendTask::IsTargetAllowed(const CEnemyInfo* enemy, bool isZone, bool isCurrent) const
{
	if (isZone) {
		return true;  // quota.protect: committed to its ward's fight
	}
	if (GetMilitaryMgr()->GetRaidDefence()->IsRaidMember(order.raidId, enemy->GetId())) {
		return true;  // the enemy group the plan sent it against
	}
	// In contact: it fights back wherever it is (the current target a little farther, so it isn't dropped at the edge)
	const float contact = (leader->GetCircuitDef()->GetMaxRange() + CONTACT_SLACK) * (isCurrent ? TARGET_KEEP : 1.f);
	return leader->GetPos(manager->GetCircuit()->GetLastFrame()).SqDistance2D(enemy->GetPos()) <= SQUARE(contact);
}

bool CRaidDefendTask::IsPreferredTarget(const CEnemyInfo* enemy, const CCircuitDef* edef) const
{
	return CRaidTask::IsPreferredTarget(enemy, edef)
			|| GetMilitaryMgr()->GetRaidDefence()->IsRecentAttacker(enemy->GetId(), manager->GetCircuit()->GetLastFrame());
}

float CRaidDefendTask::GetLeadSec() const
{
	return GetMilitaryMgr()->GetRaidDefence()->GetConfig().leadSec;
}

float CRaidDefendTask::GetUnitPowerMod(const CCircuitDef* cdef) const
{
	return GetMilitaryMgr()->GetRaidDefence()->GetUnitPowerMod(cdef);
}

void CRaidDefendTask::OnNoTarget(bool isContestedAllowed)
{
	// quota.protect: committed with nothing to hunt, head for the ward's goal as a raid does; else wait at the plan's
	// goal (none yet: where it is, till the next second)
	if (IsProtecting()) {
		FallbackRaid(false);
		return;
	}
	const int frame = manager->GetCircuit()->GetLastFrame();
	WaitAt(frame, utils::is_valid(order.goal) ? order.goal : leader->GetPos(frame));
}

AIFloat3 CRaidDefendTask::GetFleeHaven() const
{
	// The nearest fire sack nearer than the raid's haven with no more threat there (not past the raid), and not one it
	// stands in (Flee: no escape there); else the raid's haven
	const AIFloat3 haven = CRaidTask::GetFleeHaven();
	const AIFloat3& pos = leader->GetPos(manager->GetCircuit()->GetLastFrame());
	const float havenThreat = GetTaskThreatAt(leader, haven);
	static F3Vec sacks;  // NOTE: micro-opt
	sacks.clear();
	GetMilitaryMgr()->GetRaidDefence()->FillFleeSpots(sacks);
	AIFloat3 best = haven;
	float minSqDist = pos.SqDistance2D(haven);
	for (const AIFloat3& sack : sacks) {
		const float sqDist = pos.SqDistance2D(sack);
		if ((sqDist >= SQUARE(FLEE_HOME_DIST)) && (sqDist < minSqDist) && (GetTaskThreatAt(leader, sack) <= havenThreat)) {
			minSqDist = sqDist;
			best = sack;
		}
	}
	return best;
}

} // namespace circuit
