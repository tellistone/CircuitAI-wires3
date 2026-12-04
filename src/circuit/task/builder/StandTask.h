/*
 * StandTask.h
 *
 *  Created on: Jul 13, 2016
 *      Author: rlcevg
 */

#ifndef SRC_CIRCUIT_TASK_BUILDER_STANDTASK_H_
#define SRC_CIRCUIT_TASK_BUILDER_STANDTASK_H_

#include "task/builder/BuilderTask.h"

namespace circuit {

/*
 * quota.raid_defence: the called commander stands at a spot between its site and the raid (CBuilderManager::
 * MakeSiegeTask is its only maker), on a short patrol from that spot: it fights what comes, and repairs and reclaims
 * in reach.
 * It ends once the call does or its spot moves (Update): Reevaluate keeps a builder that stands at its job, and the
 * timeout counts only while nobody is on it
 */
class CBStandTask: public IBuilderTask {
public:
	CBStandTask(ITaskManager* mgr, Priority priority, const springai::AIFloat3& spot, int timeout);
	virtual ~CBStandTask();

	virtual bool CanAssignTo(CCircuitUnit* unit) const override;
	virtual void AssignTo(CCircuitUnit* unit) override;
	virtual void RemoveAssignee(CCircuitUnit* unit) override;

	virtual void Stop(bool done) override;
	virtual void Update() override;

protected:
	// Its spot faces the raid, so threat there is expected: reachable is enough (the walk's route still avoids threat)
	virtual bool IsReachable(CCircuitUnit* unit, const springai::AIFloat3& endPos) override;
	virtual void Execute(CCircuitUnit* unit) override;

public:
	virtual void OnUnitIdle(CCircuitUnit* unit) override;
};

} // namespace circuit

#endif // SRC_CIRCUIT_TASK_BUILDER_STANDTASK_H_
