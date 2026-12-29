/*
 * EnemyUnit.h
 *
 *  Created on: Aug 30, 2015
 *      Author: rlcevg
 */

#ifndef SRC_CIRCUIT_UNIT_ENEMY_ENEMYUNIT_H_
#define SRC_CIRCUIT_UNIT_ENEMY_ENEMYUNIT_H_

#include "unit/CoreUnit.h"
#include "unit/CircuitDef.h"

#include <set>

namespace springai {
	class Weapon;
}

namespace circuit {

class IFighterTask;
class CTerrainManager;

/*
 * Data only structure ease of copy (double-buffer)
 */
#undef IGNORE  // FIXME: mingw64-gcc5.4 workaround
struct SEnemyData {
	using RangeArray = std::array<int, static_cast<CCircuitDef::ThreatT>(CCircuitDef::ThreatType::_SIZE_)>;

	enum LosMask: char {NONE = 0x00,
						LOS  = 0x01, RADAR = 0x02, HIDDEN = 0x04, IGNORE = 0x08,
						DEAD = 0x10};
	using LM = std::underlying_type<LosMask>::type;

	SEnemyData(CCircuitDef* cdef,
			float shieldPower, float health, bool isBeingBuilt, bool isParalyzed, bool isDisarmed,
			springai::AIFloat3 pos, springai::AIFloat3 vel, float threat, RangeArray range,
			ICoreUnit::Id id, float cost, LM losStatus)
		: cdef(cdef)
		, shieldPower(shieldPower), health(health), isBeingBuilt(isBeingBuilt), isParalyzed(isParalyzed), isDisarmed(isDisarmed)
		, pos(pos), vel(vel), threat(threat), range(range)
		, id(id), cost(cost), losStatus(losStatus)
	{}

	CCircuitDef* cdef;

	float shieldPower;
	float health;
	bool isBeingBuilt;
	bool isParalyzed;
	bool isDisarmed;

	springai::AIFloat3 pos;
	springai::AIFloat3 vel;  // elmos per frame
	float threat;
	RangeArray range;

	// A jumper in flight (CEnemyUnit::UpdateJump, quota.jump_land): where it lands. Until then the threat map and
	// firing spots take that as its place (GetFightPos); everything else (LOS, routes, orders) keeps pos
	springai::AIFloat3 landPos;
	bool isJumping = false;
	const springai::AIFloat3& GetFightPos() const { return isJumping ? landPos : pos; }
	// Its sole weapon's long reload (CEnemyUnit::UpdateReload, quota.reload_threat_min): from just after a shot until
	// it is ready enough (frames). The raid view leaves it out in between (CThreatMap::AddEnemyUnit)
	int reloadFreeFrom = 0;
	int reloadFreeTo = 0;
	bool IsReloadFree(int frame) const { return (frame >= reloadFreeFrom) && (frame < reloadFreeTo); }
	// Its speed over the ground (elmos per frame), but in flight its walking speed: it is drawn and fought at its
	// landing spot, and walks on from there (the threat map's slack, ISquadTask::IsRunningAway)
	float GetGroundSpeed() const {
		return (isJumping && (cdef != nullptr)) ? cdef->GetSpeed() / FRAMES_PER_SEC : vel.Length2D();
	}

	void SetRange(CCircuitDef::ThreatType t, int r) {
		range[static_cast<CCircuitDef::ThreatT>(t)] = r;
	}
	int GetRange(CCircuitDef::ThreatType t) const {
		return range[static_cast<CCircuitDef::ThreatT>(t)];
	}

	bool IsFake() const { return id == -1; }
	// How much this enemy counts towards the enemy unit count of squad threat (CThreatMap::GetSquadThreatAt): its
	// type's CCircuitDef::GetCountWeight while it can fight; 0 when it can't (being built, paralysed, disarmed), has
	// no threat, or is of unknown type (a radar blip, which might be a constructor or eco unit)
	float GetCountWeight() const {
		return IsCounted() ? cdef->GetCountWeight() : 0.f;
	}
	// The same on the raid view (CThreatMap raid layers): its type's CCircuitDef::GetRaidCountWeight
	float GetRaidCountWeight() const {
		return IsCounted() ? cdef->GetRaidCountWeight() : 0.f;
	}
	bool IsCounted() const {
		return (cdef != nullptr) && (threat > 0.f) && !isBeingBuilt && !isParalyzed && !isDisarmed;
	}

	ICoreUnit::Id id;  // FIXME: duplicate
	float cost;
	LM losStatus;

