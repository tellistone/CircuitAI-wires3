/*
 * LossLog.h
 *
 *  Created on: Dec 26, 2026
 *      Author: Claude
 */

#ifndef SRC_CIRCUIT_MODULE_LOSSLOG_H_
#define SRC_CIRCUIT_MODULE_LOSSLOG_H_

#include "module/AttackBalance.h"
#include "unit/CoreUnit.h"

#include <memory>
#include <unordered_map>

namespace circuit {

class CCircuitAI;
class CCircuitUnit;
class CEnemyInfo;

/*
 * The LOSSES log (debug_log), every minute: what our army units were doing when they died, and what those that killed
 * something were doing. Army: finished armed mobiles, no builders nor commanders. A retreating unit counts as
 * retreating, by what it did before; but one hit to death counts for what it was doing: that hit alone sends it to
 * retreat just before it dies. Captured units and those we blow up ourselves aren't counted. Off, nothing is kept
 */
class CLossLog {
public:
	CLossLog(CCircuitAI* circuit, const CAttackBalance::SConfig& cfg);
	~CLossLog();

	void Sample();  // every SAMPLE_FRAMES: the metal in each activity, and what each unit does (before it retreats)
	void OnUnitDestroyed(CCircuitUnit* unit, const CEnemyInfo* attacker);  // before its task lets it go
	void OnEnemyKilled(ICoreUnit::Id attackerId, float metal);
	void Log();

	static constexpr int SAMPLE_FRAMES = 30;

private:
	enum class Doing: int {
		ATTACK_NEW = 0,  // attack group: the first 20 s after it engaged a target (the fights BALANCE and WINDOW log)
		ATTACK_LATE,  // engaged for longer
		ATTACK_WALK,  // on its way to a target
		ATTACK_IDLE,  // no target: to an objective, the front or another group, or holding
		ATTACK_FLEE,  // escaping, or recharging low shields
		SET_PIECE,
		CLUSTER,
		GUNSHIP,
		RAID,
		SCOUT,
		DEFEND,  // defend and raid defence
		GUARD,
		OTHER,  // any other fight task
		NONE,  // no fight task
		_SIZE_};
	static constexpr int DOING_COUNT = static_cast<int>(Doing::_SIZE_);
	static bool IsArmy(const CCircuitUnit* unit);
	Doing GetDoing(const CCircuitUnit* unit) const;  // not for a retreating unit

	struct SStat {
		float lost = 0.f;  // metal
		int units = 0;
		float outnumbered = 0.f;  // of lost: where the known enemy force was 1.5x ours or more (ours: without fleeing groups)
		float toTurrets = 0.f;  // of lost: killed by a building
		float killed = 0.f;
		float metalSec = 0.f;  // metal x seconds spent
	};

	CCircuitAI* circuit;
	std::unique_ptr<CAttackBalance> balance;  // its own: asking the shared one would rebuild its lists at other frames
	struct SLast {
		Doing doing = Doing::NONE;  // at its last sample out of retreat
		bool isRetreat = false;  // at its last sample
	};
	std::unordered_map<ICoreUnit::Id, SLast> lasts;
	SStat stats[2][DOING_COUNT];  // [1]: retreating, by what it did before
};

} // namespace circuit

#endif // SRC_CIRCUIT_MODULE_LOSSLOG_H_
