/*
 * CircuitUnit.h
 *
 *  Created on: Sep 2, 2014
 *      Author: rlcevg
 */

#ifndef SRC_CIRCUIT_UNIT_CIRCUITUNIT_H_
#define SRC_CIRCUIT_UNIT_CIRCUITUNIT_H_

#include "unit/ally/AllyUnit.h"
#include "unit/CircuitDef.h"
#include "util/ActionList.h"
#include "util/Defines.h"

namespace springai {
	class Weapon;
}

namespace circuit {

#define TRY_UNIT(c, u, x)	try { x } catch (const std::exception& e) { c->Garbage(u, e.what()); }

#define UNIT_CMD_OPTION				0

#define CMD_ATTACK_GROUND			20
#define CMD_RETREAT_ZONE			10001
#define CMD_ORBIT					13923
#define CMD_ORBIT_DRAW				13924
#define CMD_CLOAK_SHIELD			31101
#define CMD_RAW_MOVE				31109
#define CMD_MORPH_UPGRADE_INTERNAL	31207
#define CMD_UPGRADE_STOP			31208
#define CMD_MORPH					31210
#define CMD_MORPH_STOP				32210
#define CMD_FIND_PAD				33411
#define CMD_PRIORITY				34220
#define CMD_MISC_PRIORITY			34221
#define CMD_RETREAT					34223
#define CMD_UNIT_SET_TARGET			34923
#define CMD_UNIT_CANCEL_TARGET		34924
#define CMD_ONECLICK_WEAPON			35000
#define CMD_WANT_CLOAK				37382
#define CMD_PREVENT_OVERKILL		38291
#define CMD_DONT_FIRE_AT_RADAR		38372
#define CMD_JUMP					38521
#define CMD_AIR_MANUALFIRE			38571
#define CMD_WANTED_SPEED			38825
#define CMD_AIR_STRAFE				39381
#define CMD_RESTORE_GROUND			39739  // ZK restore terraform (not the engine's CMD_RESTORE)
#define CMD_TERRAFORM_INTERNAL		39801

class CCircuitDef;
class CEnemyInfo;
class CWeaponDef;
class IUnitManager;
class CDGunAction;
class ITravelAction;
struct STerrainMapArea;

class CCircuitUnit: public CAllyUnit, public CActionList {
public:
	CCircuitUnit(const CCircuitUnit& that) = delete;
	CCircuitUnit& operator=(const CCircuitUnit&) = delete;
	CCircuitUnit(CCircuitAI* circuit, Id unitId, springai::Unit* unit, CCircuitDef* cdef);
	virtual ~CCircuitUnit();

	void SetTask(IUnitTask* task);
	void SetTaskFrame(int frame) { taskFrame = frame; }
	int GetTaskFrame() const { return taskFrame; }

	void SetManager(IUnitManager* mgr) { manager = mgr; }
	IUnitManager* GetManager() const { return manager; }

	void SetArea(STerrainMapArea* area) { this->area = area; }
	STerrainMapArea* GetArea() const { return area; }

	void ClearAct();
	void PushDGunAct(CDGunAction* action);
	CDGunAction* GetDGunAct() const { return dgunAct; }
	void PushTravelAct(ITravelAction* action);
	ITravelAction* GetTravelAct() const { return travelAct; }

	void SetAllowedToJump(bool value) { isAllowedToJump = value; }
	bool IsAllowedToJump() const { return isAllowedToJump; }

	bool IsMoveFailed(int frame);

	void ForceUpdate(int frame) { execFrame = frame; }
	bool IsForceUpdate(int frame);  // true once the requested frame is reached; clears the request
	bool IsForceUpdatePending(int frame) const { return (execFrame > 0) && (execFrame <= frame); }  // not cleared

	void Dead() { isDead = true; }
	bool IsDead() const { return isDead; }

