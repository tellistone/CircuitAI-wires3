/*
 * TaskManager.h
 *
 *  Created on: Feb 1, 2015
 *      Author: rlcevg
 */

#ifndef SRC_CIRCUIT_TASK_TASKMANAGER_H_
#define SRC_CIRCUIT_TASK_TASKMANAGER_H_

#include <source_location>

namespace circuit {

class IUnitTask;
class CCircuitAI;
class CCircuitUnit;
class CNilTask;
class CIdleTask;
class CPlayerTask;

class ITaskManager {
protected:
	ITaskManager();
public:
	virtual ~ITaskManager();

	virtual CCircuitAI* GetCircuit() = 0;

	// With debug_log on, a unit taken off its retreat by anything else is logged ("RETREAT taken"), naming the caller
	void AssignTask(CCircuitUnit* unit, IUnitTask* task,
			const std::source_location& caller = std::source_location::current());
	void AssignTask(CCircuitUnit* unit);
	virtual IUnitTask* MakeTask(CCircuitUnit*) = 0;
	virtual void AbortTask(IUnitTask* task) = 0;
	virtual void DoneTask(IUnitTask* task) = 0;
	virtual void FallbackTask(CCircuitUnit* unit) = 0;

	void AddMetalPull(CCircuitUnit* unit);
	void DelMetalPull(CCircuitUnit* unit);
	void DelMetalPull(float value) { metalPull -= value; }
	float GetMetalPull() const { return metalPull; }

	void Init();
	CIdleTask* GetIdleTask() const { return idleTask; }

	void AssignPlayerTask(CCircuitUnit* unit);

	// A dead task off its manager's update list, released (deleted). Its units went to the idle task when it stopped;
	// one of ours still on it would read freed memory at its next event and crash the game, so it is logged ("TASK
	// orphan") and moved to our idle task first
	void ReleaseDeadTask(IUnitTask* task);

protected:
	CNilTask* nilTask;
	CIdleTask* idleTask;
	CPlayerTask* playerTask;

	float metalPull;
};

} // namespace circuit

#endif // SRC_CIRCUIT_TASK_TASKMANAGER_H_
