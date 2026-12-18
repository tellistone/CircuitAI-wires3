/*
 * ClusterRaidTask.h
 *
 *  Created on: Dec 18, 2026
 *      Author: Claude
 */

#ifndef SRC_CIRCUIT_TASK_FIGHTER_CLUSTERRAIDTASK_H_
#define SRC_CIRCUIT_TASK_FIGHTER_CLUSTERRAIDTASK_H_

#include "task/fighter/RaidTask.h"

#include <memory>

namespace circuit {

class CCluster;

/*
 * A cluster run as a raid group (quota.cluster, CClusterPlanner): a cluster whose units are all raiders and scouts,
 * outside our ground (the choke map's regions: not ours, nor contested with our buildings in it), holds its units here
 * instead of in a cluster attack; the cluster (CCluster: the planner's judgement, debug view and loans) stays. It is
 * the raid group, rule for rule (targets and preferences, when to engage, its escape and haven, firing spots with no
 * risky ones, scoots, roaming when it has nothing to hunt, quota.raid_* and the raid threat curves), but:
 * - CLUSTER, never RAID: no raid group merges into it or chases it, nor does the protect, set piece or rally take it;
 * - it takes units only from the planner, merges into no group, chases none, and never ends itself: the planner lends
 *   units in, releases them back to their squads (once no member is near an enemy, or it hunts nothing for
 *   release_sec) and ends it.
 */
class CClusterRaidTask: public CRaidTask {
public:
	// powerMod: as its units' raid groups judge threat (CClusterPlanner::StartRaid)
	CClusterRaidTask(ITaskManager* mgr, const std::shared_ptr<CCluster>& cluster, float powerMod);
	virtual ~CClusterRaidTask();

	virtual bool CanAssignTo(CCircuitUnit* unit) const override { return false; }  // the planner lends units in
	virtual void RemoveAssignee(CCircuitUnit* unit) override;
	virtual void Update() override;  // none while empty (a death or retreat took its last unit: the planner ends it)
	virtual bool IsClusterRaid() const override { return true; }

	CCluster* GetCluster() const { return cluster.get(); }

protected:
	virtual bool HasRoom() const override { return false; }
	virtual ISquadTask* GetRaidMergeTask() override { return nullptr; }
	virtual bool IsChaseAllowed() const override { return false; }

private:
	std::shared_ptr<CCluster> cluster;  // the planner's record (it outlives this task)
};

} // namespace circuit

#endif // SRC_CIRCUIT_TASK_FIGHTER_CLUSTERRAIDTASK_H_
