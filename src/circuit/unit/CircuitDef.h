/*
 * CircuitDef.h
 *
 *  Created on: Dec 9, 2014
 *      Author: rlcevg
 */

#ifndef SRC_CIRCUIT_UNIT_CIRCUITDEF_H_
#define SRC_CIRCUIT_UNIT_CIRCUITDEF_H_

#include "terrain/TerrainData.h"
#include "unit/CircuitWDef.h"
#include "util/MaskHandler.h"

#include "UnitDef.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>
#include <array>
#include <memory>
#include <vector>

namespace springai {
	class Unit;
	class WeaponMount;
}

namespace circuit {

class CCircuitAI;

#define ROLE_TYPE(x)	static_cast<CCircuitDef::RoleT>(CCircuitDef::RoleType::x)

class CWeaponDef;
class CCircuitDef;

/*
 * behaviour.json "target_tiers" (CPriorityArtyTask): a gun's priority list. Each enemy type gets the first tier
 * it matches, once for "in LOS" and once for "not in LOS", when the config is read (CFactoryManager::ReadConfig)
 */
struct STargetPriority {
	static constexpr int NO_TIER = -1;
	using Tiers = std::array<int, 2>;  // [0]: not in LOS, [1]: in LOS
	std::vector<Tiers> tierOf;  // by enemy CCircuitDef::Id; NO_TIER: not a target
	Tiers unknownTier = {NO_TIER, NO_TIER};  // enemies of unknown type (radar dots)
	std::vector<bool> isSplash;  // per tier: value is the cost of enemy buildings within splash of the aim point
	bool hasSplash = false;  // any tier is
	// Friendly guard (a box along the line of fire around the aim point): AoE + guardSide x distance sideways,
	// AoE + guardAlong along the line. Shells scatter mostly along the line (accuracy changes the launch pitch)
	float guardSide = 0.035f;
	float guardAlong = 300.f;
	float turnYaw = 4.f;  // turret turn rates, degrees a second
	float turnPitch = 2.f;  // 0: pitch is free (a spinning barrel lines up by itself)
	bool isTurnFlip = false;  // fires backwards: never turns its heading more than 90 degrees
	float turnHalfValue = 0.f;  // > 0: this many seconds of turning halve a target's value (turning costs fire rate)
	float splashRadius = -1.f;  // radius for splash value; < 0: the weapon's AoE
	float shotGrace = 10.f;  // seconds: a shot is due within turning + 1 reload + this
	float mobileMove = -1.f;  // >= 0: a mobile unit that would move further during the shell's flight ranks last
	bool isHighArc = false;  // trajectory toggle: the high arc for a building the low arc can't reach over terrain
	// "beam" (Starlight): a satellite beam, always on while undocked, burns wherever it points
	float beamHeight = 0.f;  // > 0: beam mode; the satellite's height above the base
	float beamRange = 0.f;  // the beam's reach from the satellite (3D)
	float beamDps = 4500.f;  // steady beam damage a second

	int GetTier(const CCircuitDef* edef, bool isInLos) const;
	bool IsSplash(int tier) const { return (tier >= 0) && (tier < (int)isSplash.size()) && isSplash[tier]; }
	bool IsBeam() const { return beamHeight > 0.f; }
};

class CCircuitDef {
public:
	using Id = int;
	enum class RangeType: char {AIR = 0, LAND = 1, WATER = 2, _SIZE_};
	enum class ThreatType: char {AIR = 0, LAND = 1, WATER = 2, CLOAK = 3, SHIELD = 4, _SIZE_};
	using RangeT = std::underlying_type<RangeType>::type;
	using ThreatT = std::underlying_type<ThreatType>::type;

	// TODO: Rebuild response system on unit vs unit basis (opposed to role vs role).
	// Not implemented: mine, transport
	// No special task: air, sub, static, heavy, comm
	enum class RoleType: CMaskHandler::Type {NONE = -1,
		BUILDER = 0, SCOUT, RAIDER, RIOT,
		ASSAULT, SKIRM, ARTY, AA,
		AS, AH, BOMBER, SUPPORT,
		MINE, TRANS, AIR, SUB,
		STATIC, HEAVY, SUPER, COMM};
	enum RoleMask: CMaskHandler::Mask {NONE = 0x00000000,
		BUILDER = 0x00000001, SCOUT = 0x00000002, RAIDER = 0x00000004, RIOT    = 0x00000008,
		ASSAULT = 0x00000010, SKIRM = 0x00000020, ARTY   = 0x00000040, AA      = 0x00000080,
		AS      = 0x00000100, AH    = 0x00000200, BOMBER = 0x00000400, SUPPORT = 0x00000800,
		MINE    = 0x00001000, TRANS = 0x00002000, AIR    = 0x00004000, SUB     = 0x00008000,
		STATIC  = 0x00010000, HEAVY = 0x00020000, SUPER  = 0x00040000, COMM    = 0x00080000};
	using RoleT = std::underlying_type<RoleType>::type;
	using RoleM = std::underlying_type<RoleMask>::type;

