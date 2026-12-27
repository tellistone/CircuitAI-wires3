/*
 * LossLog.cpp
 *
 *  Created on: Dec 26, 2026
 *      Author: Claude
 */

#include "module/LossLog.h"
#include "module/MilitaryManager.h"
#include "module/SetPiece.h"
#include "task/fighter/AttackTask.h"
#include "unit/CircuitUnit.h"
#include "unit/enemy/EnemyUnit.h"
#include "util/Utils.h"
#include "CircuitAI.h"

namespace circuit {

using namespace springai;

CLossLog::CLossLog(CCircuitAI* circuit, const CAttackBalance::SConfig& cfg)
		: circuit(circuit)
{
	if (circuit->IsDebugLog() && (cfg.ratio > 0.f)) {
		balance = std::make_unique<CAttackBalance>(circuit, cfg);
	}
}

CLossLog::~CLossLog()
{
}

bool CLossLog::IsArmy(const CCircuitUnit* unit)
{
	const CCircuitDef* cdef = unit->GetCircuitDef();
	return cdef->IsMobile() && cdef->IsAttacker() && !cdef->IsBuilder() && !cdef->IsRoleComm();
}

CLossLog::Doing CLossLog::GetDoing(const CCircuitUnit* unit) const
{
	const IUnitTask* task = unit->GetTask();
	if ((task == nullptr) || (task->GetType() != IUnitTask::Type::FIGHTER)) {
		return Doing::NONE;
	}
	const IFighterTask* fight = static_cast<const IFighterTask*>(task);
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	if (militaryMgr->GetSetPiece()->Has(fight)) {
		return Doing::SET_PIECE;
	}
	using FightType = IFighterTask::FightType;
	switch (fight->GetFightType()) {
		case FightType::ATTACK: {
			const CAttackTask* attack = static_cast<const CAttackTask*>(fight);
			if (attack->IsFleeing(circuit->GetLastFrame())) {
				return Doing::ATTACK_FLEE;
			}
			switch (attack->GetState()) {
				case IUnitTask::State::ENGAGE: return attack->IsFightNew() ? Doing::ATTACK_NEW : Doing::ATTACK_LATE;
				default: return (attack->GetTarget() != nullptr) ? Doing::ATTACK_WALK : Doing::ATTACK_IDLE;
			}
		}
		case FightType::CLUSTER: return Doing::CLUSTER;
		case FightType::GUNSHIP: return Doing::GUNSHIP;
		case FightType::RAID: return Doing::RAID;
		case FightType::SCOUT: return Doing::SCOUT;
		case FightType::DEFEND:
		case FightType::RAID_DEFEND: return Doing::DEFEND;
		case FightType::GUARD: return Doing::GUARD;
		default: return Doing::OTHER;
	}
}

void CLossLog::Sample()
{
	for (const auto& kv : circuit->GetTeamUnits()) {
		const CCircuitUnit* unit = kv.second;
		if (!IsArmy(unit) || unit->IsDead() || (unit->GetTask() == nullptr) || unit->GetUnit()->IsBeingBuilt()) {
			continue;
		}
		const bool isRetreat = (unit->GetTask()->GetType() == IUnitTask::Type::RETREAT);
		SLast& last = lasts[kv.first];
		last.isRetreat = isRetreat;
		if (!isRetreat) {
			last.doing = GetDoing(unit);
		}
		stats[isRetreat ? 1 : 0][static_cast<int>(last.doing)].metalSec += unit->GetCircuitDef()->GetCostM()
				* SAMPLE_FRAMES / FRAMES_PER_SEC;
	}
}

void CLossLog::OnUnitDestroyed(CCircuitUnit* unit, const CEnemyInfo* attacker)
{
	auto it = lasts.find(unit->GetId());
	const SLast last = (it != lasts.end()) ? it->second : SLast();
	if (it != lasts.end()) {
		lasts.erase(it);  // ids get reused
	}
	if (!circuit->IsDebugLog() || !IsArmy(unit) || (unit->GetTask() == nullptr) || unit->GetUnit()->IsBeingBuilt()
		|| (unit->GetUnit()->GetHealth() > 0.f))
	{
		return;
	}
	const bool isOnRetreat = (unit->GetTask()->GetType() == IUnitTask::Type::RETREAT);
	SStat& st = stats[(isOnRetreat && last.isRetreat) ? 1 : 0][static_cast<int>(isOnRetreat ? last.doing : GetDoing(unit))];
	const float metal = unit->GetCircuitDef()->GetCostM();
	st.lost += metal;
	++st.units;
	if (balance != nullptr) {  // both sides by how soon they could shoot there, ours at full weight and with this unit
		CAttackBalance::SForce force;
		balance->GetForceAt(unit->GetPos(circuit->GetLastFrame()), nullptr, unit->GetCircuitDef()->IsAmphibious(), force);
		if ((force.enemy > 0.f)
			&& (force.enemy >= 1.5f * (force.allied + force.cover + (isOnRetreat ? unit->GetCircuitDef()->GetPower() : 0.f))))
		{
			st.outnumbered += metal;
		}
	}
	const CCircuitDef* killer = (attacker != nullptr) ? attacker->GetCircuitDef() : nullptr;
	if ((killer != nullptr) && !killer->IsMobile()) {
		st.toTurrets += metal;
	}
}

void CLossLog::OnEnemyKilled(ICoreUnit::Id attackerId, float metal)
{
	if (!circuit->IsDebugLog()) {
		return;
	}
	const CCircuitUnit* unit = circuit->GetTeamUnit(attackerId);
	if ((unit == nullptr) || !IsArmy(unit) || (unit->GetTask() == nullptr)) {
		return;
	}
	if (unit->GetTask()->GetType() != IUnitTask::Type::RETREAT) {
		stats[0][static_cast<int>(GetDoing(unit))].killed += metal;
		return;
	}
	auto it = lasts.find(attackerId);
	stats[1][static_cast<int>((it != lasts.end()) ? it->second.doing : Doing::NONE)].killed += metal;
}

void CLossLog::Log()
{
	static const char* const names[] = {"attack new", "attack late", "attack walk", "attack idle", "attack flee",
			"set piece", "cluster", "gunship", "raid", "scout", "defend", "guard", "other", "none"};
	static_assert(sizeof(names) / sizeof(names[0]) == DOING_COUNT);
	std::string text;
	for (int r = 0; r < 2; ++r) {
		for (int i = 0; i < DOING_COUNT; ++i) {
			SStat& st = stats[r][i];
			if ((st.units > 0) || (st.killed > 0.f) || (st.metalSec > 0.f)) {
				text += utils::string_format("%s%s%s: lost %.0f (%i units, %.0f outnumbered, %.0f to turrets), killed %.0f,"
						" %.0f metal-min", text.empty() ? "" : "; ", (r > 0) ? "retreat from " : "", names[i], st.lost,
						st.units, st.outnumbered, st.toTurrets, st.killed, st.metalSec / 60.f);
			}
			st = SStat();
		}
	}
	if (!text.empty()) {
		circuit->DLOG("LOSSES last 60 s: %s", text.c_str());
	}
}

} // namespace circuit
