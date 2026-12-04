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
 * - merges only with defence groups of the same body (the main body, a detachment) or the same protect commit, checked
 *   every MERGE_PARK_UPDATES updates while it waits; never in a raid rally, never chases a bigger group
 * - targets: the members of the enemy group its order names, and anything it is in contact with (the fight where it
 *   stands); any in its protect ward's zone. A scout's group takes none
 * - preferred targets: the raid's, and enemies that hit our mexes, constructors or factories in the last 5 s
 * - escape: off in a fight the plan ordered (an attack, the hold at a fire sack that holds), unless committed to a ward;
 *   else it runs to the nearest fire sack short of the raid's haven with no more threat than there, else that haven
 * - within FIGHT_RADIUS of its goal it judges with the strength the plan counts there (GetPlanBoost: the body there,
 *   the turret cover, the anchored riots and commander)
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
	virtual void Update() override;
	virtual void OnUnitIdle(CCircuitUnit* unit) override;
	virtual bool IsRallyCompatible(CCircuitUnit* unit) const override { return false; }  // never in a raid rally

	void SetOrder(const CRaidDefence::SOrder& value);  // CRaidDefence, each second
	const CRaidDefence::SOrder& GetOrder() const { return order; }
	// Its order's boost within FIGHT_RADIUS of the goal, else 1 (CMilitaryManager::GetCommitBoost)
	float GetPlanBoost(const springai::AIFloat3& pos) const;

protected:
	virtual bool HasRoom() const override { return false; }  // units join only by the plan (recruits, merges)
	virtual ISquadTask* GetRaidMergeTask() override;
	virtual bool IsChaseAllowed() const override { return false; }
	virtual bool IsEscapeOff() const override { return order.isFight && !IsCommitted(); }
	virtual bool IsTargetAllowed(const CEnemyInfo* enemy, bool isZone, bool isCurrent) const override;
	virtual bool IsPreferredTarget(const CEnemyInfo* enemy, const CCircuitDef* edef) const override;
	virtual bool IsContestedAllowed() const override { return false; }
	virtual float GetLeadSec() const override;  // quota.raid_defence.lead_sec
	virtual void OnNoTarget(bool isContestedAllowed) override;
	virtual springai::AIFloat3 GetFleeHaven() const override;
	virtual float GetUnitPowerMod(const CCircuitDef* cdef) const override;

private:
	static constexpr float CONTACT_SLACK = 100.f;  // in contact: within the leader's range + this
	static constexpr float TARGET_KEEP = 1.25f;  // the current target in contact is kept out to this x that reach
	static constexpr int MERGE_PARK_UPDATES = 4;  // while it waits, merges are checked this often (new recruits)

	CRaidDefence::SOrder order;
	// RAIDDEF groups (debug log): the last sample of what it does (TallyTime)
	void TallyTime(int frame);
	int tallyFrame = -1;
	CCircuitUnit* tallyLeader = nullptr;
	springai::AIFloat3 tallyPos;
	springai::AIFloat3 tallyEnd = -RgtVector;  // the end and the carrot of the route its leader walked
	springai::AIFloat3 tallyCarrot = -RgtVector;
	bool tallyFight = false;
	const PathInfo* tallyPath = nullptr;
};

} // namespace circuit

#endif // SRC_CIRCUIT_TASK_FIGHTER_RAIDDEFENDTASK_H_
