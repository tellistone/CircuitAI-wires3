/*
 * RaidDefendTask.h
 *
 *  Created on: Nov 27, 2026
 *      Author: Claude
 */

#ifndef SRC_CIRCUIT_TASK_FIGHTER_RAIDDEFENDTASK_H_
#define SRC_CIRCUIT_TASK_FIGHTER_RAIDDEFENDTASK_H_

#include "task/fighter/RaidTask.h"
#include "module/RaidDefence.h"

namespace circuit {

/*
 * A raid group that defends our ground (quota.raid_defence). The plan (CRaidDefence) gives it an order each second:
 * where to go, which enemy group it may attack, and whether the fight is the plan's. How it moves and fights stays the
 * raid group's own: threat-aware routes under its strength, target pick and fight check, flee grace, scoots, regroup,
 * firing spots. Its hooks (CRaidTask):
 * - merges only with defence groups of the same body (a post's pickets, a detachment) or the same protect commit, their
 *   leaders within merge_dist, checked every MERGE_UPDATES updates, waiting or moving: within FIGHT_RADIUS when both
 *   are calm, else on our ground with a safe line; never in a raid rally, never chases a bigger group. A member counts
 *   in the group's strength (its fights, and the plan's count) only within merge_count_dist of the leader, so a merge
 *   doesn't count units that haven't reached the fight
 * - targets: the members of the enemy group its order names, and anything it is in contact with (the fight where it
 *   stands: within the longer of our range and its own, at most our sight, + CONTACT_SLACK, so one outranging us is
 *   fought back); any in its protect ward's zone. A scout's group takes none
 * - preferred targets: the raid's, and enemies that hit our mexes, constructors or factories in the last 5 s
 * - escape: off in a fight the plan ordered (an attack, the hold at a fire sack that holds), unless committed to a ward;
 *   else it runs to the nearest fire sack short of the raid's haven with no more threat than there, else that haven
 * - it judges a fight with the strength the plan counts (GetPlanBoost): a detachment, within FIGHT_RADIUS of its goal,
 *   its body and the site's pickets there, the turret cover, the anchored riots and commander; any group, within
 *   SHARE_FULL_DIST of its leader, its partners (CRaidDefence::GetShareBoosts)
 * - no contested-cluster routes, no roaming: with nothing to hunt it waits at its goal (CRaidTask::WaitAt). Committed
 *   to a commander ward by quota.protect: the raid's way to the ward's goal
 */
class CRaidDefendTask: public CRaidTask {
public:
	CRaidDefendTask(ITaskManager* mgr, float powerMod);
	virtual ~CRaidDefendTask();

	// Merges only (CheckMergeTask asks with the other group's leader): it leads a defence group of the same body that
	// moves like ours
	virtual bool CanAssignTo(CCircuitUnit* unit) const override;
	virtual void OnUnitIdle(CCircuitUnit* unit) override;
	virtual bool IsRallyCompatible(CCircuitUnit* unit) const override { return false; }  // never in a raid rally

	void SetOrder(const CRaidDefence::SOrder& value);  // CRaidDefence, each second
	const CRaidDefence::SOrder& GetOrder() const { return order; }
	// Its order's boost within FIGHT_RADIUS of the goal, or its share boost within SHARE_FULL_DIST of its leader, the
	// larger; else 1 (CMilitaryManager::GetCommitBoost)
	float GetPlanBoost(const springai::AIFloat3& pos) const;

protected:
	virtual bool HasRoom() const override { return false; }  // units join only by the plan (recruits, merges)
	virtual ISquadTask* GetRaidMergeTask() override;  // every MERGE_UPDATES, wherever it stands
	virtual bool IsSafeMergeLine(const ISquadTask* host) const override;
	virtual bool IsChaseAllowed() const override { return false; }
	virtual bool IsEscapeOff() const override { return order.isFight && !IsCommitted(); }
	virtual bool IsTargetAllowed(const CEnemyInfo* enemy, bool isZone, bool isCurrent) const override;
	virtual bool IsPreferredTarget(const CEnemyInfo* enemy, const CCircuitDef* edef, bool isTurretMode) const override;
	virtual bool IsContestedAllowed() const override { return false; }
	virtual bool IsMoveAtOnce() const override;  // quota.raid_defence.move_at_once
	virtual float GetRepathDist() const override;  // quota.raid_defence.repath_dist
	virtual float GetLeadSec() const override;  // quota.raid_defence.lead_sec
	virtual springai::AIFloat3 GetLeadPos(const CEnemyInfo* enemy, const springai::AIFloat3& from,
			float speed) const override;
	virtual void OnNoTarget(bool isContestedAllowed) override;
	virtual springai::AIFloat3 GetFleeHaven() const override;
	virtual float GetUnitPowerMod(CCircuitUnit* unit) const override;

private:
	static constexpr int MERGE_UPDATES = 4;  // merges are checked this often

	CRaidDefence::SOrder order;
	bool isInterposed = false;  // its leader came within INTERPOSE_DIST of its goal since sent against its raid
};

} // namespace circuit

#endif // SRC_CIRCUIT_TASK_FIGHTER_RAIDDEFENDTASK_H_