	/*
	 * MELEE:     always move close to target, disregard attack range
	 * BOOST:     boost speed on retreat
	 * NO_JUMP:   disable jump on retreat
	 * NO_STRAFE: isable gunship's strafe
	 * STOCK:     stockpile weapon before any task
	 * SIEGE:     mobile units use Fight instead of Move; arty ignores siege buildings
	 * RET_HOLD:  hold fire on retreat
	 * RET_FIGHT: fight on retreat
	 * JUMP:      enable jump on regular move
	 * DG_COST:   DGun by metal cost instead of by threat
	 * DG_STILL:  hold still after DGun activation
	 * ANTI_STAT: only static targets
	 * REARM:     use CMD_FIND_PAD when weapon is not ready
	 * NO_DGUN:   do not use DGun
	 * PRIO_REPAIR: builders rush to repair when damaged (same as heavy role)
	 * GUARDED:   gets a guard slot like an early builder (behaviour.json "guard"); never guards others itself
	 * NO_FORM:   never takes a slot in a squad's line formation (behaviour.json "formation"): walks the path as before
	 * CLOAK_ROUTE: in an anti-heavy squad, routes while cloaked on the decloak layer with no threat cap (old behaviour);
	 *            without it a cloaked anti-heavy routes, picks stand-off spots and flees on the normal threat map
	 *            (mines always route as with it)
	 * PLANT:     never moves (no move, fight, jump or gather orders) while its target or an armed enemy it can hit is
	 *            in LOS and in its weapon range, or a "plant".threats enemy seen lately has it in its weapon range
	 *            (behaviour.json "plant"; CMilitaryManager::UpdatePlant)
	 * LIGHT_PLANT: PLANT for targets only, released to move by a retreat, an escape or a too-threatened spot
	 *            (behaviour.json "light_plant"; CMilitaryManager::UpdatePlant). PLANT wins if both. A per-unit
	 *            "light_plant" block sets it too
	 * KITE:      an enemy of this type is kited: our ranged units with firing spots keep out of quota.kite x their range
	 *            of it, whatever they target (IFighterTask::FindFireSpot)
	 * PROTECT:   an anti-heavy squad or artillery task holding a unit of this type is a protect ward (quota.protect)
	 * SOLO_HUNT: a solo hunter (quota.solo_hunt) whatever its role, so raid defence uses it as a riot: it anchors at a
	 *            site and cuts the reserve's target, and it is never one of the reserve's raiders
	 * ALWAYS_MELEE: an enemy of this type is closed in on: our armed ground scouts, raiders, assaults and riots attack
	 *            it as if they had MELEE (close firing spots right next to it; IFighterTask::IsCloseIn), up to the melee
	 *            cap (quota.attack_melee_max; the rest from range). Its death blast is ignored (quota.attack_melee_blast),
	 *            for melee units too. Not on aircraft; "kite" on the same type wins
	 * NO_RAID_DEF: never part of raid defence (quota.raid_defence): not a picket, converge or recruit, not anchored as
	 *            a riot (a solo hunter still hunts)
	 * NO_CHASE:  drops an enemy raider or scout beyond its weapon range that moves away at a third of our speed or more
	 *            (others: 0.8; ISquadTask::IsRunningAway), in raid, raid defence and cluster fights
	 * BIG_ANY:   economy.builder_jobs.big_assist: an ally's frame of this type counts and gets our builders at any range
	 *            (big_assist_ally 0 too), not only within big_assist_ally of our base. The type must cost big_assist or more
	 */
	enum class AttrType: RoleT {NONE = -1,
		MELEE = 0, BOOST, NO_JUMP, NO_STRAFE,
		STOCK, SIEGE, RET_HOLD, RET_FIGHT,
		JUMP, DG_COST, DG_STILL, ANTI_STAT,
		REARM, NO_DGUN, PRIO_REPAIR, GUARDED, RAID_TARGET, NO_FORM, CLOAK_ROUTE, PLANT, KITE, PROTECT, SOLO_HUNT,
		LIGHT_PLANT, ALWAYS_MELEE, NO_RAID_DEF, BIG_ANY, NO_CHASE, _SIZE_};
	enum AttrMask: RoleM {
		MELEE = 0x00000001, BOOST   = 0x00000002, NO_JUMP  = 0x00000004, NO_STRAFE = 0x00000008,
		STOCK = 0x00000010, SIEGE   = 0x00000020, RET_HOLD = 0x00000040, RET_FIGHT = 0x00000080,
		JUMP  = 0x00000100, DG_COST = 0x00000200, DG_STILL = 0x00000400, ANTI_STAT = 0x00000800,
		REARM = 0x00001000, NO_DGUN = 0x00002000, PRIO_REPAIR = 0x00004000, GUARDED = 0x00008000,
		RAID_TARGET = 0x00010000, NO_FORM = 0x00020000, CLOAK_ROUTE = 0x00040000,
		PLANT = 0x00080000, KITE = 0x00100000, PROTECT = 0x00200000, SOLO_HUNT = 0x00400000,
		LIGHT_PLANT = 0x00800000, ALWAYS_MELEE = 0x01000000, NO_RAID_DEF = 0x02000000, BIG_ANY = 0x04000000,
		NO_CHASE = 0x08000000};
	using AttrT = std::underlying_type<AttrType>::type;
	using AttrM = std::underlying_type<AttrMask>::type;

	enum FireType: int {HOLD = 0, RETURN = 1, OPEN = 2, _SIZE_};

	static RoleM GetMask(RoleT type) { return CMaskHandler::GetMask(type); }
	// Which of a weapon's ranges (GetMaxRange) reaches a unit of type cdef (nullptr: unknown, as land) standing at pos
	static RangeType GetRangeType(const CCircuitDef* cdef, const springai::AIFloat3& pos);

	using RoleName = const CMaskHandler::MaskName;
	using AttrName = std::map<std::string, AttrType>;
	using FireName = std::map<std::string, FireType>;
	static RoleName& GetRoleNames() { return *roleNames; }
	static AttrName& GetAttrNames() { return attrNames; }
	static FireName& GetFireNames() { return fireNames; }

