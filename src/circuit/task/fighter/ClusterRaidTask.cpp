/*
 * ClusterRaidTask.cpp
 *
 *  Created on: Dec 18, 2026
 *      Author: Claude
 */

#include "task/fighter/ClusterRaidTask.h"
#include "task/fighter/ClusterAttackTask.h"
#include "module/ClusterPlanner.h"
#include "module/MilitaryManager.h"
#include "unit/CircuitUnit.h"
#include "CircuitAI.h"

#include <limits>

namespace circuit {

CClusterRaidTask::CClusterRaidTask(ITaskManager* mgr, CClusterAttackTask* owner, float powerMod)
		: CRaidTask(mgr, FightType::RAID, std::numeric_limits<float>::max(), powerMod)
		, owner(owner)
{
	// The raid group's rules and config (behaviourType), under its own type: no raid group's merge, chase or count, nor
	// the protect's, set piece's or rally's, takes it
	fightType = FightType::CLUSTER;
	behaviourType = FightType::RAID;
}

CClusterRaidTask::~CClusterRaidTask()
{
}

void CClusterRaidTask::RemoveAssignee(CCircuitUnit* unit)
{
	// As CRaidTask::RemoveAssignee, but never ends itself when empty: the planner ends it (with its owner)
	GetMilitaryMgr()->EndScoutStint(unit);
	ISquadTask::RemoveAssignee(unit);
	if (leader != nullptr) {
		highestRange = std::max(highestRange, leader->GetCircuitDef()->GetLosRadius());
		highestRange = std::max(highestRange, leader->GetCircuitDef()->GetJumpRange());
	}
	GetMilitaryMgr()->GetClusterPlanner()->OnClusterLeave(owner, unit);
}

void CClusterRaidTask::Update()
{
	if (units.empty() || (leader == nullptr)) {
		return;
	}
	CRaidTask::Update();
}

} // namespace circuit
