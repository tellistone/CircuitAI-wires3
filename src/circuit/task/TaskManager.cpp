/*
 * TaskManager.cpp
 *
 *  Created on: Feb 1, 2015
 *      Author: rlcevg
 */

#include "task/TaskManager.h"
#include "task/NilTask.h"
#include "task/IdleTask.h"
#include "task/PlayerTask.h"
#include "task/builder/BuilderTask.h"
#include "task/fighter/FighterTask.h"
#include "unit/CircuitUnit.h"
#include "CircuitAI.h"
#include "util/Utils.h"

#include "Log.h"

namespace circuit {

ITaskManager::ITaskManager()
		: nilTask(nullptr)
		, idleTask(nullptr)
		, playerTask(nullptr)
		, metalPull(0.f)
{
}

ITaskManager::~ITaskManager()
{
	delete nilTask;
	delete idleTask;
	delete playerTask;
}

void ITaskManager::AssignTask(CCircuitUnit* unit, IUnitTask* task, const std::source_location& caller)
{
	IUnitTask* oldTask = unit->GetTask();
	CCircuitAI* circuit = GetCircuit();
	if (circuit->IsDebugLog() && (oldTask->GetType() == IUnitTask::Type::RETREAT)
		&& (task->GetType() != IUnitTask::Type::RETREAT))
	{
		const char* file = caller.file_name();
		for (const char* c = file; *c != '\0'; ++c) {
			if ((*c == '/') || (*c == '\\')) {
				file = c + 1;
			}
		}
		const int fightType = (task->GetType() == IUnitTask::Type::FIGHTER)
				? static_cast<int>(static_cast<IFighterTask*>(task)->GetFightType()) : -1;
		circuit->DLOG("RETREAT taken: %s #%i at %.2f health -> task type %i, fight type %i, by %s:%u",
				unit->GetCircuitDef()->GetDef()->GetName(), unit->GetId(), unit->GetHealthPercent(),
				static_cast<int>(task->GetType()), fightType, file, static_cast<unsigned>(caller.line()));
	}
	oldTask->RemoveAssignee(unit);
	task->AssignTo(unit);
	task->Start(unit);
}

void ITaskManager::AssignTask(CCircuitUnit* unit)
{
	IUnitTask* task = MakeTask(unit);
	if (task != nullptr) {
		task->AssignTo(unit);
	}
}

void ITaskManager::ReleaseDeadTask(IUnitTask* task)
{
	CCircuitAI* circuit = GetCircuit();
	for (const auto& kv : circuit->GetTeamUnits()) {
		CCircuitUnit* unit = kv.second;
		if (unit->GetTask() != task) {
			continue;
		}
		// Its kind (IUnitTask::Type) and subtype (BuildType, FightType), and whether it still lists the unit: not listed,
		// the unit's pointer outlived its removal; listed, the unit joined it after it stopped
		const int kind = static_cast<int>(task->GetType());
		const int sub = (task->GetType() == IUnitTask::Type::BUILDER)
				? static_cast<int>(static_cast<IBuilderTask*>(task)->GetBuildType())
				: (task->GetType() == IUnitTask::Type::FIGHTER)
						? static_cast<int>(static_cast<IFighterTask*>(task)->GetFightType()) : -1;
		const bool isListed = (task->GetAssignees().find(unit) != task->GetAssignees().end());
		circuit->LOG("TASK orphan | %s | id: %i | frame: %i | task type %i.%i, %s | moved to the idle task",
				unit->GetCircuitDef()->GetDef()->GetName(), unit->GetId(), circuit->GetLastFrame(), kind, sub,
				isListed ? "listed" : "not listed");
		unit->Clear();
		idleTask->AssignTo(unit);
	}
	task->ClearRelease();
}

void ITaskManager::AddMetalPull(CCircuitUnit* unit)
{
	metalPull += unit->GetBuildSpeed();
}

void ITaskManager::DelMetalPull(CCircuitUnit* unit)
{
	metalPull -= unit->GetBuildSpeed();
}

void ITaskManager::Init()
{
	nilTask = new CNilTask(this);
	idleTask = new CIdleTask(this);
	playerTask = new CPlayerTask(this);
}

void ITaskManager::AssignPlayerTask(CCircuitUnit* unit)
{
	AssignTask(unit, playerTask);
}

} // namespace circuit