	static void InitStatic(CCircuitAI* circuit, CMaskHandler* roleMasker);

//	CCircuitDef(const CCircuitDef& that) = delete;
	CCircuitDef& operator=(const CCircuitDef&) = delete;
	CCircuitDef(CCircuitAI* circuit, springai::UnitDef* def, std::unordered_set<Id>& buildOpts,
			springai::Resource* resM, springai::Resource* resE);
	virtual ~CCircuitDef();

	void Init(CCircuitAI* circuit);
	void HandOver(int skirmishAIId);  // the AI that made it leaves: its engine access becomes another's

	Id GetId() const { return id; }
	springai::UnitDef* GetDef() const { return def; }

	void SetMainRole(RoleT type) { mainRole = type; }
	RoleT GetMainRole() const { return mainRole; }
	void AddEnemyRole(RoleT type) { enemyRole |= GetMask(type); }
	void AddEnemyRoles(RoleM mask) { enemyRole |= mask; }
	void DelEnemyRoles(RoleM mask) { enemyRole &= ~mask; }
	bool IsEnemyRoleAny(RoleM value) const { return (enemyRole & value) != 0; }
	// A raider or scout: its main role or one bound to it (cloaked_raider), or a later entry of its role list (Halberd:
	// assault, raider). It reads our own role mask too, so a "raider" or "scout" attribute (given for our scout quota)
	// makes enemies of that type count as raiders for the raid task, the attack task's raid factor and raid defence
	bool IsRaiderOrScout() const {
		return IsRoleRaider() || IsRoleScout() || IsEnemyRoleAny(RoleMask::RAIDER | RoleMask::SCOUT);
	}

	void AddAttribute(AttrType type) { attr |= GetMask(static_cast<AttrT>(type)); }
	void AddRole(RoleT type) { AddRole(type, type); }
	void AddRole(RoleT type, RoleT bindType);
	bool IsRespRoleAny(RoleM value)     const { return (respRole & value) != 0; }
//	bool IsRoleAny(RoleM value)     const { return (role & value) != 0; }
//	bool IsRoleEqual(RoleM value)   const { return role == value; }
//	bool IsRoleContain(RoleM value) const { return (role & value) == value; }

	bool IsRoleBuilder()  const { return role & RoleMask::BUILDER; }
	bool IsRoleScout()    const { return role & RoleMask::SCOUT; }
	bool IsRoleRaider()   const { return role & RoleMask::RAIDER; }
	bool IsRoleRiot()     const { return role & RoleMask::RIOT; }
	bool IsRoleAssault()  const { return role & RoleMask::ASSAULT; }
	bool IsRoleSkirm()    const { return role & RoleMask::SKIRM; }
	bool IsRoleArty()     const { return role & RoleMask::ARTY; }
	bool IsRoleAA()       const { return role & RoleMask::AA; }
	bool IsRoleAS()       const { return role & RoleMask::AS; }
	bool IsRoleAH()       const { return role & RoleMask::AH; }
	bool IsRoleBomber()   const { return role & RoleMask::BOMBER; }
	bool IsRoleSupport()  const { return role & RoleMask::SUPPORT; }
	bool IsRoleMine()     const { return role & RoleMask::MINE; }
	bool IsRoleTrans()    const { return role & RoleMask::TRANS; }
	bool IsRoleAir()      const { return role & RoleMask::AIR; }
	bool IsRoleSub()      const { return role & RoleMask::SUB; }
	bool IsRoleStatic()   const { return role & RoleMask::STATIC; }
	bool IsRoleHeavy()    const { return role & RoleMask::HEAVY; }
	bool IsRoleSuper()    const { return role & RoleMask::SUPER; }
	bool IsRoleComm()     const { return role & RoleMask::COMM; }

	bool IsAttrMelee()    const { return attr & AttrMask::MELEE; }
	bool IsAttrBoost()    const { return attr & AttrMask::BOOST; }
	bool IsAttrNoJump()   const { return attr & AttrMask::NO_JUMP; }
	bool IsAttrNoStrafe() const { return attr & AttrMask::NO_STRAFE; }
	bool IsAttrStock()    const { return attr & AttrMask::STOCK; }
	bool IsAttrSiege()    const { return attr & AttrMask::SIEGE; }
	bool IsAttrRetHold()  const { return attr & AttrMask::RET_HOLD; }
	bool IsAttrRetFight() const { return attr & AttrMask::RET_FIGHT; }
	bool IsAttrJump()     const { return attr & AttrMask::JUMP; }
	bool IsAttrDGCost()   const { return attr & AttrMask::DG_COST; }
	bool IsAttrDGStill()  const { return attr & AttrMask::DG_STILL; }
	bool IsAttrAntiStat() const { return attr & AttrMask::ANTI_STAT; }
	bool IsAttrRearm()    const { return attr & AttrMask::REARM; }
	bool IsAttrNoDGun()   const { return attr & AttrMask::NO_DGUN; }
	bool IsAttrPrioRepair() const { return attr & AttrMask::PRIO_REPAIR; }
	bool IsAttrGuarded()    const { return attr & AttrMask::GUARDED; }
	bool IsAttrRaidTarget() const { return attr & AttrMask::RAID_TARGET; }
	bool IsAttrNoForm()     const { return attr & AttrMask::NO_FORM; }
	bool IsAttrCloakRoute() const { return attr & AttrMask::CLOAK_ROUTE; }
	bool IsAttrPlant()      const { return attr & AttrMask::PLANT; }
	bool IsAttrLightPlant() const { return attr & AttrMask::LIGHT_PLANT; }
	bool IsAttrKite()       const { return attr & AttrMask::KITE; }
	bool IsAttrProtect()    const { return attr & AttrMask::PROTECT; }
	bool IsAttrSoloHunt()   const { return attr & AttrMask::SOLO_HUNT; }
	bool IsAttrAlwaysMelee() const { return attr & AttrMask::ALWAYS_MELEE; }
	bool IsAttrNoRaidDef()  const { return attr & AttrMask::NO_RAID_DEF; }
	bool IsAttrNoChase()    const { return attr & AttrMask::NO_CHASE; }
	bool IsAttrBigAny()     const { return attr & AttrMask::BIG_ANY; }
	bool IsAttrAny(AttrM value) const { return (attr & value) != 0; }

