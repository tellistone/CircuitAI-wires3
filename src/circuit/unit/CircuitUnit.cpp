/*
 * CircuitUnit.cpp
 *
 *  Created on: Sep 2, 2014
 *      Author: rlcevg
 */

#include "unit/CircuitUnit.h"
#include "unit/UnitManager.h"
#include "unit/action/DGunAction.h"
#include "unit/action/TravelAction.h"
#include "unit/enemy/EnemyUnit.h"
#include "setup/SetupManager.h"
#include "terrain/TerrainManager.h"  // Only for CorrectPosition
#include "CircuitAI.h"
#include "task/UnitTask.h"
#include "util/Utils.h"
#ifdef DEBUG_VIS
#include "Command.h"
#endif

#include "AISCommands.h"
#include "Sim/Units/CommandAI/Command.h"
#include "Weapon.h"
#include "CommandDescription.h"
#include "WrappWeaponMount.h"
#include "Log.h"

namespace circuit {

// A melee unit nearer its firing spot than this walks there (no jump wasted on a short hop, or in place)
static const float SPOT_JUMP_MIN = SQUARE_SIZE * 50;  // 400 elmos

using namespace springai;

CCircuitUnit::CCircuitUnit(CCircuitAI* circuit, Id unitId, Unit* unit, CCircuitDef* cdef)
		: CAllyUnit(unitId, unit, cdef)
		, taskFrame(-1)
		, manager(nullptr)
		, area(nullptr)
		, dgunAct(nullptr)
		, travelAct(nullptr)
		, moveFails(0)
		, failFrame(-1)
		, execFrame(-1)
		, disarmFrame(-1)
		, ammoFrame(-1)
		, reloadCheckFrame(-1)
		, reloadFrame(0)
		, isDead(false)
		, isDisarmed(false)
		, isWeaponReady(true)
		, isMorphing(false)
		, isAllowedToJump(false)
		, isCaptureHide(false)
		, dgunDef(nullptr)
		, dgun(nullptr)
		, target(nullptr)
		, targetTile(-1)
{
	WeaponMount* wpMnt;
	if (!circuitDef->IsAttrNoDGun()) {
		if (cdef->IsRoleComm()) {
			for (int num = 1; num < 3; ++num) {
				std::string str = utils::int_to_string(num, "comm_weapon_manual_%i");
				if (unit->GetRulesParamFloat(str.c_str(), -1) <= 0.f) {
					continue;
				}
				str = utils::int_to_string(num, "comm_weapon_num_%i");
				int mntId = CWeaponDef::WeaponIdFromLua(int(unit->GetRulesParamFloat(str.c_str(), -1)));
				if (mntId < 0) {
					continue;
				}
				wpMnt = WrappWeaponMount::GetInstance(unit->GetSkirmishAIId(), cdef->GetId(), mntId);
				if (wpMnt == nullptr) {
					continue;
				}
				dgun = unit->GetWeapon(wpMnt);
				WeaponDef* wd = dgun->GetDef();
				dgunDef = circuit->GetWeaponDef(wd->GetWeaponDefId());
				delete wd;
				delete wpMnt;
				break;
			}
		} else {
			wpMnt = cdef->GetDGunMount();
			dgun = (wpMnt == nullptr) ? nullptr : unit->GetWeapon(wpMnt);
			dgunDef = cdef->GetDGunDef();
		}
	}
	wpMnt = cdef->GetWeaponMount();
	weapon = (wpMnt == nullptr) ? nullptr : unit->GetWeapon(wpMnt);
	wpMnt = cdef->GetShieldMount();
	shield = (wpMnt == nullptr) ? nullptr : unit->GetWeapon(wpMnt);
}

CCircuitUnit::~CCircuitUnit()
{
	delete dgun;
	delete weapon;
	delete shield;
}

void CCircuitUnit::SetTask(IUnitTask* task)
{
	this->task = task;
	SetTaskFrame(manager->GetCircuit()->GetLastFrame());
}

void CCircuitUnit::ClearAct()
{
	CActionList::Clear();
	dgunAct = nullptr;
	travelAct = nullptr;
}

void CCircuitUnit::PushDGunAct(CDGunAction* action)
{
	PushBack(action);
	dgunAct = action;
}

void CCircuitUnit::PushTravelAct(ITravelAction* action)
{
	PushBack(action);
	travelAct = action;
}

bool CCircuitUnit::IsMoveFailed(int frame)
{
	if (frame - failFrame >= FRAMES_PER_SEC * 3) {
		moveFails = 0;
	}
	failFrame = frame;
	return ++moveFails > TASK_RETRIES * 2;
}

bool CCircuitUnit::IsForceUpdate(int frame)
{
	if (execFrame > 0) {
		if (execFrame <= frame) {
			execFrame = -1;
			return true;
		}
	}
	return false;
}

void CCircuitUnit::ManualFire(CEnemyInfo* target, int timeout)
{
	TRY_UNIT(manager->GetCircuit(), this,
		if (circuitDef->HasDGun()) {
			if (target->GetUnit()->IsCloaked()) {  // los-cheat related
				unit->DGunPosition(target->GetPos(), UNIT_COMMAND_OPTION_ALT_KEY | UNIT_COMMAND_OPTION_CONTROL_KEY, timeout);
			} else {
				unit->DGun(target->GetUnit(), UNIT_COMMAND_OPTION_ALT_KEY | UNIT_COMMAND_OPTION_CONTROL_KEY, timeout);
			}
		} else {
			if (circuitDef->IsPlane()) {
				CmdAirManualFire(target->GetPos(), 0, timeout);
			} else {
				AIFloat3 leadPos = target->GetPos() + target->GetVel() * FRAMES_PER_SEC * 2;
				CTerrainManager::CorrectPosition(leadPos);
				CmdMoveTo(leadPos, UNIT_COMMAND_OPTION_ALT_KEY, timeout);
				CmdManualFire(UNIT_COMMAND_OPTION_SHIFT_KEY, timeout);  // Krow
			}
		}
	)
}

bool CCircuitUnit::IsDGunHigh() const
{
	return dgunDef->IsHighTrajectory();
}

bool CCircuitUnit::IsDisarmed(int frame)
{
	if (disarmFrame != frame) {
		disarmFrame = frame;
		isDisarmed = unit->GetRulesParamFloat("disarmed", 0) > 0.f;
	}
	return isDisarmed;
}

bool CCircuitUnit::IsWeaponReady(int frame)
{
	if (ammoFrame != frame) {
		ammoFrame = frame;
		if (circuitDef->IsPlane()) {
			isWeaponReady = unit->GetRulesParamFloat("noammo", 0) < 1.f;
		} else {
			isWeaponReady = (weapon == nullptr) ? false : GetReloadFrame(frame) <= frame;
		}
	}
	return isWeaponReady;
}

bool CCircuitUnit::IsWeaponReloaded(int frame, float fraction)
{
	if ((fraction >= 1.f) || circuitDef->IsPlane() || (weapon == nullptr)) {
		return IsWeaponReady(frame);
	}
	const int reloadFrame = GetReloadFrame(frame);
	if (reloadFrame <= frame) {
		return true;  // ready: no need to ask for the reload time
	}
	// The weapon's own reload time (frames; slow and other modifiers included). CCircuitDef's is the shortest over
	// all weapons (or behaviour.json "reload"), which needn't be the main weapon's
	const float left = (1.f - std::max(fraction, 0.f)) * weapon->GetReloadTime();  // frames still allowed
	return reloadFrame <= frame + left;
}

int CCircuitUnit::GetWeaponReloadLeft(int frame)
{
	if (circuitDef->IsPlane() || (weapon == nullptr)) {
		return 0;
	}
	return std::max(GetReloadFrame(frame) - frame, 0);
}

int CCircuitUnit::GetReloadFrame(int frame)
{
	if (reloadCheckFrame != frame) {
		reloadCheckFrame = frame;
		reloadFrame = weapon->GetReloadFrame();
	}
	return reloadFrame;
}

bool CCircuitUnit::IsDGunReady(int frame, float energy)
{
	return (dgun->GetReloadFrame() <= frame) && (dgunDef->GetCostE() < energy)
			&& (!dgunDef->IsStockpile() || (unit->GetStockpile() > 0));
}

bool CCircuitUnit::IsShieldCharged(float percent)
{
	return shield->GetShieldPower() > circuitDef->GetMaxShield() * percent;
}

bool CCircuitUnit::IsShieldLow()
{
	const float retShield = circuitDef->GetRetreatShield();
	return HasShield() && (retShield > 0.f) && !IsShieldCharged(retShield);
}

bool CCircuitUnit::IsJumpReady()
{
	return circuitDef->IsAbleToJump() && !(unit->GetRulesParamFloat("jumpReload", 1) < 1.f);
}

bool CCircuitUnit::IsJumping()
{
	return isAllowedToJump && (unit->GetRulesParamFloat("is_jumping", 0) > 0.f);
}

float CCircuitUnit::GetDamage()
{
	float dmg = circuitDef->GetPwrDamage();
	if (dmg < 1e-3f) {
		return 0.f;
	}
	if (unit->IsParalyzed() || IsDisarmed(manager->GetCircuit()->GetLastFrame())) {
		return 0.01f;
	}
	// TODO: Mind the slow down: dps * WeaponDef->GetReload / Weapon->GetReloadTime;
	return dmg;
}

float CCircuitUnit::GetShieldPower()
{
	if (shield != nullptr) {
		return shield->GetShieldPower();
	}
	return 0.f;
}

float CCircuitUnit::GetBuildSpeed()
{
	return circuitDef->GetBuildSpeed() * unit->GetRulesParamFloat("buildpower_mult", 1.f);
}

float CCircuitUnit::GetDGunRange()
{
	return dgun->GetRange() * unit->GetRulesParamFloat("comm_range_mult", 1.f);
}

float CCircuitUnit::GetHealthPercent()
{
	return unit->GetHealth() / unit->GetMaxHealth() - unit->GetCaptureProgress() * 16.f;
}

const CCircuitDef::SCommWeapons* CCircuitUnit::GetCommWeapons() const
{
	if (!circuitDef->IsDynamicComm() || (manager == nullptr)) {
		return nullptr;
	}
	if (commWeapons.isRead) {
		return &commWeapons;
	}
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	if ((commReadFrame >= 0) && (frame - commReadFrame < FRAMES_PER_SEC)) {
		return nullptr;
	}
	commReadFrame = frame;
	if (!CCircuitDef::ReadCommWeapons(circuit, unit, commWeapons)) {
		return nullptr;
	}
	// Checked against the game's unit stats in test games
	circuit->DLOG("COMM WEAPONS | %s | id: %i | range: %.0f (def %.0f) | dps: %.1f (def %.1f) | alpha: %.0f at %.0f",
			circuitDef->GetDef()->GetName(), id, commWeapons.maxRange, circuitDef->GetMaxRange(), commWeapons.dps,
			circuitDef->GetDps(), commWeapons.alpha, commWeapons.alphaRange);
	return &commWeapons;
}

float CCircuitUnit::GetFireRange(CCircuitDef::RangeType type) const
{
	const CCircuitDef::SCommWeapons* cw = GetCommWeapons();
	return (cw != nullptr) ? cw->range[static_cast<CCircuitDef::RangeT>(type)] : circuitDef->GetMaxRange(type);
}

float CCircuitUnit::GetFireRange() const
{
	const CCircuitDef::SCommWeapons* cw = GetCommWeapons();
	return (cw != nullptr) ? cw->maxRange : circuitDef->GetMaxRange();
}

float CCircuitUnit::GetFireDps() const
{
	const CCircuitDef::SCommWeapons* cw = GetCommWeapons();
	return (cw != nullptr) ? cw->dps : circuitDef->GetDps();
}

void CCircuitUnit::CmdRemove(std::vector<float>&& params, short options)
{
	unit->ExecuteCustomCommand(CMD_REMOVE, params, options);
}

void CCircuitUnit::CmdMoveTo(const AIFloat3& pos, short options, int timeout)
{
	if (IsPlanted()) {
		return;
	}
	++moveOrders;
//	unit->MoveTo(pos, options, timeout);
	unit->ExecuteCustomCommand(CMD_RAW_MOVE, {pos.x, pos.y, pos.z}, options, timeout);
}

void CCircuitUnit::CmdFightTo(const AIFloat3& pos, short options, int timeout)
{
	if (IsPlanted()) {
		return;
	}
	++moveOrders;
	unit->Fight(pos, options, timeout);
}

bool CCircuitUnit::CmdMoveOrJumpTo(const AIFloat3& pos, int timeout, float minJump)
{
	if (circuitDef->IsAttrMelee() && IsJumpReady()
		&& (GetPos(manager->GetCircuit()->GetLastFrame()).SqDistance2D(pos) > SQUARE(minJump)))
	{
		CmdJumpTo(pos, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, timeout);
		return true;
	}
	CmdMoveTo(pos, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, timeout);
	return false;
}

void CCircuitUnit::CmdJumpTo(const AIFloat3& pos, short options, int timeout)
{
	if (IsPlanted()) {
		return;
	}
	unit->ExecuteCustomCommand(CMD_JUMP, {pos.x, pos.y, pos.z}, options, timeout);
}

void CCircuitUnit::CmdAttackGround(const AIFloat3& pos, short options, int timeout)
{
	if (IsPlanted()) {
		return;
	}
	unit->ExecuteCustomCommand(CMD_ATTACK_GROUND, {pos.x, pos.y, pos.z}, options, timeout);
}

void CCircuitUnit::CmdAttack(CEnemyInfo* enemy, short options, int timeout)
{
	if (IsPlantHeld(enemy)) {
		return;
	}
	unit->Attack(enemy->GetUnit(), options, timeout);
}

void CCircuitUnit::CmdPatrolTo(const AIFloat3& pos, short options, int timeout)
{
	if (IsPlanted()) {
		return;
	}
	unit->PatrolTo(pos, options, timeout);
}

void CCircuitUnit::CmdWantedSpeed(float speed)
{
	unit->ExecuteCustomCommand(CMD_WANTED_SPEED, {speed});
}

void CCircuitUnit::CmdSetTarget(CEnemyInfo* enemy)
{
//	unit->ExecuteCustomCommand(CMD_UNIT_SET_TARGET, {(float)target->GetId()});
}

bool CCircuitUnit::IsPlantHeld(CEnemyInfo* enemy)
{
	if (!IsPlanted()) {
		return false;
	}
	// "plant": no move or fight orders; an attack on an enemy becomes ZK's set-target, which never moves. Sent once
	// per enemy (ClearTarget, on every new order from a task, lets it be sent again)
	if ((enemy != nullptr) && (enemy->GetId() != plant.targetId)) {
		plant.targetId = enemy->GetId();
		TRY_UNIT(manager->GetCircuit(), this,
			unit->ExecuteCustomCommand(CMD_UNIT_SET_TARGET, {(float)plant.targetId});
		)
	}
	return true;
}

void CCircuitUnit::CmdCancelTarget()
{
	plant.targetId = heldTargetId = -1;  // sent whatever it says: a task's ClearTarget clears it too
	unit->ExecuteCustomCommand(CMD_UNIT_CANCEL_TARGET, {});
}

void CCircuitUnit::CmdHoldTarget(int enemyId)
{
	if (enemyId == heldTargetId) {
		return;
	}
	heldTargetId = enemyId;
	TRY_UNIT(manager->GetCircuit(), this,
		if (enemyId >= 0) {
			unit->ExecuteCustomCommand(CMD_UNIT_SET_TARGET, {static_cast<float>(enemyId)});
		} else {
			unit->ExecuteCustomCommand(CMD_UNIT_CANCEL_TARGET, {});
		}
	)
}

void CCircuitUnit::CmdCloak(bool state)
{
	unit->ExecuteCustomCommand(CMD_WANT_CLOAK, {state ? 1.f : 0.f});  // personal
	unit->ExecuteCustomCommand(CMD_CLOAK_SHIELD, {state ? 1.f : 0.f});  // area
	unit->Cloak(state);
}

void CCircuitUnit::CmdPreventOverkill()
{
	// Only to a unit that has the command: on another the engine would queue it as an order
	std::vector<springai::CommandDescription*> cmdDescs = unit->GetSupportedCommands();
	const bool isHas = std::any_of(cmdDescs.begin(), cmdDescs.end(),
			[](springai::CommandDescription* desc) { return desc->GetId() == CMD_PREVENT_OVERKILL; });
	utils::free_clear(cmdDescs);
	if (isHas) {
		unit->ExecuteCustomCommand(CMD_PREVENT_OVERKILL, {4.f});  // "Prevent Overkill": whatever the fire state or order
	}
}

void CCircuitUnit::CmdFireAtRadar(bool state)
{
	unit->ExecuteCustomCommand(CMD_DONT_FIRE_AT_RADAR, {state ? 0.f : 1.f});
}

void CCircuitUnit::CmdFindPad(int timeout)
{
	unit->ExecuteCustomCommand(CMD_FIND_PAD, {}, 0, timeout);
}

void CCircuitUnit::CmdManualFire(short options, int timeout)
{
	unit->ExecuteCustomCommand(CMD_ONECLICK_WEAPON, {}, options, timeout);
}

void CCircuitUnit::CmdAirManualFire(const AIFloat3& pos, short options, int timeout)
{
	unit->ExecuteCustomCommand(CMD_AIR_MANUALFIRE, {pos.x, pos.y, pos.z}, options, timeout);
}

void CCircuitUnit::CmdPriority(float value)
{
	unit->ExecuteCustomCommand(CMD_PRIORITY, {value});
}

void CCircuitUnit::CmdMiscPriority(float value)
{
	unit->ExecuteCustomCommand(CMD_MISC_PRIORITY, {value});
}

void CCircuitUnit::CmdAirStrafe(float value)
{
	unit->ExecuteCustomCommand(CMD_AIR_STRAFE, {value});
}

void CCircuitUnit::CmdTerraform(std::vector<float>&& params)
{
	unit->ExecuteCustomCommand(CMD_TERRAFORM_INTERNAL, params);
}

void CCircuitUnit::Attack(CEnemyInfo* enemy, int timeout, bool isCloseIn)
{
	AttackCmd(enemy, timeout, isCloseIn || circuitDef->IsAttrMelee());
}

void CCircuitUnit::AttackInRange(CEnemyInfo* enemy, int tile, int timeout)
{
	targetTile = tile;
	AttackCmd(enemy, timeout, false);
}

void CCircuitUnit::NoteRetreatOrder(const char* order) const
{
	CCircuitAI* circuit = manager->GetCircuit();
	if (circuit->IsDebugLog() && (task != nullptr) && (task->GetType() == IUnitTask::Type::RETREAT)) {
		circuit->DLOG("RETREAT order: %s #%i at %.2f health gets a fight order (%s) while on its retreat",
				circuitDef->GetDef()->GetName(), id, const_cast<CCircuitUnit*>(this)->GetHealthPercent(), order);
	}
}

void CCircuitUnit::AttackCmd(CEnemyInfo* enemy, int timeout, bool isCloseIn)
{
	NoteRetreatOrder("attack");
	target = enemy;
	if (IsPlantHeld(enemy)) {
		return;
	}
	TRY_UNIT(manager->GetCircuit(), this,
		const AIFloat3& pos = enemy->GetPos();
		if (isCloseIn) {
			CmdMoveOrJumpTo(pos, timeout);
			unit->Attack(enemy->GetUnit(), UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY | UNIT_COMMAND_OPTION_SHIFT_KEY, timeout);
		} else {
			unit->Attack(enemy->GetUnit(), UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, timeout);
		}
		unit->Fight(pos, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY | UNIT_COMMAND_OPTION_SHIFT_KEY, timeout);  // los-cheat related
		CmdWantedSpeed(NO_SPEED_LIMIT);
		CmdSetTarget(target);
	)
}

void CCircuitUnit::Attack(CEnemyInfo* enemy, int tile, int timeout, bool isCloseIn)
{
	targetTile = tile;
	Attack(enemy, timeout, isCloseIn);
}

void CCircuitUnit::Attack(const AIFloat3& position, int timeout)
{
	NoteRetreatOrder("attack ground");
	const AIFloat3& pos = utils::get_radial_pos(position, SQUARE_SIZE * 8);
	if (IsPlanted()) {
		return;
	}
	TRY_UNIT(manager->GetCircuit(), this,
		if (circuitDef->IsAttrMelee()) {
			if (CmdMoveOrJumpTo(pos, timeout)) {
				unit->Fight(pos, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY | UNIT_COMMAND_OPTION_SHIFT_KEY, timeout);
			}
		} else {
			unit->Fight(pos, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, timeout);
		}
		CmdWantedSpeed(NO_SPEED_LIMIT);
	)
}

void CCircuitUnit::Attack(const AIFloat3& position, CEnemyInfo* enemy, int timeout)
{
	NoteRetreatOrder("attack at");
	const AIFloat3& pos = utils::get_radial_pos(position, SQUARE_SIZE * 8);
	if (IsPlantHeld(enemy)) {
		return;
	}
	TRY_UNIT(manager->GetCircuit(), this,
		if (circuitDef->IsAttrMelee()) {
			if (CmdMoveOrJumpTo(pos, timeout)) {
				unit->Fight(pos, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY | UNIT_COMMAND_OPTION_SHIFT_KEY, timeout);
			}
		} else {
			unit->Fight(pos, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, timeout);
		}
		unit->Attack(enemy->GetUnit(), UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY | UNIT_COMMAND_OPTION_SHIFT_KEY, timeout);
		unit->Fight(position, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY | UNIT_COMMAND_OPTION_SHIFT_KEY, timeout);  // los-cheat related
		CmdWantedSpeed(NO_SPEED_LIMIT);
		CmdSetTarget(target);
	)
}

void CCircuitUnit::Attack(const AIFloat3& position, CEnemyInfo* enemy, int tile, int timeout)
{
	target = enemy;
	targetTile = tile;
	Attack(position, enemy, timeout);
}

void CCircuitUnit::AttackFrom(const AIFloat3& firePos, CEnemyInfo* enemy, int tile, int timeout)
{
	NoteRetreatOrder("attack from");
	target = enemy;
	targetTile = tile;
	if (IsPlantHeld(enemy)) {
		return;
	}
	TRY_UNIT(manager->GetCircuit(), this,
		// Move, not Fight: go straight to the firing spot (weapons still shoot what's in range on the way);
		// melee jumps there when it can and the spot isn't close
		CmdMoveOrJumpTo(firePos, timeout, SPOT_JUMP_MIN);
		unit->Attack(enemy->GetUnit(), UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY | UNIT_COMMAND_OPTION_SHIFT_KEY, timeout);
		// Then fight from the spot (not toward the target's position: once it dies the unit stays put)
		unit->Fight(firePos, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY | UNIT_COMMAND_OPTION_SHIFT_KEY, timeout);
		CmdWantedSpeed(NO_SPEED_LIMIT);
		CmdSetTarget(target);
	)
}

void CCircuitUnit::AttackHere(CEnemyInfo* enemy, int tile, int timeout)
{
	NoteRetreatOrder("attack here");
	target = enemy;
	targetTile = tile;
	if (IsPlantHeld(enemy)) {
		return;
	}
	const AIFloat3& pos = GetPos(manager->GetCircuit()->GetLastFrame());
	TRY_UNIT(manager->GetCircuit(), this,
		unit->Attack(enemy->GetUnit(), UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, timeout);
		unit->Fight(pos, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY | UNIT_COMMAND_OPTION_SHIFT_KEY, timeout);
		CmdWantedSpeed(NO_SPEED_LIMIT);
		CmdSetTarget(target);
	)
}

void CCircuitUnit::FightFrom(const AIFloat3& firePos, CEnemyInfo* enemy, int tile, int timeout)
{
	NoteRetreatOrder("fight from");
	target = enemy;
	targetTile = tile;
	if (IsPlantHeld(enemy)) {
		return;
	}
	TRY_UNIT(manager->GetCircuit(), this,
		CmdMoveOrJumpTo(firePos, timeout, SPOT_JUMP_MIN);
		// Fight at the spot: shoots what comes into range (the set target first), stays put
		unit->Fight(firePos, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY | UNIT_COMMAND_OPTION_SHIFT_KEY, timeout);
		CmdWantedSpeed(NO_SPEED_LIMIT);
		CmdSetTarget(target);
	)
}

void CCircuitUnit::HoldFire(const AIFloat3& pos, CEnemyInfo* enemy, int tile, int timeout)
{
	NoteRetreatOrder("hold fire");
	target = enemy;
	targetTile = tile;
	// Fight to its own spot: stays put but keeps fight behaviours (auto-kiting, skirmishing)
	if (IsPlantHeld(enemy)) {
		return;
	}
	TRY_UNIT(manager->GetCircuit(), this,
		unit->Fight(pos, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, timeout);
		CmdWantedSpeed(NO_SPEED_LIMIT);
	)
}

void CCircuitUnit::Guard(CCircuitUnit* target, int timeout)
{
	if (IsPlanted()) {
		return;
	}
	TRY_UNIT(manager->GetCircuit(), this,
		unit->ExecuteCustomCommand(CMD_ORBIT, {(float)target->GetId(), 300.0f}, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, timeout);
//		unit->Guard(target->GetUnit(), UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, timeout);
//		CmdWantedSpeed(NO_SPEED_LIMIT);
	)
}

void CCircuitUnit::Gather(const AIFloat3& groupPos, int timeout)
{
	const AIFloat3& pos = utils::get_radial_pos(groupPos, SQUARE_SIZE * 8);
	if (IsPlanted()) {
		return;
	}
	TRY_UNIT(manager->GetCircuit(), this,
		CmdMoveTo(groupPos, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, timeout);
		CmdWantedSpeed(NO_SPEED_LIMIT);
		unit->PatrolTo(pos, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY | UNIT_COMMAND_OPTION_SHIFT_KEY, timeout);
	)
}

void CCircuitUnit::Morph()
{
	isMorphing = true;
	TRY_UNIT(manager->GetCircuit(), this,
		unit->ExecuteCustomCommand(CMD_MORPH, {});
		CmdMiscPriority(1);
	)
}

void CCircuitUnit::StopMorph()
{
	isMorphing = false;
	TRY_UNIT(manager->GetCircuit(), this,
		unit->ExecuteCustomCommand(CMD_MORPH_STOP, {});
		CmdMiscPriority(1);
	)
}

bool CCircuitUnit::IsUpgradable()
{
	// Only managed units (commanders) upgrade: a building such as a morphing geothermal has no manager
	if (manager == nullptr) {
		return false;
	}
	unsigned level = unit->GetRulesParamFloat("comm_level", 0.f);
	return manager->GetCircuit()->GetSetupManager()->HasModules(circuitDef, level);
}

void CCircuitUnit::Upgrade()
{
	isMorphing = true;
	/*
	 * @see
	 * gui_chili_commander_upgrade.lua
	 * unit_morph.lua
	 * unit_commander_upgrade.lua
	 * dynamic_comm_defs.lua
	 *
	 * Level = params[1]
	 * Chassis = params[2]
	 * AlreadyCount = params[3]
	 * NewCount = params[4]
	 * OwnedModules = params[5..N]
	 * NewModules = params[N+1..M]
	 */

	float level = unit->GetRulesParamFloat("comm_level", 0.f);
	float chassis = unit->GetRulesParamFloat("comm_chassis", 0.f);
	float alreadyCount = unit->GetRulesParamFloat("comm_module_count", 0.f);

	assert(manager != nullptr);
	const std::vector<float>& newModules = manager->GetCircuit()->GetSetupManager()->GetModules(circuitDef, level);

	std::vector<float> upgrade;
	upgrade.push_back(level);
	upgrade.push_back(chassis);
	upgrade.push_back(alreadyCount);
	upgrade.push_back(newModules.size());

	for (int i = 1; i <= alreadyCount; ++i) {
		std::string modId = utils::int_to_string(i, "comm_module_%i");
		float value = unit->GetRulesParamFloat(modId.c_str(), -1.f);
		if (value != -1.f) {
			upgrade.push_back(value);
		}
	}

	upgrade.insert(upgrade.end(), newModules.begin(), newModules.end());

	TRY_UNIT(manager->GetCircuit(), this,
		unit->ExecuteCustomCommand(CMD_MORPH_UPGRADE_INTERNAL, upgrade);
		CmdMiscPriority(1);
	)
}

void CCircuitUnit::StopUpgrade()
{
	isMorphing = false;
	TRY_UNIT(manager->GetCircuit(), this,
		unit->ExecuteCustomCommand(CMD_UPGRADE_STOP, {});
		CmdMiscPriority(1);
	)
}

#ifdef DEBUG_VIS
void CCircuitUnit::Log()
{
	if (task != nullptr) {
		task->Log();
	}
	CCircuitAI* circuit = manager->GetCircuit();
	circuit->LOG("unit: %lx | id: %i | %s", this, id, circuitDef->GetDef()->GetName());
	auto commands = unit->GetCurrentCommands();
	for (springai::Command* c : commands) {
		circuit->LOG("command: %i | type: %i | id: %i", c->GetCommandId(), c->GetType(), c->GetId());
	}
	utils::free_clear(commands);
}
#endif

} // namespace circuit