	void SetInLOS()     { losStatus |= LosMask::LOS; }
	void SetInRadar()   { losStatus |= LosMask::RADAR; }
	void SetHidden()    { losStatus |= LosMask::HIDDEN; }
	void SetIgnore()    { losStatus |= LosMask::IGNORE; }
	void SetDead()      { losStatus |= LosMask::DEAD | LosMask::HIDDEN; }
	void ClearInLOS()   { losStatus &= ~LosMask::LOS; }
	void ClearInRadar() { losStatus &= ~LosMask::RADAR; }
	void ClearHidden()  { losStatus &= ~LosMask::HIDDEN; }
	void ClearIgnore()  { losStatus &= ~LosMask::IGNORE; }

	bool IsInLOS()          const { return losStatus & LosMask::LOS; }
	bool IsInRadar()        const { return losStatus & LosMask::RADAR; }
	bool IsInRadarOrLOS()   const { return losStatus & (LosMask::RADAR | LosMask::LOS); }
	bool NotInRadarAndLOS() const { return (losStatus & (LosMask::RADAR | LosMask::LOS)) == 0; }
	bool IsHidden()         const { return losStatus & (LosMask::HIDDEN | LosMask::IGNORE); }
	bool IsIgnore()         const { return losStatus & LosMask::IGNORE; }
	bool IsDead()           const { return losStatus & LosMask::DEAD; }
};

/*
 * Per AllyTeam common enemy information
 */
class CEnemyUnit: public ICoreUnit {
public:
	CEnemyUnit(const CEnemyUnit& that) = delete;
	CEnemyUnit& operator=(const CEnemyUnit&) = delete;
	CEnemyUnit(Id unitId, springai::Unit* unit, CCircuitDef* cdef);
	CEnemyUnit(CCircuitDef* cdef, const springai::AIFloat3& pos);
	virtual ~CEnemyUnit();

	void SetCircuitDef(CCircuitDef* cdef);
	void HandOver(int skirmishAIId, CCircuitDef* cdef);  // to another AI of the team: its engine access, its same type
	CCircuitDef* GetCircuitDef() const { return data.cdef; }

	void SetKnown(int frame) { knownFrame = (knownFrame != -1) ? knownFrame : frame; }
	bool IsKnown(int frame) const { return (knownFrame != -1) && (knownFrame != frame); }

	void SetLastSeen(int frame) { lastSeen = frame; }
	void SetLastLos(int frame) { lastLos = frame; }  // the frame it left LOS
	// In LOS, or in radar and in LOS less than frames ago (a recloaked Phantom: radar, not LOS). A blip never seen
	// lately and a ghost out of both don't count
	bool IsSeenInLos(int frame, int frames) const {
		return IsInLOS() || (IsInRadar() && (lastLos >= 0) && (frame - lastLos < frames));
	}
	int GetLastSeen() const { return lastSeen; }
	int GetLastLos() const { return lastLos; }
	// In radar or LOS, or out of both for less than frames (lastSeen: the frame it left radar): still there, as far
	// as we can tell. A short gap (radar edge, a jammer) doesn't count as gone
	bool IsRecentlySeen(int frame, int frames) const {
		return IsInRadarOrLOS() || ((lastSeen >= 0) && (frame - lastSeen < frames));
	}

	void SetCost(float value) { data.cost = value; }
	float GetCost() const { return data.cost; }

	float GetRadius() const;
	float GetHealth() const { return data.health; }
	bool IsBeingBuilt() const { return data.isBeingBuilt; }
	bool IsParalyzed() const { return data.isParalyzed; }
	bool IsDisarmed() const { return data.isDisarmed; }

	bool IsAttacker() const;
	float GetDamage() const;
	float GetShieldPower() const { return data.shieldPower; }

	const springai::AIFloat3& GetPos() const { return data.pos; }
	const springai::AIFloat3& GetVel() const { return data.vel; }
	const springai::AIFloat3& GetFightPos() const { return data.GetFightPos(); }
	float GetGroundSpeed() const { return data.GetGroundSpeed(); }

	void SetThreat(float t) { data.threat = t; }
	float GetThreat() const { return data.threat; }
	float GetCountWeight() const { return data.GetCountWeight(); }
	bool IsCounted() const { return data.IsCounted(); }  // can fight: known type, threat, not built/paralysed/disarmed
	float GetRaidCountWeight() const { return data.GetRaidCountWeight(); }

	void SetRange(CCircuitDef::ThreatType t, int r) { data.SetRange(t, r); }
	int GetRange(CCircuitDef::ThreatType t) const { return data.GetRange(t); }