	bool IsHoldFire()   const { return fireState == FireType::HOLD; }
	bool IsReturnFire() const { return fireState == FireType::RETURN; }
	bool IsOpenFire()   const { return fireState == FireType::OPEN; }

	const std::unordered_set<Id>& GetBuildOptions() const { return buildOptions; }
	float GetBuildDistance() const { return buildDistance; }
	float GetBuildSpeed() const { return buildSpeed; }
	inline bool CanBuild(Id buildDefId) const {	return buildOptions.find(buildDefId) != buildOptions.end(); }
	inline bool CanBuild(CCircuitDef* buildDef) const { return CanBuild(buildDef->GetId()); }
	int GetCount() const { return count; }

	void Inc() { ++count; }
	void Dec() { --count; }

	CCircuitDef& operator++();     // prefix  (++C): no parameter, returns a reference
//	CCircuitDef  operator++(int);  // postfix (C++): dummy parameter, returns a value
	CCircuitDef& operator--();     // prefix  (--C): no parameter, returns a reference
//	CCircuitDef  operator--(int);  // postfix (C--): dummy parameter, returns a value
	bool operator==(const CCircuitDef& rhs) { return id == rhs.id; }
	bool operator!=(const CCircuitDef& rhs) { return id != rhs.id; }

	void SetMaxThisUnit(int value) { maxThisUnit = value; }
	int GetMaxThisUnit() const { return maxThisUnit; }
	void SetSinceFrame(int frame) { sinceFrame = frame; }
	// behaviour.json "limit": units of ours (nanoframes too) and queued builder jobs that haven't placed theirs
	bool IsAvailable() const { return maxThisUnit > count + queued; }
	void IncQueued() { ++queued; }
	void DecQueued() { --queued; }
	bool IsAvailable(int frame) const { return IsAvailable() && (frame >= sinceFrame); }

	void IncBuild() { ++buildCounts; }
	void DecBuild() { --buildCounts; }
	int GetBuildCount() const { return buildCounts; }