	bool HasDGun() const { return dgun != nullptr; }
	bool HasWeapon() const { return weapon != nullptr; }
	bool HasShield() const { return shield != nullptr; }
	void ManualFire(CEnemyInfo* target, int timeout);
	bool IsDGunHigh() const;
	bool IsDisarmed(int frame);
	// Set by the military manager: units captured by this one are worth too much to risk it ("capture_hide")
	void SetCaptureHide(bool value) { isCaptureHide = value; }
	bool IsCaptureHide() const { return isCaptureHide; }
	// "plant" attribute, kept by CMilitaryManager::UpdatePlant: while planted, move, fight, jump and gather orders
	// are dropped
	struct SPlant {
		int frame = -1;  // the last frame its reason held; -1 = not planted
		int targetId = -1;  // the enemy its set-target (IsPlantHeld) was last sent on; -1 = none
		int idleFrame = -1;  // planted for a target only: since when its weapon has stood ready; -1 = not so
		int muteFrame = -1;  // a target doesn't plant it before this frame (the idle watchdog fired)
		bool isStepBack = false;  // "light_plant": released from a too-threatened spot, until under the margin line
		int startFrame = -1;  // debug_log: the frame it last planted (its Stop was sent)
		int logFrame = 0;  // debug_log: no LIGHT_PLANT check before this frame (1 s after a check, 2 s after a line)
	};
	SPlant& GetPlant() { return plant; }
	bool IsPlanted() const { return plant.frame >= 0; }
	// Planted: true, and an attack on enemy (if any) becomes set-target; the order wrappers return then
	bool IsPlantHeld(CEnemyInfo* enemy);
	bool IsWeaponReady(int frame);
	// Main weapon at least this much (0..1] reloaded, out of its current reload time; 1 = IsWeaponReady.
	// No weapon: false. Planes: IsWeaponReady (ammo)
	bool IsWeaponReloaded(int frame, float fraction);
	int GetWeaponReloadLeft(int frame);  // frames until the main weapon is ready; 0 if ready or none (planes: 0)
	bool IsDGunReady(int frame, float energy);
	bool IsShieldCharged(float percent);
	// It has a shield, retreats for it ("retreat_shield" > 0), and the charge is at or below that share
	bool IsShieldLow();
	bool IsJumpReady();
	bool IsJumping();
	float GetDamage();
	float GetShieldPower();
	float GetBuildSpeed();
	float GetDGunRange();
	float GetHealthPercent();
	// A dynamic commander's fitted weapons (CCircuitDef::ReadCommWeapons), read on first use and again every second
	// until they are there (logged once); nullptr: not a dynamic commander, or none read yet
	const CCircuitDef::SCommWeapons* GetCommWeapons() const;
	// Its weapons' range against type: a dynamic commander's fitted automatic weapons once read (its def lists
	// every weapon its chassis could carry), else its def's
	float GetFireRange(CCircuitDef::RangeType type) const;
	float GetFireRange() const;  // the longest of them
	// Damage a second: a dynamic commander's fitted automatic weapons, else its def's
	float GetFireDps() const;

	void CmdRemove(std::vector<float>&& params, short options = 0);
	void CmdMoveTo(const springai::AIFloat3& pos, short options = 0, int timeout = INT_MAX);
	void CmdFightTo(const springai::AIFloat3& pos, short options = 0, int timeout = INT_MAX);
	void CmdJumpTo(const springai::AIFloat3& pos, short options = 0, int timeout = INT_MAX);
	// Melee units jump there when the jump is ready and pos is farther than minJump, else (and all others) move.
	// true: jumped. Must be called inside TRY_UNIT
	bool CmdMoveOrJumpTo(const springai::AIFloat3& pos, int timeout, float minJump = 0.f);
	// Planted ("plant"): attack ground and patrol aren't sent, an attack becomes set-target (IsPlantHeld)
	void CmdAttackGround(const springai::AIFloat3& pos, short options = 0, int timeout = INT_MAX);
	void CmdAttack(CEnemyInfo* enemy, short options = 0, int timeout = INT_MAX);  // the engine's attack order
	void CmdPatrolTo(const springai::AIFloat3& pos, short options = 0, int timeout = INT_MAX);
	void CmdWantedSpeed(float speed = NO_SPEED_LIMIT);
	void CmdSetTarget(CEnemyInfo* enemy);
	void CmdCancelTarget();  // clears the set-target IsPlantHeld sent
	// ZK's set-target on this enemy id (-1: cancelled), sent when it changes. The engine fires at a set target
	// whatever the fire state and the order (a move, a fight, a hold), so a unit on return fire still shoots its heavy
	// once in range, but no longer shoots back at whoever hits it. It outlasts orders, Stop included: the task that set
	// it cancels it, and ZK drops it when the target dies or is out of LOS and radar for 3 s. Not for "plant" units
	// (IsPlantHeld owns theirs)
	void CmdHoldTarget(int enemyId);
	// ZK may have dropped it unseen (a long scoot): the next CmdHoldTarget sends whatever it says (-2: no enemy id,
	// nor the cancel's -1)
	void ForgetHeldTarget() { heldTargetId = -2; }
	int GetHeldTarget() const { return heldTargetId; }  // CmdHoldTarget's enemy id; -1 none, -2 unknown
	// ZK's overkill prevention on always (state 4): its default for Lance, Phantom, Racketeer and Revenant works only on
	// fire at will, so the anti-heavies' return fire would turn it off. Must be called inside TRY_UNIT
	void CmdPreventOverkill();
	void CmdCloak(bool state);
	void CmdFireAtRadar(bool state);
	void CmdFindPad(int timeout = INT_MAX);
	void CmdManualFire(short options = 0, int timeout = INT_MAX);
	void CmdAirManualFire(const springai::AIFloat3& pos, short options = 0, int timeout = INT_MAX);
	void CmdPriority(float value);
	void CmdMiscPriority(float value);
	void CmdAirStrafe(float value);
	void CmdTerraform(std::vector<float>&& params);