	bool IsFake() const { return data.IsFake(); }

	void UpdateInRadarData(const springai::AIFloat3& p);
	void UpdateInLosData();

	// Parked: the spot a unit was last seen standing on in LOS (radar positions carry the engine's radar error), and
	// since when. Called from the staggered enemy update only, after UpdateInRadarData
	void TrackStill(int frame);
	// A mobile, known, ground unit in radar or LOS (or out of both for less than parkedFrames) that has stood on its
	// spot for at least parkedFrames: that spot, and the frame it settled there (the spot's epoch: a new spot is a
	// new epoch)
	bool GetParkedSpot(int frame, int parkedFrames, springai::AIFloat3& outPos, int& outEpoch) const;

	// Jumpers (CCircuitDef::IsAbleToJump), from the staggered enemy update after UpdateInRadarData. Zero-K keeps
	// is_jumping, the jump's goal and (but for Detriment) its reload private, so a flight is seen in LOS by height above
	// the ground, and its landing (spot and frame) is worked out once from the velocity the jump gadget sets each
	// frame: horizontal speed gives the jump's length, vertical speed and the height above the landing how far along it
	// is. Up off a jump's arc (carried, thrown) it isn't taken as jumping until seen down or out of LOS. The reload is
	// timed from the landing (jump_reload); a jump never seen leaves it ready, the safe side. isLand: quota.jump_land
	// (landPos as the fight position). true: IsJumpReady changed (the caller updates its threat range)
	bool UpdateJump(int frame, CTerrainManager* terrainMgr, bool isLand);
	// Not in flight and reloaded (or never seen jumping)
	bool IsJumpReady() const { return isJumpReady; }
	bool IsInFlight() const { return landFrame >= 0; }

	// Reload rule (quota.reload_threat_min, reload_threat_ready; CCircuitDef::IsReloadThreat), from the staggered enemy
	// update: the frames its sole weapon is free of threat on the raid view, from just after a shot (the burst done)
	// until it is readyShare reloaded. Read in LOS only (the engine hands it out for any unit id: out of view that
	// would be a cheat); out of LOS the last read stands, which holds: a weapon seen reloading can't fire before it is
	// reloaded. A unit never seen firing reads as ready
	void UpdateReload(float readyShare);

	// Shots priority artillery (CPriorityArtyTask) fired at it while it was out of LOS and radar, by all of the
	// ally team's guns; back to 0 once it's seen again (UpdateInRadarData)
	void AddBlindShot() { ++blindShots; }
	int GetBlindShots() const { return blindShots; }

	// A dynamic commander's fitted weapons (CCircuitDef::ReadCommWeapons): read in LOS, at most once a second, kept once
	// read (a morph makes a new unit); nullptr: not a dynamic commander, or not read yet
	const CCircuitDef::SCommWeapons* GetCommWeapons(CCircuitAI* circuit);

private:
	void Init();

	int knownFrame;
	int lastSeen;
	int lastLos;  // the frame it last left LOS; -1 = never

	springai::Weapon* shield;

	SEnemyData data;

	// TrackStill: not in SEnemyData, which the threat map copies on every update and doesn't need these
	springai::AIFloat3 stillPos = springai::AIFloat3(-1.f, 0.f, -1.f);
	int stillSince = -1;  // -1: no spot (moving, or not seen in LOS on it yet)
	int blindShots = 0;  // AddBlindShot
	// UpdateJump: the landing frame of the flight under way (-1: none), when the jump is ready again; seen up off a
	// jump's arc since it was last seen down or out of LOS
	int landFrame = -1;
	int jumpReadyFrame = 0;
	bool isJumpReady = true;
	bool isOffArc = false;
	// UpdateReload: its sole weapon, made on the first read in LOS, and the reload frame last read
	springai::Weapon* reloadWeapon = nullptr;
	int reloadFrame = -1;
	void ClearReload();
	CCircuitDef::SCommWeapons commWeapons;  // GetCommWeapons
	int commReadFrame = -1;  // GetCommWeapons: last read attempt

public:
	void SetInLOS()     { data.SetInLOS(); }
	void SetInRadar()   { data.SetInRadar(); }
	void SetHidden()    { data.SetHidden(); }
	void SetIgnore()    { data.SetIgnore(); }
	void SetDead()      { data.SetDead(); }
	void ClearInLOS()   { data.ClearInLOS(); }
	void ClearInRadar() { data.ClearInRadar(); }
	void ClearHidden()  { data.ClearHidden(); }
	void ClearIgnore()  { data.ClearIgnore(); }

