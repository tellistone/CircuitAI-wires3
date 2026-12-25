/*
 * RaidDefendTask.cpp
 *
 *  Created on: Nov 27, 2026
 *      Author: Claude
 */

#include "task/fighter/RaidDefendTask.h"
#include "module/MilitaryManager.h"
#include "module/Protect.h"
#include "unit/enemy/EnemyUnit.h"
#include "unit/CircuitUnit.h"
#include "CircuitAI.h"
#include "util/Utils.h"

namespace circuit {

using namespace springai;

static constexpr float INTERPOSE_DIST = 300.f;  // the leader this near its goal: it stands there (may go for its raid)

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
	const float mergeDist = GetMilitaryMgr()->GetRaidDefence()->GetConfig().mergeDist;
	if ((leader->GetPos(frame).SqDistance2D(unit->GetPos(frame)) > SQUARE(mergeDist))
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

void CRaidDefendTask::OnUnitIdle(CCircuitUnit* unit)
{
	ISquadTask::OnUnitIdle(unit);  // not the raid's: no random destination
	if (units.find(unit) != units.end()) {
		Start(unit);
	}
}

void CRaidDefendTask::SetOrder(const CRaidDefence::SOrder& value)
{
	const bool isNewRaid = (value.body != order.body) || (value.raidId != order.raidId);
	const bool isNew = isNewRaid || (value.isFight != order.isFight)
			|| (value.goal.SqDistance2D(order.goal) > SQUARE(GetRepathDist()));  // the next update decides again
	order = value;
	const int frame = manager->GetCircuit()->GetLastFrame();
	if (isNew) {  // decide at the next update, not a second later
		lastTouched = std::min(lastTouched, frame - FRAMES_PER_SEC);
	}
	if (isNewRaid) {
		isInterposed = false;  // a new raid: between it and our statics first (a goal moving with its raid: no)
	}
	isInterposed = isInterposed || ((leader != nullptr) && utils::is_valid(order.goal)
			&& (leader->GetPos(frame).SqDistance2D(order.goal) <= SQUARE(INTERPOSE_DIST)));
}

float CRaidDefendTask::GetPlanBoost(const AIFloat3& pos) const
{
	// The plan's count at its goal, or its partners' near its leader (CRaidDefence::GetShareBoosts), the larger
	const float atGoal = (pos.SqDistance2D(order.goal) <= SQUARE(CRaidDefence::FIGHT_RADIUS)) ? order.boost : 1.f;
	const bool isNear = (leader != nullptr) && (pos.SqDistance2D(leader->GetPos(manager->GetCircuit()->GetLastFrame()))
			<= SQUARE(CRaidDefence::SHARE_FULL_DIST));
	return std::max(atGoal, isNear ? order.shareBoost : 1.f);
}

ISquadTask* CRaidDefendTask::GetRaidMergeTask()
{
	// Often, waiting or moving (there are few defence groups, and each that fights alone is weaker); IsSafeMergeLine
	// decides where, not the influence where it stands
	return (updCount % MERGE_UPDATES == 1) ? CheckMergeTask() : nullptr;
}

bool CRaidDefendTask::IsSafeMergeLine(const ISquadTask* host) const
{
	// Within FIGHT_RADIUS of the other's leader, both calm (no target, not fleeing, not committed): always; else on
	// our ground with a safe line to it. A group in a fight or running from one isn't merged into a state flip
	const int frame = manager->GetCircuit()->GetLastFrame();
	const bool isNear = leader->GetPos(frame).SqDistance2D(host->GetLeaderPos(frame))
			<= SQUARE(CRaidDefence::FIGHT_RADIUS);
	return (isNear && CRaidDefence::IsCalm(this, frame) && CRaidDefence::IsCalm(host, frame))
			|| (IsMergeSafe() && CRaidTask::IsSafeMergeLine(host));
}

bool CRaidDefendTask::IsTargetAllowed(const CEnemyInfo* enemy, bool isZone, bool isCurrent) const
{
	if (isZone) {
		return true;  // quota.protect: committed to its ward's fight
	}
	// The enemy group the plan sent it against: once it stood at its goal (between that raid and our statics), not on
	// the way there (quota.raid_defence.interpose_first; else at once)
	const CRaidDefence* raidDefence = GetMilitaryMgr()->GetRaidDefence();
	if ((isInterposed || !raidDefence->GetConfig().isInterposeFirst)
		&& raidDefence->IsRaidMember(order.raidId, enemy->GetId()))
	{
		return true;
	}
	return IsInContact(enemy, isCurrent);  // it fights back wherever it is
}

bool CRaidDefendTask::IsPreferredTarget(const CEnemyInfo* enemy, const CCircuitDef* edef, bool isTurretMode) const
{
	// Not a building with the raid_target attribute (a mex): it draws raids, and would draw a defender off the raid
	return ((isTurretMode || edef->IsMobile()) && CRaidTask::IsPreferredTarget(enemy, edef, isTurretMode))
			|| GetMilitaryMgr()->GetRaidDefence()->IsRecentAttacker(enemy->GetId(), manager->GetCircuit()->GetLastFrame());
}

float CRaidDefendTask::GetLeadSec() const
{
	return GetMilitaryMgr()->GetRaidDefence()->GetConfig().leadSec;
}

bool CRaidDefendTask::IsMoveAtOnce() const
{
	return GetMilitaryMgr()->GetRaidDefence()->GetConfig().isMoveAtOnce;
}

float CRaidDefendTask::GetRepathDist() const
{
	return GetMilitaryMgr()->GetRaidDefence()->GetConfig().repathDist;
}

AIFloat3 CRaidDefendTask::GetLeadPos(const CEnemyInfo* enemy, const AIFloat3& from, float speed) const
{
	// The plan's raid, far off: toward the plan's goal for it (between it and our statics) instead
	const CRaidDefence* raidDefence = GetMilitaryMgr()->GetRaidDefence();
	return raidDefence->IsRaidMember(order.raidId, enemy->GetId())
			? raidDefence->GetLeadPos(enemy, from, speed, order.goal)
			: raidDefence->GetLeadPos(enemy, from, speed);
}

float CRaidDefendTask::GetUnitPowerMod(CCircuitUnit* unit) const
{
	// Raid defence's measure; 0 for a member not yet within merge_count_dist of its leader
	const CRaidDefence* raidDefence = GetMilitaryMgr()->GetRaidDefence();
	const int frame = manager->GetCircuit()->GetLastFrame();
	const float countDist = raidDefence->GetConfig().mergeCountDist;
	const bool isNear = (leader == nullptr) || (unit == leader)
			|| (unit->GetPos(frame).SqDistance2D(leader->GetPos(frame)) <= SQUARE(countDist));
	return isNear ? raidDefence->GetUnitPowerMod(unit->GetCircuitDef()) : 0.f;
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
	const AIFloat3& pos = leader->GetPos(manager->GetCircuit()->GetLastFrame());
	const AIFloat3 haven = GetMilitaryMgr()->GetFleeRefuge(leader, GetTaskThreatAt(leader, pos), this);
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
