/*
 * MilitaryTask.h
 *
 *  Created on: Apr 10, 2020
 *      Author: rlcevg
 */

#ifndef SRC_CIRCUIT_TASK_BUILDER_COMBATTASK_H_
#define SRC_CIRCUIT_TASK_BUILDER_COMBATTASK_H_

#include "task/fighter/FighterTask.h"

namespace circuit {

class CCombatTask: public IFighterTask {
public:
	CCombatTask(ITaskManager* mgr, float powerMod);
	virtual ~CCombatTask();

	virtual void RemoveAssignee(CCircuitUnit* unit) override;

	virtual void Start(CCircuitUnit* unit) override;
	virtual void Update() override;

	// The builder retreat, as on a job (CBuilderManager::IsWorkerRetreat): not the army's, which fights on while the
	// target is in range
	virtual void OnUnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker) override;

protected:
	virtual CRetreatTask* EnqueueRetreat() override;  // the builder's retreat

private:
	void Execute(CCircuitUnit* unit);
	CEnemyInfo* FindTarget(CCircuitUnit* unit, const springai::AIFloat3& pos);
};

} // namespace circuit

#endif // SRC_CIRCUIT_TASK_BUILDER_COMBATTASK_H_