	bool IsInLOS()          const { return data.IsInLOS(); }
	bool IsInRadar()        const { return data.IsInRadar(); }
	bool IsInRadarOrLOS()   const { return data.IsInRadarOrLOS(); }
	bool NotInRadarAndLOS() const { return data.NotInRadarAndLOS(); }
	bool IsHidden()         const { return data.IsHidden(); }
	bool IsIgnore()         const { return data.IsIgnore(); }
	bool IsDead()           const { return data.IsDead(); }

	const SEnemyData GetData() const { return data; }
};

/*
 * Per AI enemy information, bridge to connect tasks and common enemy data
 */
class CEnemyInfo {
public:
	CEnemyInfo(const CEnemyInfo& that) = delete;
	CEnemyInfo& operator=(const CEnemyInfo&) = delete;
	CEnemyInfo(CEnemyUnit* data);
	virtual ~CEnemyInfo();

	void BindTask(IFighterTask* task) { tasks.insert(task); }
	void UnbindTask(IFighterTask* task) { tasks.erase(task); }
	const std::set<IFighterTask*>& GetTasks() const { return tasks; }

	ICoreUnit::Id GetId() const { return data->GetId(); }
	springai::Unit* GetUnit() const { return data->GetUnit(); }
	CCircuitDef* GetCircuitDef() const { return data->GetCircuitDef(); }

	float GetCost() const { return data->GetCost(); }

	float GetHealth() const { return data->GetHealth(); }
	bool IsBeingBuilt() const { return data->IsBeingBuilt(); }
	bool IsCounted() const { return data->IsCounted(); }  // can fight (CEnemyUnit::IsCounted)
	bool IsParalyzed() const { return data->IsParalyzed(); }
	bool IsDisarmed() const { return data->IsDisarmed(); }

	bool IsAttacker() const { return data->IsAttacker(); }
	float GetDamage() const { return data->GetDamage(); }
	float GetShieldPower() const { return data->GetShieldPower(); }

	const springai::AIFloat3& GetPos() const { return data->GetPos(); }
	const springai::AIFloat3& GetVel() const { return data->GetVel(); }
	// Where to fight it: its landing spot while it jumps (CEnemyUnit::UpdateJump), else GetPos
	const springai::AIFloat3& GetFightPos() const { return data->GetFightPos(); }
	float GetGroundSpeed() const { return data->GetGroundSpeed(); }
	// Where a unit at from, at speed (elmos per second), meets it on its heading, at most maxSec ahead of it; out of
	// sight and radar (or maxSec 0): its spot. With fullSec < noneSec the lead fades with our travel time to it: all of
	// it within fullSec, none from noneSec on (a far enemy's turns don't swing the aim, a near one's do)
	springai::AIFloat3 GetInterceptPos(const springai::AIFloat3& from, float speed, float maxSec, float fullSec = 0.f,
			float noneSec = 0.f) const;

	float GetThreat() const { return data->GetThreat(); }
	bool GetParkedSpot(int frame, int parkedFrames, springai::AIFloat3& outPos, int& outEpoch) const {
		return data->GetParkedSpot(frame, parkedFrames, outPos, outEpoch);
	}
	bool IsRecentlySeen(int frame, int frames) const { return data->IsRecentlySeen(frame, frames); }
	bool IsSeenInLos(int frame, int frames) const { return data->IsSeenInLos(frame, frames); }

	bool IsInLOS()          const { return data->IsInLOS(); }
	bool IsInRadarOrLOS()   const { return data->IsInRadarOrLOS(); }
	bool NotInRadarAndLOS() const { return data->NotInRadarAndLOS(); }
	bool IsHidden()         const { return data->IsHidden(); }

	CEnemyUnit* GetData() const { return data; }

private:
	std::set<IFighterTask*> tasks;

	CEnemyUnit* data;
};

/*
 * Per AllyTeam fake ghost enemy
 */

class CEnemyFake: public CEnemyUnit {
public:
	CEnemyFake(const CEnemyInfo& that) = delete;
	CEnemyFake& operator=(const CEnemyFake&) = delete;
	CEnemyFake(CCircuitDef* cdef, const springai::AIFloat3& pos, int timeout);
	virtual ~CEnemyFake();

	int GetTimeout() const { return timeout; }

private:
	int timeout;
};

} // namespace circuit

#endif // SRC_CIRCUIT_UNIT_ENEMY_ENEMYUNIT_H_
