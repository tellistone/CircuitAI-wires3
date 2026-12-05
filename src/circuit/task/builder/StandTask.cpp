/*
 * StandTask.cpp
 *
 *  Created on: Jul 13, 2016
 *      Author: rlcevg
 */

#include "task/builder/StandTask.h"
#include "task/TaskManager.h"
#include "module/BuilderManager.h"
#include "module/MilitaryManager.h"
#include "module/RaidDefence.h"
#include "terrain/TerrainManager.h"
#include "CircuitAI.h"
#include "util/Utils.h"

#include "AISCommands.h"

#include <algorithm>

namespace circuit {

using namespace springai;

static constexpr float PATROL_DIST = 128.f;  // its patrol's far end: past a builder's 64-elmo fight finish

CBStandTask::CBStandTask(ITaskManager* mgr, Priority priority, const AIFloat3& spot, int timeout)
		: IBuilderTask(mgr, priority, nullptr, spot, Type::BUILDER, BuildType::GUARD, 0.f, 0.f, timeout)
{
}

CBStandTask::~CBStandTask()
{
}

bool CBStandTask::CanAssignTo(CCircuitUnit* unit) const
{
	return true;
}

void CBStandTask::AssignTo(CCircuitUnit* unit)
{
	IBuilderTask::AssignTo(unit);

	static_cast<CBuilderManager*>(manager)->DelBuildPower(unit);
}

void CBStandTask::RemoveAssignee(CCircuitUnit* unit)
{
	IBuilderTask::RemoveAssignee(unit);
	if (units.empty()) {
		manager->AbortTask(this);
	}

	static_cast<CBuilderManager*>(manager)->AddBuildPower(unit);
}

void CBStandTask::Stop(bool done)
{
	for (CCircuitUnit* unit : units) {
		static_cast<CBuilderManager*>(manager)->AddBuildPower(unit);
	}

	IBuilderTask::Stop(done);
}

void CBStandTask::Update()
{
	// It ends once the call does or its spot moves, and the next pick stands at the new spot: Reevaluate's switch to
	// another NOW job of the same kind is refused (CBuilderManager::MakeSwitchTask), so it wouldn't move otherwise
	CBuilderManager* builderMgr = static_cast<CBuilderManager*>(manager);
	CCircuitUnit* factory;
	const AIFloat3 spot = manager->GetCircuit()->GetMilitaryManager()->GetRaidDefence()->GetCallSpot(factory);
	auto isCalled = [builderMgr](CCircuitUnit* u) { return builderMgr->IsSiegeCall(u); };
	if (!utils::is_valid(spot) || (spot.SqDistance2D(position) >= 1.f)
		|| std::none_of(units.begin(), units.end(), isCalled))
	{
		manager->AbortTask(this);
		return;
	}
	IBuilderTask::Update();
}

bool CBStandTask::IsReachable(CCircuitUnit* unit, const AIFloat3& endPos)
{
	CTerrainManager* terrainMgr = manager->GetCircuit()->GetTerrainManager();
	return terrainMgr->CanReachAt(unit, endPos, unit->GetCircuitDef()->GetBuildDistance());
}

void CBStandTask::Execute(CCircuitUnit* unit)
{
	// Onto the spot, then a patrol between it and a point PATROL_DIST off: it stays by the spot, fights what comes,
	// repairs and reclaims in reach, and never goes idle. Not a patrol of the spot itself (CRaidTask::HoldUnit's): a
	// builder's fight ends within 64 elmos of its goal, so that one loops in the engine (thousands of events a frame)
	AIFloat3 end = utils::get_ring_pos(position, PATROL_DIST, unit->GetId());
	CTerrainManager::CorrectPosition(end);
	TRY_UNIT(manager->GetCircuit(), unit,
		unit->CmdPriority(ClampPriority());
		unit->CmdMoveTo(position, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY);
		unit->GetUnit()->PatrolTo(end, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY | UNIT_COMMAND_OPTION_SHIFT_KEY);
	)
}

void CBStandTask::OnUnitIdle(CCircuitUnit* unit)
{
	Execute(unit);
}

} // namespace circuit