	void RemDGun();
	bool HasDGun() const { return hasDGun; }
	bool HasDGunAA() const { return hasDGunAA; }
	CWeaponDef* GetDGunDef() const { return dgunDef; }
	springai::WeaponMount* GetDGunMount() const { return dgunMount; }
	springai::WeaponMount* GetShieldMount() const { return shieldMount; }
	springai::WeaponMount* GetWeaponMount() const { return weaponMount; }
	float GetPwrDamage() const { return pwrDmg; }  // ally
	float GetThrDamage() const { return thrDmg; }  // enemy
	float GetAoe() const { return aoe; }  // the largest of its weapons'
	// Area of effect (radius) of what it fires on its own: its weapons' radii weighted by their dps, manual fire
	// (D-gun) and shields left out, so one big splash weapon it seldom fires (a strider's manual-fire or landing
	// weapon) doesn't make it area damage. A mobile bomb: its explosion's
	float GetFireAoe() const { return fireAoe; }
	// A shot's damage averaged over its weapons, manual fire (D-gun) and shields left out, paralyzers 0
	float GetShotDamage() const { return shotDmg; }
	// Death explosion (explodeAs): radius, and full damage at its centre (the worst over armour types); 0: none
	float GetDeathAoe() const { return deathAoe; }
	float GetDeathDamage() const { return deathDmg; }
	// A mobile unit with no weapon of its own: its death explosion is its weapon (skuttle, imp, snitch)
	bool IsDeathBomb() const { return isDeathBomb; }
	float GetPower() const { return power; }
	float GetThreat() const { return threat; }
	// The type's threat before any thr_mod (the "raw" threat the config comments give): guard.summon.min_threat
	float GetRawThreat() const { return rawThreat; }
	// How much one enemy of this type counts in the threat map's enemy unit count (CThreatMap squad layers):
	// its thr_mod, at most 1, so types the config barely fears (artillery, bombers) barely count
	float GetCountWeight() const { return std::min(std::max(thrMod, 0.f), 1.f); }
	float GetMinRange() const { return minRange; }
	float GetMaxRange(RangeType type) const { return maxRange[static_cast<RangeT>(type)]; }
	float GetMaxRange() const { return maxRange[static_cast<RangeT>(maxRangeType)]; }
	// Its reach at units on the ground: the longer of its land and water ranges
	float GetGroundRange() const { return std::max(GetMaxRange(RangeType::LAND), GetMaxRange(RangeType::WATER)); }
	int GetThreatRange(ThreatType type) const { return threatRange[static_cast<ThreatT>(type)]; }
	// A dynamic commander's fitted weapons (rules params comm_weapon_id_1 and _2, comm_weapon_manual_N; its def's own
	// weapons aren't the fitted ones), for its fire range, its time to kill (CCircuitUnit::GetFireRange,
	// CBuilderManager's commander attack) and its threat and influence reach
	struct SCommWeapons {
		// The automatic weapons' range by RangeType, x comm_range_mult; 0: none hits that type
		std::array<float, static_cast<RangeT>(RangeType::_SIZE_)> range = {0.f, 0.f, 0.f};
		float maxRange = 0.f;
		float dps = 0.f;  // the automatic weapons', x comm_damage_mult
		float alpha = 0.f;  // one salvo of its manual-fire weapon, x comm_damage_mult; 0: none fitted
		float alphaRange = 0.f;  // that weapon's range, x comm_range_mult
		float reach = 0.f;  // the longest range of all of them, the manual-fire one too (threat and influence maps)
		float reachAoe = 0.f;  // that weapon's AoE
		bool isRead = false;  // the rules params were there (some weapon fitted)
	};
	// false: no weapon id in its rules params (not a dynamic commander, or out of LOS for an enemy)
	static bool ReadCommWeapons(CCircuitAI* circuit, springai::Unit* unit, SCommWeapons& out);
	// One weapon's numbers, worked out once per weapon def and kept on it; nullptr: no such def
	static const CWeaponDef::SStats* GetWeaponStats(CCircuitAI* circuit, int weaponDefId);
	// Damage a second of all its weapons (dynamic commanders: averaged over the chassis's weapon list, so of little use;
	// SCommWeapons has the fitted ones)
	float GetDps() const { return dps; }
	bool IsDynamicComm() const { return isDynamicComm; }
	float GetShieldRadius() const { return shieldRadius; }
	float GetMaxShield() const { return maxShield; }
	float GetShieldRegen() const { return shieldRegen; }  // charge per second
	// Shield-fed weapon (customParam shield_drain: Felon): the charge it spends a second at full fire rate; 0: none
	float GetShieldDrain() const { return shieldDrain; }
	bool IsShieldLinked() const { return isShieldLinked; }  // its shield shares charge with touching ones (not "unlinked")
	int GetFireState() const { return fireState; }
	int GetReloadTime() const { return reloadTime; }
	bool IsLongReload() const;  // 5 s or more (anti-heavy: fires at what it sees, steps back while reloading)
	int GetBurstFrames() const { return burstFrames; }  // frames from a burst's first shot to its last, longest weapon
	// Its one weapon, shields and fake ones (Zero-K's fake_weapon) aside: the mount index on the unit, its reload and
	// the frames from a burst's first shot to its last. nullptr: none, or more than one
	struct SFireWeapon {
		int mountId = -1;
		int reload = 0;  // frames
		int burst = 0;  // frames
	};
	const SFireWeapon* GetSoleFireWeapon() const { return (fireCount == 1) ? &soleFire : nullptr; }
	// The reload rule (quota.reload_threat_min, CEnemyManager::ReadConfig): as an enemy, while its sole weapon reloads
	// it is no threat on the raid view (CEnemyUnit::UpdateReload)
	void SetReloadThreat(bool value) { isReloadThreat = value; }
	bool IsReloadThreat() const { return isReloadThreat; }
	// Prefers local ridges while behaviour.json "spider_high_ground" is on (CTerrainManager::GetHighGround)
	void SetHighGround(bool value) { isHighGround = value; }
	bool IsHighGround() const { return isHighGround; }
	// A heavy or commander a unit of this type can shoot: role, target category, anti-static, air
	bool IsQuarry(const CCircuitDef* edef) const;
	int GetCategory() const { return category; }
	int GetTargetCategory() const { return targetCategory; }
	int GetNoChaseCategory() const { return noChaseCategory; }

	void ModPower(float mod) { pwrDmg *= mod; power *= mod; }
	void ModThreat(float mod) { thrDmg *= mod; threat *= mod; thrMod *= mod; }
	// What the ally team's shared objects set on the types of the AI that made them (CThreatMap, CEnemyManager, CEnergyGrid)
	void CopyTeamValues(const CCircuitDef& that) {
		threatRange = that.threatRange;
		jumpReach = that.jumpReach;
		jumpThreatExtra = that.jumpThreatExtra;
		isReloadThreat = that.isReloadThreat;
		isPylon = that.isPylon;
	}
	void SetThreatRange(ThreatType type, int range) { threatRange[static_cast<ThreatT>(type)] = range; }
	void SetFireState(FireType ft) { fireState = ft; }
	void SetReloadTime(int time) { reloadTime = time; }

	STerrainMapImmobileType::Id GetImmobileId() const { return immobileTypeId; }
	STerrainMapMobileType::Id GetMobileId() const { return mobileTypeId; }

	void SetIgnore(bool value) { isIgnore = value; }
	bool IsIgnore() const { return isIgnore; }

	bool IsAttacker()   const { return isAttacker; }
	bool HasAntiAir()   const { return hasAntiAir; }
	bool HasAntiLand()  const { return hasAntiLand; }
	bool HasAntiWater() const { return hasAntiWater; }
	bool IsAlwaysHit()  const { return isAlwaysHit; }
	// Its longest-range ground weapon arcs over terrain (CWeaponDef::IsHighTrajectory: Rogue, Recluse, artillery)
	bool IsHighTrajectory() const { return isHighTrajectory; }
	// Its longest-range ground weapon's flat range against a target dh elmos above it (below: dh < 0), as the engine's
	// range test shortens it (CWeapon::TestRange, x heightmod): a sphere either way, cylinder targeting, a Cannon's
	// ballistic range (ballistics::CannonRange; its gain downhill left out), a starburst's linear one (its gain uphill
	// left out). Never more than range; aircraft: range
	float GetRangeAt(float range, float dh) const;
	// The longest-range ground weapon is a Cannon: its shell (elmo/s, elmo/s^2); speed 0: not a Cannon
	float GetLandShellSpeed() const { return landShellSpeed; }
	float GetLandShellGravity() const { return landShellGravity; }
	// The range of the weapon a unit's reload is read from (CCircuitUnit::GetReloadFrame: its shortest-range one)
	float GetReloadWeaponRange() const { return reloadWeaponRange; }
	// Frames: the slowest reload of its weapons, manual-fire and shields aside (UpdateStalls waits on it with several)
	int GetLongestReload() const { return longestReload; }

