/*
 * ClusterAttackTask.cpp
 *
 *  Created on: Dec 17, 2026
 *      Author: Claude
 */

#include "task/fighter/ClusterAttackTask.h"
#include "module/ClusterPlanner.h"
#include "module/MilitaryManager.h"
#include "task/TaskManager.h"
#include "terrain/TerrainManager.h"
#include "unit/action/TravelAction.h"
#include "unit/enemy/EnemyUnit.h"
#include "unit/CircuitUnit.h"
#include "CircuitAI.h"
#include "util/Utils.h"

#include "spring/SpringMap.h"

namespace circuit {

using namespace springai;

namespace {
const float FALLBACK_SPREAD   = 150.f;  // falling back, each unit keeps its offset from the centre up to this
const float FALLBACK_NEW_GOAL = 64.f;   // a fallback point this far from the last one is sent again at once
const int   FALLBACK_RESEND   = FRAMES_PER_SEC * 2;  // else the move is sent again this often
const float PICK_STICK        = 1.25f;  // the current target's score counts this much more (no flicker)
const float PICK_DIST         = 400.f;  // a target's score halves at this distance from the centre
const float PICK_HIT_SHARE    = 0.5f;   // a target: one the units holding this share of the strength can go after
}  // namespace

const char* CClusterAttackTask::VerdictName(Verdict v)
{
	static const char* names[] = {"HOLD", "FIGHT", "FALL BACK"};
	return names[static_cast<size_t>(v)];
}

CClusterAttackTask::CClusterAttackTask(ITaskManager* mgr, int id)
		: CAttackTask(mgr, 0.f, 1.f)
{
	fightType = FightType::CLUSTER;  // never among attack groups (merges, reinforcing, the floor, the balance)
	view.id = id;
	view.formFrame = mgr->GetCircuit()->GetLastFrame();
}

CClusterAttackTask::~CClusterAttackTask()
{
}

void CClusterAttackTask::AssignTo(CCircuitUnit* unit)
{
	CAttackTask::AssignTo(unit);
	view.isUpdateDue = true;  // its orders at the next poll at the latest (a new cluster's: in the pass that forms it)
}

void CClusterAttackTask::RemoveAssignee(CCircuitUnit* unit)
{
	// As CAttackTask::RemoveAssignee, but a cluster never ends itself when empty: the planner ends it
	const bool isComm = (unit == comm);
	const CommEnd reason = commEnd;
	if (isComm) {
		comm = nullptr;
		commEnd = CommEnd::NONE;
	}
	ISquadTask::RemoveAssignee(unit);
	if (isComm) {
		HandCommBack(unit, (reason != CommEnd::NONE) ? reason : CommEnd::TAKEN);
	}
	GetMilitaryMgr()->GetClusterPlanner()->OnClusterLeave(this, unit);
	if (leader != nullptr) {
		UpdateHighestRange();
		UpdateEscortMode(manager->GetCircuit()->GetLastFrame());
	}
}

void CClusterAttackTask::Start(CCircuitUnit* unit)
{
	// Its orders come with the cluster's update: in the same pass for a new cluster, at the next poll for a newcomer.
	// Till then it keeps its last order (lending doesn't stop it)
}

void CClusterAttackTask::Update()
{
	++updCount;
	const int frame = manager->GetCircuit()->GetLastFrame();
	view.isUpdateDue = false;
	// The commander's own end (leash, time, hide, disarm, morph): it leaves, the cluster goes on
	if ((comm != nullptr) && UpdateComm(frame) && (IsDead() || units.empty())) {
		return;
	}
	if (units.empty() || (leader == nullptr)) {
		return;  // the planner ends it
	}
	UpdateEscortMode(frame);
	UpdateScoots(frame);  // reload_scoot
	switch (view.verdict) {
		case Verdict::FIGHT: {
			Fight(frame);
		} break;
		case Verdict::FALL_BACK: {
			FallBack(frame);
		} break;
		default: break;  // HOLD: the planner releases everyone in this pass
	}
}

void CClusterAttackTask::Fight(int frame)
{
	state = State::ENGAGE;
	fallbackGoal = -RgtVector;
	CEnemyInfo* enemy = PickTarget(frame);
	if (enemy == nullptr) {
		// Nothing in reach it can hit, or every target is held (no safe spot on it, or stalled): its units keep their
		// last orders (firing spots, holds) rather than walk into the enemies' centre
		SetTarget(nullptr);
		return;
	}
	SetTarget(enemy);
	// The attack group's fight: firing spots (joint), melee spots and spread, kiting, escorts, scoots. Members far from
	// the target walk straight to their spots (IsOutOfReach: never), so every unit the ratio counted comes
	Attack(frame);
	// No safe firing spot for anyone, or the group stalls on it: pass on it a while (heldBans), the next pick takes
	// another target in reach
	if (IsAllHolding() || IsGroupStalled()) {
		Ban(heldBans, target, -1, frame);
		ResetStalls(frame);
		view.isUpdateDue = true;
	}
	// Single exposed units back to the safe ones; the rest fight on. When most of its strength is exposed the ratio has
	// already judged that fight: nobody is pulled
	if (!IsInDanger(frame, GetMilitaryMgr()->GetAttackFleeShare()) && IsAnyEndangered()) {
		PullBackEndangered(frame, true);
	}
}

void CClusterAttackTask::FallBack(int frame)
{
	state = State::DISENGAGE;
	SetTarget(nullptr);
	const AIFloat3& goal = view.fallbackPos;
	if (!utils::is_valid(goal)) {
		return;
	}
	// Straight toward the point at once, each unit at its own pace and keeping its place round the centre
	const bool isNewGoal = !utils::is_valid(fallbackGoal) || (goal.SqDistance2D(fallbackGoal) > SQUARE(FALLBACK_NEW_GOAL));
	if (!isNewGoal && (frame < fallbackOrderFrame + FALLBACK_RESEND)) {
		return;
	}
	fallbackGoal = goal;
	fallbackOrderFrame = frame;
	CTerrainManager* terrainMgr = manager->GetCircuit()->GetTerrainManager();
	for (CCircuitUnit* unit : units) {
		if (unit->Blocker() != nullptr) {
			continue;
		}
		unit->GetTravelAct()->StateWait();
		AIFloat3 offset = unit->GetPos(frame) - view.centre;
		offset.y = 0.f;
		const float len = offset.Length2D();
		if (len > FALLBACK_SPREAD) {
			offset *= FALLBACK_SPREAD / len;
		}
		AIFloat3 p = goal + offset;
		CTerrainManager::CorrectPosition(p);
		MoveUnitTo(unit, terrainMgr->CanMoveToPos(unit->GetArea(), p) ? p : goal, frame);
	}
}

bool CClusterAttackTask::CanGoAfter(const CCircuitDef* cdef, const CCircuitDef* edef)
{
	if (edef == nullptr) {
		return true;
	}
	const int ecat = edef->GetCategory();
	return ((cdef->GetTargetCategory() & ecat) != 0) && ((cdef->GetNoChaseCategory() & ecat) == 0)
		&& !(edef->IsAbleToFly() && !cdef->HasAntiAir()) && !(cdef->IsAttrAntiStat() && edef->IsMobile());
}

CEnemyInfo* CClusterAttackTask::PickTarget(int frame)
{
	CCircuitAI* circuit = manager->GetCircuit();
	CMilitaryManager* militaryMgr = GetMilitaryMgr();
	CMap* map = circuit->GetMap();
	const AIFloat3& centre = utils::is_valid(view.centre) ? view.centre : leader->GetPos(frame);
	// Its fighters' strength: not unarmed or anti-air only units (the planner's escorts), whose weapons don't make the
	// group's target
	float total = 0.f;
	for (CCircuitUnit* unit : units) {
		const CCircuitDef* cdef = unit->GetCircuitDef();
		if (IsArmedUnit(cdef) && !IsAntiAirOnly(cdef)) {
			total += cdef->GetPower() + 1e-3f;
		}
	}
	CEnemyInfo* best = nullptr;
	float bestScore = 0.f;
	for (ICoreUnit::Id id : view.reach) {
		CEnemyInfo* enemy = circuit->GetEnemyInfo(id);
		if ((enemy == nullptr) || enemy->IsHidden() || IsBanned(heldBans, id, frame)
			|| (view.fled.find(id) != view.fled.end()))
		{
			continue;
		}
		CCircuitDef* edef = enemy->GetCircuitDef();
		const AIFloat3& ePos = enemy->GetPos();
		const CCircuitDef::RangeType rt = CCircuitDef::GetRangeType(edef, ePos);
		// Most of the fighters can go after it and reach it: never a flier only an escort or one unit can shoot at, nor
		// one higher up than their weapons reach
		const float height = ((edef != nullptr) && edef->IsAbleToFly()) ? ePos.y - map->GetElevationAt(ePos.x, ePos.z) : 0.f;
		float hit = 0.f;
		for (CCircuitUnit* unit : units) {
			const CCircuitDef* cdef = unit->GetCircuitDef();
			const float range = unit->GetFireRange(rt);
			if (IsArmedUnit(cdef) && !IsAntiAirOnly(cdef) && (range > 0.f) && (height <= range) && CanGoAfter(cdef, edef)) {
				hit += cdef->GetPower() + 1e-3f;
			}
		}
		if ((hit <= 0.f) || (hit < PICK_HIT_SHARE * total)) {
			continue;
		}
		float value = (edef != nullptr) ? std::max(edef->GetCostM(), 10.f) : 50.f;
		if (enemy->GetThreat() > 0.f) {
			value *= 2.f;  // what fights back first
		}
		if (view.isRaidHeavy && (edef != nullptr) && militaryMgr->IsRaidPreferred(edef)) {
			value *= 2.f;  // the raid preferences (raid_target): their builders, their commander
		}
		float score = value / (1.f + centre.distance2D(enemy->GetPos()) / PICK_DIST);
		if (enemy == target) {
			score *= PICK_STICK;
		}
		if (score > bestScore) {
			bestScore = score;
			best = enemy;
		}
	}
	return best;
}

void CClusterAttackTask::OnUnitIdle(CCircuitUnit* unit)
{
	ISquadTask::OnUnitIdle(unit);  // a coward goes to its retreat
	if (units.find(unit) != units.end()) {
		view.isUpdateDue = true;  // new orders at the next poll
	}
}

void CClusterAttackTask::OnUnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker)
{
	if (unit == comm) {
		OnCommDamaged(unit);  // the builder retreat
		return;
	}
	// May send it to its retreat: its loan ends. A member's first hit polls the cluster (CClusterPlanner::OnUnitDamaged)
	IFighterTask::OnUnitDamaged(unit, attacker);
}

void CClusterAttackTask::OnUnitDestroyed(CCircuitUnit* unit, CEnemyInfo* attacker)
{
	if (unit == comm) {
		EndComm(unit->IsMorphing() ? CommEnd::MORPH : CommEnd::DEATH);
	}
	ISquadTask::OnUnitDestroyed(unit, attacker);  // RemoveAssignee: its loan ends
}

} // namespace circuit
