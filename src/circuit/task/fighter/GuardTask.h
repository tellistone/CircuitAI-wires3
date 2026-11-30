/*
 * GuardTask.h
 *
 *  Created on: Jan 28, 2015
 *      Author: rlcevg
 */

#ifndef SRC_CIRCUIT_TASK_FIGHTER_GUARDTASK_H_
#define SRC_CIRCUIT_TASK_FIGHTER_GUARDTASK_H_

#include "task/fighter/FighterTask.h"
#include "unit/CircuitUnit.h"

namespace circuit {

/*
 * Guard slot for an early builder (see behaviour.json "guard").
 * Holds at most one fighter. The slot goes inactive, and releases its guard,
 * while the builder retreats or stands in a safe spot.
 */
class CFGuardTask: public IFighterTask {
public:
	CFGuardTask(ITaskManager* mgr, CCircuitUnit* vip, float maxPower);
	virtual ~CFGuardTask();

	virtual bool CanAssignTo(CCircuitUnit* unit) const override;

	virtual void Start(CCircuitUnit* unit) override;
	virtual void Update() override;

	virtual void OnUnitIdle(CCircuitUnit* unit) override;
	virtual void OnUnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker) override;
	virtual void OnUnitDestroyed(CCircuitUnit* unit, CEnemyInfo* attacker) override;

	bool IsActive() const;
	bool IsVipSafe() const { return isVipSafe; }
	ICoreUnit::Id GetVipId() const { return vipId; }
	bool IsGuardedPool() const { return isGuardedVip; }
	bool IsInterposing() const { return isInterposing; }  // its guard holds a spot between the vip and an enemy

private:
	void CheckVip(CCircuitUnit* vip);
	void CheckThreat();
	springai::AIFloat3 GetVipDestination(CCircuitUnit* vip) const;
	bool IsOverThreat(CCircuitUnit* unit, const springai::AIFloat3& pos) const;
	// Not within NEAR_VIP_DIST of its vip, and beside a fight on our ground (CMilitaryManager::IsFightNear) that
	// isn't by its vip too: it goes back to defending, and isn't pulled
	bool IsCalledAway(CCircuitUnit* unit, const springai::AIFloat3& vipPos) const;
	void Release();
	void ReleaseUnit(CCircuitUnit* unit);
	void DebugLog(CCircuitUnit* vip, const char* event) const;
	void Pull(CCircuitUnit* vip);
	void Interpose(CCircuitUnit* unit, CCircuitUnit* vip);
	void GuardVip(CCircuitUnit* unit, CCircuitUnit* vip);
	float GetExcludedInflAt(CCircuitUnit* vip, const springai::AIFloat3& pos) const;

	ICoreUnit::Id vipId;
	bool isGuardedVip;  // vip has the "guarded" attribute: own share pool, stricter safe check
	float maxPower;
	bool isVipRetreat;
	bool isVipSafe;
	int safeSince;  // frame the builder became safe, -1 = not safe
	int cooldownUntil;
	float lastAlly;  // allied influence at the builder, guards excluded (last check)
	float lastEnemy;  // enemy influence at the builder (last check)
	int nextDebugFrame;
	bool isInterposing;  // the guard holds a spot between the vip and an enemy instead of the engine Guard
	springai::AIFloat3 interposeSpot;  // last spot it was sent to  // guard was released under enemy threat: slot stays closed until this frame
	int summonFrame;  // the guard was pulled then and hasn't reached the vip yet (opening log), -1 = none
};

} // namespace circuit

#endif // SRC_CIRCUIT_TASK_FIGHTER_GUARDTASK_H_