	bool IsMobile()        const { return speed > .1f; }
	bool IsAbleToFly()     const { return isAbleToFly; }
	bool IsPlane()         const { return isPlane; }
	bool IsFloater()       const { return isFloater; }
	bool IsSubmarine()     const { return isSubmarine; }
	bool IsAmphibious()    const { return isAmphibious; }
	bool IsLander()        const { return isLander; }
	bool IsSonarStealth()  const { return isSonarStealth; }
	bool IsTurnLarge()     const { return isTurnLarge; }
	bool IsAbleToCloak()   const { return isAbleToCloak; }
	bool IsAbleToJump()    const { return isAbleToJump; }
	// customParams.mobilebuilding: static, but not a building to Zero-K (Claw mines, missiles, terraform points, the
	// temporary shield)
	bool IsMobileBuilding() const { return isMobileBuilding; }
	// A building that builds missiles and launches them (Zero-K's customParams.missile_silo_capacity), not a factory
	bool IsMissileSilo() const { return isMissileSilo; }
	bool IsAbleToRepair()  const { return isAbleToRepair; }
	bool IsRepairable()    const { return isRepairable; }
	bool IsAbleToReclaim() const { return isAbleToReclaim; }
	bool IsAbleToAssist()  const { return isAbleToAssist; }
	bool IsAssistable()    const { return buildTime < 1e6f; }
	bool IsBuilder()       const { return !buildOptions.empty(); }

	void SetIsMex(bool value) { isMex = value; }
	bool IsMex() const { return isMex; }
	void SetIsPylon(bool value) { isPylon = value; }
	bool IsPylon() const { return isPylon; }
	void SetIsAssist(bool value) { isAssist = value; }
	bool IsAssist() const { return isAssist; }
	// An armed building that is armoured (takes armoredMultiple damage) while closed: Zero-K's pop-up turrets.
	// The AI can't read an enemy's armoured state; CArtilleryTask::IsPopupShut guesses it
	bool IsPopup() const { return isPopup; }
	// A pop-up opened by its on/off switch (onoffable: Desolator, Lucifer), not by aiming (Faraday, Gauss, Hacksaw)
	bool IsPopupSwitch() const { return isPopupSwitch; }

	float GetHealth()    const { return health; }
	float GetSpeed()     const { return speed; }
	float GetLosRadius() const { return losRadius; }
	float GetCostM()     const { return costM; }
	float GetCostE()     const { return costE; }
	float GetCloakCost() const { return cloakCost; }
	float GetStockCost() const { return stockCost; }
	float GetBuildTime() const { return buildTime; }
//	float GetAltitude()  const { return altitude; }
	float GetJumpRange() const { return jumpRange; }
	// Zero-K jump defs (customparams; unitdefs_post fills the defaults): flight speed (elmos per frame along the arc),
	// the arc's height above the line from start to landing (elmos), reload after landing (frames; 0 with charges)
	float GetJumpSpeed()  const { return jumpSpeed; }
	float GetJumpHeight() const { return jumpHeight; }
	int GetJumpReload()   const { return jumpReload; }
	// Elmos its jump adds to its threat range while ready: quota.jump_threat (or its behaviour "jump_threat") x jump
	// range (CThreatMap)
	void SetJumpReach(float value) { jumpReach = value; }
	float GetJumpReach() const { return jumpReach; }
	// Threat-map squares the jump adds to GetThreatRange while it is ready (CThreatMap: the jump's reach is added to the
	// weapon range before rounding); 0 for CLOAK and SHIELD
	void SetJumpThreatExtra(ThreatType type, int extra) { jumpThreatExtra[static_cast<ThreatT>(type)] = extra; }
	int GetJumpThreatExtra(ThreatType type) const { return jumpThreatExtra[static_cast<ThreatT>(type)]; }

