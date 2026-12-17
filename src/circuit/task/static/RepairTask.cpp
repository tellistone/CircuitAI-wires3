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

void CSRepairTask::Execute(CCircuitUnit* unit)
{
	// factory.json nano_guard: on a frame of its factory, guard the factory instead. The engine then helps each next
	// unit from its first frame, where a repair order ends with the unit and the next one waits on our idle pass and
	// pick (about 40 frames, as long as the typical job). Update ends the job once the frame is finished
	CCircuitAI* circuit = manager->GetCircuit();
	CCircuitUnit* fac = (targetId != -1) ? circuit->GetFactoryManager()->GetGuardFactory(unit, targetId) : nullptr;
	if (fac == nullptr) {
		IRepairTask::Execute(unit);
		return;
	}
	guardIds.insert(unit->GetId());
	TRY_UNIT(circuit, unit,
		unit->CmdPriority(ClampPriority());
		unit->GetUnit()->Guard(fac->GetUnit(), UNIT_CMD_OPTION, circuit->GetLastFrame() + FRAMES_PER_SEC * 60);
	)
}

void CSRepairTask::Update()
{
	CCircuitAI* circuit = manager->GetCircuit();
	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	if (economyMgr->GetAvgMetalIncome() < savedIncome * 0.6f) {
		manager->AbortTask(this);
	} else if ((++updCount % 4 == 0) && !units.empty()) {
		const int frame = circuit->GetLastFrame();
		// Refresh the friendly list before taking the target from it: AssistNext and PickAssistJob below refresh it too,
		// and a refresh deletes every CAllyUnit, so a pointer taken before a later refresh in this frame would dangle.
		// A refresh is once per frame, so the one here makes the rest no-ops
		circuit->UpdateFriendlyUnits();
		CAllyUnit* repTarget = circuit->GetFriendlyUnit(targetId);
		if (repTarget == nullptr) {
			manager->AbortTask(this);
			return;
		}
		// Measured from each nano, not from where the target stood when the job began: a target that left a nano's
		// reach frees that nano. Jobs are taken at 0.9 of the range, so a target on the edge doesn't flip it
		CFactoryManager* factoryMgr = circuit->GetFactoryManager();
		decltype(units) outUnits;
		for (CCircuitUnit* unit : units) {
			if (!IsInReach(unit, repTarget, frame)) {
				outUnits.insert(unit);
			}
		}
		const bool isAllOut = (outUnits.size() == units.size());
		if (isAllOut) {
			manager->AbortTask(this);
		} else {
			for (CCircuitUnit* unit : outUnits) {
				manager->AssignTask(unit, manager->GetIdleTask());
			}
		}
		for (CCircuitUnit* unit : outUnits) {
			factoryMgr->AssistNext(unit);  // at once, not after the idle pass's guard
		}
		if (isAllOut) {
			return;
		}
		// nano_guard: a guarding nano gets no idle event when its frame is finished (it goes on to the next one), so its
		// job ends here; it keeps guarding, and picks its next job at once (a repair, or the next frame: guard again)
		if (!guardIds.empty() && !repTarget->GetUnit()->IsBeingBuilt()) {
			const decltype(units) nanos = units;  // copy: DoneTask empties it
			manager->DoneTask(this);
			for (CCircuitUnit* nano : nanos) {
				factoryMgr->AssistNext(nano);
			}
			return;
		}

		// nano.repair_first: the job order of CFactoryManager::PickAssistJob, looked at again from the first nano. A frame
		// gives way to what comes before it; a repair only while it's under fire (to a frame or a repair not under fire),
		// so two repairs never trade places as their lost health shrinks, and a frame never takes over from a frame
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
			// Only the nanos that reach the new job (the scan was round the first one, which always does); the rest
			// keep working on this one
			if ((job.target == nullptr) || ((job.target != unit) && IsInReach(unit, job.target, frame))) {
				manager->AssignTask(unit, task);
			}
		}
		if (units.empty()) {
			manager->AbortTask(this);
		}
	}
}

void CSRepairTask::Finish()
{
	CCircuitAI* circuit = manager->GetCircuit();
	CFactoryManager* factoryMgr = circuit->GetFactoryManager();
	for (CCircuitUnit* unit : units) {
		// factory.json nano_guard: between jobs it guards its factory (at the priority of a job on its frame, high), not
		// a patrol on its own spot, which the engine often ends at once
		CCircuitUnit* fac = factoryMgr->GetIdleGuardFactory(unit);
		if (fac != nullptr) {
			TRY_UNIT(circuit, unit,
				unit->CmdPriority(2);
				unit->GetUnit()->Guard(fac->GetUnit(), 0, circuit->GetLastFrame() + FRAMES_PER_SEC * 60);
			)
			continue;
		}
		TRY_UNIT(circuit, unit,
			unit->CmdPriority(0);
			unit->GetUnit()->PatrolTo(unit->GetPos(circuit->GetLastFrame()), UNIT_COMMAND_OPTION_SHIFT_KEY);  // not the target's spot
		)
	}

	IRepairTask::Finish();
}

void CSRepairTask::OnUnitIdle(CCircuitUnit* unit)
{
	// Done (the target is whole or gone): its nanos take their next job now, not after the idle pass's 20-frame guard;
	// repairs now come between frames (nano.repair_first). Not on an order the engine refused, which would ask again
	// each frame
	CCircuitAI* circuit = manager->GetCircuit();
	CAllyUnit* repTarget = circuit->GetFriendlyUnit(targetId);
	const bool isDone = (repTarget == nullptr) || (!repTarget->GetUnit()->IsBeingBuilt()
			&& (repTarget->GetUnit()->GetHealth() >= repTarget->GetUnit()->GetMaxHealth()));
	const decltype(units) nanos = units;  // copy: DoneTask empties it
	manager->DoneTask(this);
	if (isDone) {
		for (CCircuitUnit* nano : nanos) {
			circuit->GetFactoryManager()->AssistNext(nano);
		}
	}
}

void CSRepairTask::OnUnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker)
{
	// TODO: Terraform attacker into dust
}

} // namespace circuit