	// Direct Attack first, no fight-move on the way. isCloseIn: walk onto it first, as melee units always do
	void Attack(CEnemyInfo* enemy, int timeout, bool isCloseIn = false);
	void Attack(CEnemyInfo* enemy, int tile, int timeout, bool isCloseIn = false);
	// The plain engine attack, a melee unit too: it walks only until the enemy is in its weapon range (a melee unit
	// on a blast it outranges, IFighterTask::IsBlastOutranged)
	void AttackInRange(CEnemyInfo* enemy, int tile, int timeout);
	void Attack(const springai::AIFloat3& position, int timeout);
	void Attack(const springai::AIFloat3& position, CEnemyInfo* enemy, int timeout);
	void Attack(const springai::AIFloat3& position, CEnemyInfo* enemy, int tile, int timeout);
	// Ranged: move to firePos (a spot within weapon range of the enemy), then attack it
	void AttackFrom(const springai::AIFloat3& firePos, CEnemyInfo* enemy, int tile, int timeout);
	// Same, without the Attack order: move to firePos and fight there, never chase the enemy past it
	void FightFrom(const springai::AIFloat3& firePos, CEnemyInfo* enemy, int tile, int timeout);
	// Attack from where it is, with no move first: the engine keeps it in range and (aircraft) its nose on the enemy.
	// Then fight from here, as AttackFrom
	void AttackHere(CEnemyInfo* enemy, int tile, int timeout);
	// Counts the move orders it got (CmdMoveTo, CmdFightTo): one since an attack order means it no longer attacks
	int GetMoveOrders() const { return moveOrders; }
	// Stay at pos (no Attack order: the engine fires at whatever comes into range); remembers enemy/tile
	void HoldFire(const springai::AIFloat3& pos, CEnemyInfo* enemy, int tile, int timeout);
	void Guard(CCircuitUnit* target, int timeout);
	void Gather(const springai::AIFloat3& groupPos, int timeout);

	void Morph();
	void StopMorph();
	bool IsUpgradable();
	void Upgrade();
	void StopUpgrade();
	bool IsMorphing() const { return isMorphing; }

	void ClearTarget() { target = nullptr; plant.targetId = -1; }  // a planted unit's set-target can be sent again
	CEnemyInfo* GetTarget() const { return target; }
	int GetTargetTile() const { return targetTile; }

private:
	void AttackCmd(CEnemyInfo* enemy, int timeout, bool isCloseIn);  // Attack, AttackInRange
	// With debug_log on: a fight order to a unit that is on its retreat ("RETREAT order"), which nothing should send
	void NoteRetreatOrder(const char* order) const;
public:
	int GetReloadFrame(int frame);  // main weapon's reload frame, read once a frame; needs weapon != nullptr
private:

	// NOTE: taskFrame assigned on task change and OnUnitIdle to workaround idle spam.
	//       Proper fix: do not issue any commands OnUnitIdle, delay them until next frame?
	int taskFrame;
	IUnitManager* manager;
	STerrainMapArea* area;  // = nullptr if a unit flies

	CDGunAction* dgunAct;
	ITravelAction* travelAct;

	int moveFails;
	int failFrame;
	int execFrame;  // TODO: Replace by CExecuteAction?
	int disarmFrame;
	int ammoFrame;
	int reloadCheckFrame;  // frame reloadFrame was read
	int reloadFrame;  // main weapon's, cached for a frame (GetReloadFrame)
	SPlant plant;
	int heldTargetId = -1;  // CmdHoldTarget: the enemy last sent

	// ---- Bit fields ---- BEGIN
	bool isDead : 1;
	bool isDisarmed : 1;
	bool isWeaponReady : 1;
	bool isMorphing : 1;
	bool isAllowedToJump : 1;
	bool isCaptureHide : 1;
	// ---- Bit fields ---- END

	CWeaponDef* dgunDef;
	springai::Weapon* dgun;
	springai::Weapon* weapon;  // main weapon
	springai::Weapon* shield;

	CEnemyInfo* target;
	int targetTile;
	int moveOrders = 0;  // GetMoveOrders

	mutable CCircuitDef::SCommWeapons commWeapons;  // GetCommWeapons
	mutable int commReadFrame = -1;  // last read attempt

#ifdef DEBUG_VIS
public:
	void Log();
#endif
};

} // namespace circuit

#endif // SRC_CIRCUIT_UNIT_CIRCUITUNIT_H_