	void SetRetreat(float value) { retreat = value; }
	float GetRetreat()   const { return retreat; }  // health share, nothing to do with the shield
	// behaviour.json per unit "retreat_shield": share of max shield at or below which it retreats, whatever its
	// health; unset = retreat.shield[0], 0 = never retreats for its shield. Resolved and clamped to [0, 0.9] at
	// load (CMilitaryManager, CBuilderManager)
	void SetRetreatShield(float value) { retreatShield = value; }
	float GetRetreatShield() const { return retreatShield; }
	// behaviour.json per unit "artillery_flee_margin"; unset = use the "artillery" block's value
	void SetArtyFleeMargin(float value) { artyFleeMargin = value; isArtyFleeMarginSet = true; }
	float GetArtyFleeMargin(float defaultValue) const { return isArtyFleeMarginSet ? artyFleeMargin : defaultValue; }
	// behaviour.json per unit "antiheavy_flee_margin"; unset = use the "antiheavy" block's value
	void SetAhFleeMargin(float value) { ahFleeMargin = value; isAhFleeMarginSet = true; }
	float GetAhFleeMargin(float defaultValue) const { return isAhFleeMarginSet ? ahFleeMargin : defaultValue; }
	// behaviour.json per unit "builder_flee_margin"; unset = use retreat.builder_flee's margin
	void SetBuilderFleeMargin(float value) { builderFleeMargin = value; isBuilderFleeMarginSet = true; }
	float GetBuilderFleeMargin(float defaultValue) const { return isBuilderFleeMarginSet ? builderFleeMargin : defaultValue; }
	// behaviour.json per unit "light_plant": {"danger", "reach"}; < 0 = unset, use the "light_plant" block's value
	void SetLightPlant(float danger, float reach) { lightPlantDanger = danger; lightPlantReach = reach; }
	float GetLightPlantDanger(float defaultValue) const { return (lightPlantDanger < 0.f) ? defaultValue : lightPlantDanger; }
	float GetLightPlantReach(float defaultValue) const { return (lightPlantReach < 0.f) ? defaultValue : lightPlantReach; }
	// behaviour.json per unit "antiheavy_max_group": most units of this type in one anti-heavy squad; 0 = no limit
	void SetAhMaxGroup(int value) { ahMaxGroup = value; }
	int GetAhMaxGroup() const { return ahMaxGroup; }
	// behaviour.json per unit "reload_scoot": while its main weapon is less than this much reloaded (0..1], a unit in
	// a squad (attack, raid, defend, anti-air, anti-heavy) steps out of its target's reach, then fights again;
	// 0 = off. "reload_scoot_margin": elmos beyond the target's range it steps to; unset = the task's default
	void SetReloadScoot(float value) { reloadScoot = value; }
	float GetReloadScoot() const { return reloadScoot; }
	bool IsReloadScoot() const { return reloadScoot > 0.f; }
	void SetReloadScootMargin(float value) { reloadScootMargin = value; isReloadScootMarginSet = true; }
	float GetReloadScootMargin(float defaultValue) const { return isReloadScootMarginSet ? reloadScootMargin : defaultValue; }
	// behaviour.json per unit "capture_hide": hide at base while units captured by this one cost more than
	// this many times its own cost; 0 = off
	void SetCaptureHide(float value) { captureHide = value; }
	float GetCaptureHide() const { return captureHide; }
	// behaviour.json per unit "aa_value": what this building is worth to the AA turret picker (aa_turret), x its cost
	void SetAAValue(float value) { aaValue = value; }
	float GetAAValue() const { return aaValue; }
	// Attack target choice: this enemy type's distance counts as this many times its real distance
	void SetTargetDistMod(float value) { targetDistMod = value; }
	float GetTargetDistMod() const { return targetDistMod; }
	// behaviour.json "target_tiers": its targets come from a priority list (CPriorityArtyTask); nullptr: none
	void SetTargetPriority(std::shared_ptr<STargetPriority> value) { targetPriority = value; }
	const STargetPriority* GetTargetPriority() const { return targetPriority.get(); }
	// How good this type is against raiders, 0.1..4: behaviour.json per unit "raid_thr_mod", else quota.raid_thr_role
	// for its main role (the first in its role list), else 1. As an enemy: its threat on the raid view (CThreatMap
	// raid layers, read by raid and scout tasks) is its threat (thr_mod included) x this. As ours: an attack group
	// judges enemy raiders and scouts with its strength x its units' power-weighted value (CAttackTask::GetRaidFactor),
	// and raid defence counts each unit of ours x this (quota.raid_defence.raid_factor, CRaidDefence::GetUnitPowerMod)
	static constexpr float MIN_RAID_THR_MOD = 0.1f;
	static constexpr float MAX_RAID_THR_MOD = 4.f;
	void SetRaidThrMod(float value) { raidThrMod = value; }
	float GetRaidThrMod() const { return raidThrMod; }
	// GetCountWeight on the raid view: thr_mod x raid_thr_mod, at most 1
	float GetRaidCountWeight() const { return std::min(std::max(thrMod * raidThrMod, 0.f), 1.f); }
	// behaviour.json per unit "flee_thr_mod": as an enemy, the threat multiplier the artillery and anti-heavy flee
	// checks (CArtilleryTask, CAntiHeavyTask: the flee and its danger zones) use instead of thr_mod, for a cheap
	// high-health mob the rest of the AI is told to shrug off; < 0: unset (thr_mod)
	void SetFleeThrMod(float value) { fleeThrMod = value; }
	// What its threat (thr_mod included) is multiplied by in those checks
	float GetFleeThreatScale() const { return ((fleeThrMod >= 0.f) && (thrMod > 0.f)) ? fleeThrMod / thrMod : 1.f; }
	// behaviour.json per unit "formation_row": its rank in a squad's line formation (0 = front row); -1 = unset (its
	// main role's place in formation.row_order)
	void SetFormationRow(int value) { formationRow = value; }
	int GetFormationRow() const { return formationRow; }

	float GetRadius();
	int GetDefaultMoveState() const;  // the def's move state, else 1 (maneuver)
	float GetHeight();
	bool IsYTargetable(float elevation, float posY);
	const springai::AIFloat3& GetMidPosOffset() const { return midPosOffset; }

private:
	static RoleName* roleNames;
	static AttrName attrNames;
	static FireName fireNames;

	// TODO: associate script data with CCircuitDef
	//       instead of using map<Id,data> everywhere
//	friend class CInitScript;
//	asIScriptObject* data;

	Id id;
	springai::UnitDef* def;  // owner
	RoleT mainRole;  // RoleType
	RoleM enemyRole;  // RoleMask
	RoleM respRole;  // unique for response, custom roles, no bindings
	RoleM role;  // implemented roles, no custom roles, only binded
	AttrM attr;
	std::unordered_set<Id> buildOptions;
	float buildDistance;
	float buildSpeed;
	int count;
	int queued;  // queued builder jobs of this def with no nanoframe yet (IBuilderTask::SetQueued)
	int buildCounts;  // number of builder defs able to build this def;
	int maxThisUnit;
	int sinceFrame;

