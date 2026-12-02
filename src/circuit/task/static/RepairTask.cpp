/*
 * RepairTask.cpp
 *
 *  Created on: Mar 30, 2015
 *      Author: rlcevg
 */

#include "task/static/RepairTask.h"
#include "task/TaskManager.h"
#include "task/IdleTask.h"
#include "module/BuilderManager.h"
#include "module/EconomyManager.h"
#include "module/FactoryManager.h"
#include "unit/action/DGunAction.h"
#include "CircuitAI.h"
#include "util/Utils.h"

#include "spring/SpringCallback.h"

#include "AISCommands.h"
#include "Feature.h"

namespace circuit {

using namespace springai;

// Whether a static builder can repair the target from where it stands: its build distance to the target's edge,
// as the engine measures it. The task's position is the target's spot when the job began, not the builder's
static bool IsInReach(CCircuitUnit* unit, CAllyUnit* target, int frame)
{
	const float reach = unit->GetCircuitDef()->GetBuildDistance() + target->GetCircuitDef()->GetRadius();
	return unit->GetPos(frame).SqDistance2D(target->GetPos(frame)) <= SQUARE(reach);
}

CSRepairTask::CSRepairTask(ITaskManager* mgr, Priority priority, CAllyUnit* target, int timeout)
		: IRepairTask(mgr, priority, Type::FACTORY, target, timeout)
{
}

CSRepairTask::~CSRepairTask()
{
}

void CSRepairTask::AssignTo(CCircuitUnit* unit)
{
	IUnitTask::AssignTo(unit);

	CCircuitAI* circuit = manager->GetCircuit();
	ShowAssignee(unit);
	if (!utils::is_valid(position)) {
		position = unit->GetPos(circuit->GetLastFrame());
	}

	if (unit->HasDGun()) {
		unit->PushDGunAct(new CDGunAction(unit, unit->GetDGunRange()));
	}
}

void CSRepairTask::Start(CCircuitUnit* unit)
{
	IRepairTask::Start(unit);
	if (targetId != -1) {
		Execute(unit);
	}
}

void CSRepairTask::Update()
{
	CCircuitAI* circuit = manager->GetCircuit();
	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	if (economyMgr->GetAvgMetalIncome() < savedIncome * 0.6f) {
		manager->AbortTask(this);
	} else if ((++updCount % 4 == 0) && !units.empty()) {
		const int frame = circuit->GetLastFrame();
		CAllyUnit* repTarget = circuit->GetFriendlyUnit(targetId);
		if (repTarget == nullptr) {
			manager->AbortTask(this);
			return;
		}
		// Measured from each nano, not from where the target stood when the job began: a target that left a nano's
		// reach frees that nano. Jobs are taken at 0.9 of the range, so a target on the edge doesn't flip it
		decltype(units) outUnits;
		for (CCircuitUnit* unit : units) {
			if (!IsInReach(unit, repTarget, frame)) {
				outUnits.insert(unit);
			}
		}
		if (outUnits.size() == units.size()) {
			manager->AbortTask(this);
			return;
		}
		for (CCircuitUnit* unit : outUnits) {
			manager->AssignTask(unit, manager->GetIdleTask());
		}
		// nano.repair_first: the job order of CFactoryManager::PickAssistJob, looked at again from the first nano. A frame
		// gives way to what comes before it; a repair only while it's under fire (to a frame or a repair not under fire),
		// so two repairs never trade places as their lost health shrinks, and a frame never takes over from a frame
		CFactoryManager* factoryMgr = circuit->GetFactoryManager();
		const bool isFrame = repTarget->GetUnit()->IsBeingBuilt();
		if (!isFrame && !factoryMgr->IsRepairSlow(repTarget)) {
			return;
		}
		using Kind = CFactoryManager::SAssistJob::Kind;
		CCircuitUnit* nano = *units.begin();
		const CFactoryManager::SAssistJob job = factoryMgr->PickAssistJob(nano);
		const bool isMove = isFrame
				? ((job.kind == Kind::REPAIR) || (job.kind == Kind::RECLAIM))
				: ((job.kind == Kind::FRAME) || ((job.kind == Kind::REPAIR) && !job.isSlow));
		if (!isMove) {
			return;
		}
		IBuilderTask* task = factoryMgr->EnqueueAssist(job, nano);
		decltype(units) tmpUnits = units;
		for (CCircuitUnit* unit : tmpUnits) {
			// Only the nanos that reach the new job (the scan was round the first one); the rest look again
			const bool isReach = (job.target == nullptr)
					|| ((job.target != unit) && IsInReach(unit, job.target, frame));  // a nano can't repair itself
			manager->AssignTask(unit, isReach ? static_cast<IUnitTask*>(task) : manager->GetIdleTask());
		}
		manager->AbortTask(this);
	}
}

void CSRepairTask::Finish()
{
	CCircuitAI* circuit = manager->GetCircuit();
	for (CCircuitUnit* unit : units) {
		TRY_UNIT(circuit, unit,
			unit->CmdPriority(0);
			unit->GetUnit()->PatrolTo(unit->GetPos(circuit->GetLastFrame()), UNIT_COMMAND_OPTION_SHIFT_KEY);  // not the target's spot
		)
	}

	IRepairTask::Finish();
}

void CSRepairTask::OnUnitIdle(CCircuitUnit* unit)
{
	manager->DoneTask(this);
}

void CSRepairTask::OnUnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker)
{
	// TODO: Terraform attacker into dust
}

} // namespace circuit