	CWeaponDef* dgunDef;
	springai::WeaponMount* dgunMount;
	springai::WeaponMount* shieldMount;
	springai::WeaponMount* weaponMount;
	float pwrDmg;  // ally damage
	float thrDmg;  // enemy damage
	float thrMod;  // product of the threat multipliers (thr_mod)
	float aoe;  // radius
	float fireAoe;  // radius: GetFireAoe
	float shotDmg;  // GetShotDamage
	float deathAoe;  // radius: GetDeathAoe
	float deathDmg;  // GetDeathDamage
	bool isDeathBomb;  // IsDeathBomb
	float power;  // ally max threat
	float dps = 0.f;  // GetDps
	bool isDynamicComm = false;  // IsDynamicComm: customParams dynamic_comm
	float threat;  // enemy max threat
	float rawThreat;  // threat before thr_mod
	float minRange;
	float landHeightMod = 0.2f;  // GetRangeAt: the longest land weapon's heightmod
	float landCylinder = 0.f;  // and its cylinder targeting (0: a sphere)
	float landShellSpeed = 0.f;  // a Cannon's shell speed (elmo/s; 0: not a Cannon)
	float landShellGravity = 0.f;  // and its gravity (elmo/s^2)
	bool isLandStarburst = false;
	float reloadWeaponRange = 0.f;  // GetReloadWeaponRange
	int longestReload = 0;  // GetLongestReload
	RangeType maxRangeType;
	std::array<float, static_cast<RangeT>(RangeType::_SIZE_)> maxRange;
	std::array<int, static_cast<ThreatT>(ThreatType::_SIZE_)> threatRange;
	float shieldRadius;
	float maxShield;
	float shieldRegen;
	float shieldDrain;
	bool isShieldLinked;
	FireType fireState;
	int reloadTime;  // frames in ticks
	int burstFrames = 0;  // GetBurstFrames
	SFireWeapon soleFire;  // GetSoleFireWeapon: the last one read
	int fireCount = 0;
	bool isReloadThreat = false;  // IsReloadThreat
	bool isHighGround = false;  // IsHighGround
	int category;
	int targetCategory;
	int noChaseCategory;

	STerrainMapImmobileType::Id immobileTypeId;
	STerrainMapMobileType::Id   mobileTypeId;

	// ---- Bit fields ---- BEGIN
	bool isIgnore : 1;

	bool isAttacker : 1;
	bool hasDGun : 1;
	bool hasDGunAA : 1;

	bool hasAntiAir : 1;  // air layer
	bool hasAntiLand : 1;  // surface (water and land)
	bool hasAntiWater : 1;  // under water
	bool isAlwaysHit : 1;  // FIXME: calc per weapon
	bool isHighTrajectory : 1;

	bool isPlane : 1;  // no hover attack
	bool isFloater : 1;
	bool isSubmarine : 1;
	bool isAmphibious : 1;
	bool isLander : 1;
	bool isSonarStealth : 1;
	bool isTurnLarge : 1;
	bool isAbleToFly : 1;
	bool isAbleToCloak : 1;
	bool isAbleToJump : 1;
	bool isMobileBuilding : 1;
	bool isMissileSilo : 1;
	bool isAbleToRepair : 1;
	bool isRepairable : 1;  // others can repair it once finished
	bool isAbleToReclaim : 1;
	bool isAbleToAssist : 1;

	bool isMex : 1;
	bool isPylon : 1;
	bool isAssist : 1;
	bool isPopup : 1;
	bool isPopupSwitch : 1;
	// ---- Bit fields ---- END

	float health;
	float speed;
	float losRadius;
	float costM;
	float costE;
	float cloakCost;
	float stockCost;
	float buildTime;
//	float altitude;
	float jumpRange;
	float jumpSpeed = 0.f;
	float jumpHeight = 0.f;
	int jumpReload = 0;
	float jumpReach = 0.f;
	std::array<int, static_cast<ThreatT>(ThreatType::_SIZE_)> jumpThreatExtra = {};
	float retreat;
	float retreatShield = -1.f;
	float artyFleeMargin = -1.f;
	bool isArtyFleeMarginSet = false;
	float ahFleeMargin = -1.f;
	bool isAhFleeMarginSet = false;
	float builderFleeMargin = -1.f;
	float lightPlantDanger = -1.f;
	float lightPlantReach = -1.f;
	bool isBuilderFleeMarginSet = false;
	int ahMaxGroup = 0;
	float reloadScoot = 0.f;
	float reloadScootMargin = -1.f;
	bool isReloadScootMarginSet = false;
	float captureHide = 0.f;
	float aaValue = 1.f;
	float targetDistMod = 1.f;
	std::shared_ptr<STargetPriority> targetPriority;  // GetTargetPriority
	float raidThrMod = 1.f;  // GetRaidThrMod
	float fleeThrMod = -1.f;  // SetFleeThrMod
	int formationRow = -1;

	float radius;
	float height;
	float topOffset;  // top point offset in water
	springai::AIFloat3 midPosOffset;
};

inline CCircuitDef& CCircuitDef::operator++()
{
	++count;
	return *this;
}

// FIXME: ~CCircuitDef should fail with delete
//inline CCircuitDef CCircuitDef::operator++(int)
//{
//	CCircuitDef temp = *this;
//	count++;
//	return temp;
//}

inline CCircuitDef& CCircuitDef::operator--()
{
	--count;
	return *this;
}

//inline CCircuitDef CCircuitDef::operator--(int)
//{
//	CCircuitDef temp = *this;
//	count--;
//	return temp;
//}

} // namespace circuit

#endif // SRC_CIRCUIT_UNIT_CIRCUITDEF_H_
