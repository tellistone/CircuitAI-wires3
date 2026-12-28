/*
 * FighterTask.h
 *
 *  Created on: Aug 31, 2015
 *      Author: rlcevg
 */

#ifndef SRC_CIRCUIT_TASK_FIGHTER_FIGHTERTASK_H_
#define SRC_CIRCUIT_TASK_FIGHTER_FIGHTERTASK_H_

#include "task/fighter/FireBand.h"
#include "task/UnitTask.h"
#include "unit/CoreUnit.h"
#include "util/Defines.h"

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <unordered_map>
#include <vector>

namespace circuit {

class CEnemyInfo;
class CRetreatTask;
class CAllyUnit;
class CCircuitDef;
class CFleeReach;
struct SFleeState;

// quota.fire_band, for the FIRE_BAND log (debug_log): unit time within firing distance of the target, in frames
struct SFireBandStats {
	struct STime {
		int64_t frames = 0;
		int64_t inside = 0;  // of them, with the unit in the target's range
		int64_t nearFrames = 0;  // within 1.25x firing distance: frames / nearFrames is how much of it we could fire
	};
	STime cases[fireband::CASE_COUNT];
	std::map<const CCircuitDef*, STime> types;  // against targets it outranges (CLEAR, NARROW)
	int respots = 0;  // IFighterTask::IsReachRespot
};

class IFighterTask: public IUnitTask {
public:
	// RAID_DEFEND: raiders defending our ground (CRaidDefendTask, quota.raid_defence)
	// CLUSTER: a temporary fight of units lent by their squads (CClusterAttackTask, quota.cluster)
	// GUNSHIP: an attack group of aircraft (CGunshipTask, a copy of CAttackTask to tune on its own)
	enum class FightType: char {RALLY = 0, GUARD, DEFEND, SCOUT, RAID, ATTACK, BOMB, MELEE, ARTY, AA, AH, SUPPORT, SUPER,
		RAID_DEFEND, CLUSTER, GUNSHIP, _SIZE_};
	using FT = std::underlying_type<FightType>::type;
	// The army's groups: attack groups and, for fliers, gunship groups. All of them ISquadTask
	static constexpr std::array<FightType, 2> ARMY_TYPES = {FightType::ATTACK, FightType::GUNSHIP};
	static constexpr bool IsArmyType(FightType type) {
		return (type == FightType::ATTACK) || (type == FightType::GUNSHIP);
	}

protected:
	IFighterTask(ITaskManager* mgr, FightType type, float powerMod, int timeout = ASSIGN_TIMEOUT);
public:
	virtual ~IFighterTask();

	virtual void AssignTo(CCircuitUnit* unit) override;
	virtual void RemoveAssignee(CCircuitUnit* unit) override;

	virtual void Update() override {}

	virtual void OnUnitIdle(CCircuitUnit* unit) override;
	virtual void OnUnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker) override;
	virtual void OnUnitDestroyed(CCircuitUnit* unit, CEnemyInfo* attacker) override;
protected:
	// The retreat task its damaged units go to (fighters: military's, combat builders: builder's)
	virtual CRetreatTask* EnqueueRetreat();
public:

	FightType GetFightType() const { return fightType; }
	// The type whose config and rules it follows (threat distance curves, flee reach, raid-only checks): its own, but
	// a cluster run as a raid group (CClusterRaidTask, quota.cluster) is CLUSTER following RAID
	FightType GetBehaviourType() const { return behaviourType; }
	// A cluster run as a raid group (CClusterRaidTask): its owner is the cluster attack the planner keeps
	virtual bool IsClusterRaid() const { return false; }
	// A raid group or a cluster run as one, not raid defence's: its escapes go by quota.arrival_map.raid_escape
	bool IsRaidGroup() const { return (fightType == FightType::RAID) || IsClusterRaid(); }
	// quota.cluster (CClusterPlanner): units of this squad on loan to a cluster attack. A squad with loans out never
	// ends when it runs out of units (it waits, dormant, for them: OnEmpty) and never merges either way
	int GetLoanCount() const { return loanCount; }
	void AddLoan() { ++loanCount; }
	void RemoveLoan() { loanCount = std::max(loanCount - 1, 0); }
	// No units of its own, some on loan: kept alive, no update and no orders until one comes back
	bool IsDormant() const { return units.empty() && (loanCount > 0); }
	// quota.flee_reach: the group's discount (nullptr: none kept, the feature is off for its type)
	SFleeState* GetFleeState() const { return fleeState.get(); }
	// The poll (CMilitaryManager::UpdateFleeReach) every poll_frames, the task's own updates come up to a second apart:
	// true when its danger check now says danger and didn't before (Update runs at once). Default: never
	virtual bool PollFlee(int frame) { return false; }
	// Running from danger: an escape, a squad flee, an artillery flee. Default: never
	virtual bool IsEscaping(int frame) const { return false; }
	// The move state its units have (scoot and plant hold aside). Default: its def's (maneuver when it has none)
	virtual int GetMoveState(CCircuitUnit* unit) const;
	// Standing to fight where it is: no escape, endangered units aren't pulled back. Default: never
	virtual bool IsStandingGround(int frame) const { return false; }
	// The threat where the unit stands reaches the task's escape line (GetEscapeSafeThreat) x share, as the squad
	// escape marks endangered units (a cloaked unit can't be shot). A task with no escape: never
	bool IsUnitInDanger(CCircuitUnit* unit, int frame, float share) const;
	const springai::AIFloat3& GetPosition() const { return position; }

	float GetAttackPower() const { return attackPower; }
	float GetPowerMod() const { return powerMod; }  // its own power's multiplier where it judges threat
	float GetAreaPower() const { return areaPower; }  // of the units that are area damage (CMilitaryManager::IsAreaDamage)
	// Group size bonus to the group's own power where it is compared against enemy threat (Lanchester's square
	// law): 1 + quota.group_count_power x count, so 10 units at 0.025 count as 1.25x. The no-argument form uses
	// the task's unit count. Squads compare it against squad threat (GetTaskThreatAt), which counts the enemies
	// the same way, so the bonus cancels out at equal numbers
	float GetCountPowerMod(size_t count) const;
	float GetCountPowerMod() const { return GetCountPowerMod(units.size()); }
	// Judges threat with the enemy unit count (squad threat, CThreatMap::GetSquadThreatAt): a squad (ISquadTask)
	// with no more than half its power from area damage. Area damage hits several of a swarm with one shot, so the
	// swarm's numbers don't count against it. Changes only when units join or leave
	bool IsSquadThreat() const { return isSquad && (areaPower * 2.f <= attackPower); }
	// The unit's task IsSquadThreat: its routes use the squad threat layers (CPathFinder)
	static bool IsSquadThreat(CCircuitUnit* unit);
	static bool IsOnFightTask(const CCircuitUnit* unit, FightType type);  // the unit is on a fighter task of this type
	// Route this unit on the cloak (decloak-range) layer with no threat cap: it is cloaked (not under water without
	// sonar stealth) and its task trusts the cloak (CAntiHeavyTask: mines and the cloak_route attribute only)
	virtual bool IsCloakRoute(CCircuitUnit* unit) const;
	static bool IsCloakRouteUnit(CCircuitUnit* unit);
	// Enemy threat at pos as this task judges it: squad threat if IsSquadThreat, else the plain threat. Use it
	// wherever the task weighs threat; threatMap->GetThreatAt only where our side gets no group size bonus (one unit
	// judged alone)
	float GetTaskThreatAt(CCircuitUnit* unit, const springai::AIFloat3& pos) const;
	// quota.raid_defence.siege_zero_dist: the threat at pos of the enemies by our factory, thr_mod 0 for target picks
	float GetFreeThreatAt(CCircuitUnit* unit, const springai::AIFloat3& pos) const;
	// A target pick's GetTaskThreatAt: without the enemies by our factory
	float GetTargetThreatAt(CCircuitUnit* unit, const springai::AIFloat3& pos) const {
		return GetTaskThreatExcl(unit, pos, GetFreeThreatAt(unit, pos) + GetIgnoredThreatAt(unit, pos, true));
	}
	// The same without one enemy's threat there (CThreatMap::GetSquadThreatExcl), never below 0
	float GetTaskThreatExcl(CCircuitUnit* unit, const springai::AIFloat3& pos, float exclThreat) const;
	CEnemyInfo* GetTarget() const { return target; }
	bool IsFighting() const;  // ENGAGE with the target within some unit's weapon range: no merging away
	void ClearTarget() { target = nullptr; targetFrame = NO_TARGET_FRAME; }  // Only for ~CEnemyUnit
	void ReleaseTarget() { SetTarget(nullptr); }  // unbound too: for a task that ends (CMilitaryManager::DequeueTask)

	const std::set<CCircuitUnit*>& GetShields() const { return shields; }
	// Where this group's units stand or head, one point each: the firing spot it was sent to in the last two attack
	// repeats, else where it stands (CMilitaryManager::GetAhClaims; tasks add where they walk or park)
	virtual void AddSpreadClaims(F3Vec& outClaims) const;
	// Who gives way between anti-heavy groups (FindFireSpot): the group that took its current target later, ties the
	// newer task; a group without a target last. Lower = first; unique per group
	int64_t GetSpreadRank() const { return (static_cast<int64_t>(targetFrame) << 32) | static_cast<uint32_t>(seniority); }

protected:
	// Its last unit left: the task ends, but with units on loan to a cluster it waits for them, dormant
	// (CMilitaryManager::SetDormant). Squads call this where they used to abort when empty
	void OnEmpty();
	int loanCount = 0;  // GetLoanCount

	void SetTarget(CEnemyInfo* enemy);
	// The task's thr_mod multiplier from its distance-from-base curve (quota.thr_mod.distance.<task>), read at the spot
	// being judged (an enemy, a destination, a unit's own position): divide a threat allowance by it. 1 if not configured.
	float GetThrDistModAt(const springai::AIFloat3& pos) const;
	// Units move to a firing spot (FindFireSpot; melee: one right next to the target, else a safe one within weapon
	// range), then Attack the target.
	// isDirect: units without a spot (no usable range, or quota.attack_melee_spot < 0 for melee) get a direct Attack instead of a fight-move, so the target keeps priority.
	// The engine still lets weapons shoot other units while the ordered target can't be hit.
	void Attack(const int frame, const bool isDirect = false);
	// Kiting (quota.kite): enemies of a type with the "kite" attribute in LOS (finished, not paralysed or disarmed),
	// at their fight position (CEnemyInfo::GetFightPos: a jumper's landing spot). Gathered once per Attack, which
	// every FindFireSpot runs under; empty outside it
	struct SKiteDisc {
		springai::AIFloat3 pos;
		float range;  // quota.kite x our unit's range against it
		float step;  // a step out goes this far from it: KITE_STAND x our range against it
	};
	void GatherKited();
	// Keep-out discs round the kited enemies for this unit; none for melee units, aircraft, mobile bombs or with
	// kiting off
	void GetKiteDiscs(CCircuitUnit* unit, std::vector<SKiteDisc>& outDiscs) const;
	static const SKiteDisc* FindKiteDisc(const std::vector<SKiteDisc>& discs, const springai::AIFloat3& p);
	// A straight walk from -> to crosses no disc, and leaves one it starts in (KITE_WALK_IN)
	static bool IsKiteWalkClear(const std::vector<SKiteDisc>& discs, const springai::AIFloat3& from,
			const springai::AIFloat3& to);
	// Re-spot it now (Attack, CAttackTask::OrderEscorts): where it is heading (its fresh fire spot, else where it
	// stands) is in a kite disc, or its walk there crosses one
	bool IsKiteRespot(CCircuitUnit* unit, int frame) const;
	/*
	 * quota.fire_band: how far from its target a ranged unit stands, by both sides' ranges (fireband::Get). On for attack
	 * groups; every other task, melee units, aircraft and unknown targets keep the usual band, kited types their own
	 */
	virtual bool IsFireBandOn() const { return false; }
	fireband::SBand GetFireBand(CCircuitUnit* unit, const CEnemyInfo* enemy) const;
	// The enemy's weapon range against this unit where it is (land, water, air), not the threat map's padded one; a
	// commander's fitted weapons. 0: none that hits it, unfinished, or not known
	float GetEnemyReach(CCircuitUnit* unit, const CEnemyInfo* enemy) const;
	// How far past its range an enemy counts as in reach: a footprint + margin_sec of its speed
	float GetReachMargin(const CEnemyInfo* enemy) const;
	// Re-spot it now, not at the repeat: a target we outrange has it in range, and where it is heading too
	bool IsReachRespot(CCircuitUnit* unit, const CEnemyInfo* enemy, int frame) const;
	// quota.fire_band: the target's own threat as drawn at pos, where pos is outside its reach (+ margin): the
	// threat map draws every enemy past its range, so a spot it can't fire at reads as under fire. 0: in reach, or off
	float GetOwnThreatAt(CCircuitUnit* unit, const springai::AIFloat3& pos) const;
	void NoteFireBand(int frame);  // the FIRE_BAND log (debug_log), from Attack
	int bandNoteFrame = 0;
	// Is this enemy's type kited (its firing spots: ring at KITE_STAND, band up to the full range)?
	bool IsKited(const CEnemyInfo* enemy) const;
	std::vector<const CEnemyInfo*> kited;
	// Firing spot for a unit: within its spot range (GetSpotRange) of the target, trading walking distance against
	// threat and against spots other units are heading to. Never inside a kite disc (GetKiteDiscs), whatever the
	// target.
	// NONE: no usable range (old orders); SPOT: a safe spot; HOLD: every spot dangerous but the unit's own
	// spot is safe, or no spot has a line of fire and a direct walk there (GetUnitSightLifts); RISKY: nowhere safe, the
	// unit's spot neither: the least dangerous spot; KITE: it stands too near a kited enemy and no spot is clear of
	// them: a step out, away from that enemy, to fight from (no chase)
	enum class FireSpot: char {NONE, SPOT, HOLD, RISKY, KITE};
	// Where a unit of the group is heading (its last firing spot if still usable, else where it stands) and its
	// health-scaled power (GetUnitStrengths): it backs up spots near there
	struct SFireClaim {
		CCircuitUnit* unit;
		springai::AIFloat3 pos;
		float power;
	};
	// Max range against the current target's kind, or against this enemy's
	float GetFireRange(CCircuitUnit* unit) const { return GetFireRange(unit, target); }
	float GetFireRange(CCircuitUnit* unit, const CEnemyInfo* enemy) const;
	// Where its firing spots go: GetFireRange; melee: GetCloseRange, or GetFireRange on a blast it can fire at from
	// outside (IsCloseSpot); 0 with melee spots off (no spot)
	float GetSpotRange(CCircuitUnit* unit) const { return GetSpotRange(unit, target); }
	float GetSpotRange(CCircuitUnit* unit, const CEnemyInfo* enemy) const;
	// Melee close spots: both bodies + quota.attack_melee_spot (never beyond the fire range); 0 if that is < 0 (off)
	float GetCloseRange(CCircuitUnit* unit, const CEnemyInfo* enemy) const;
	// Is enemy's death explosion a blast for this melee unit (quota.attack_melee_blast): it deals at least that x the
	// unit's health and reaches its close spots. Never for a mobile bomb, whose own death is its weapon, nor on an
	// "always_melee" type (closed in on whatever its blast)
	bool IsMeleeBlast(CCircuitUnit* unit, const CEnemyInfo* enemy) const;
	// An armed ground assault, riot, scout or raider closes in as a melee unit does (IsCloseSpot) on a ground enemy type
	// with the "always_melee" attribute, or on one with a shield and no weapon (shield constructor) whose shield its
	// normal spots may be outside (shield dive). Not spread to other enemies (AssignMeleeTargets: ranged past the cap)
	bool IsCloseIn(CCircuitUnit* unit, const CEnemyInfo* enemy) const;
	// How far a melee unit keeps from enemy's centre to be out of its blast (its radius + the unit's body); 0: no blast
	float GetBlastKeep(CCircuitUnit* unit, const CEnemyInfo* enemy) const;
	// A blast its weapon reaches past from outside (FIRE_RADIUS x its range beyond GetBlastKeep)
	bool IsBlastOutranged(CCircuitUnit* unit, const CEnemyInfo* enemy) const;
	void LogBlastKeep(CCircuitUnit* unit, const CEnemyInfo* enemy) const;  // DLOG when it turns to that enemy
	// Does a melee unit, or an IsCloseIn one not past the cap (closeOverflow), close in on this enemy (close spots, with
	// melee spots on)? Not on a blast its weapon reaches past (a normal firing spot, as ranged units pick, none inside
	// the blast); on a blast it can't fire at from outside it does
	bool IsCloseSpot(CCircuitUnit* unit, const CEnemyInfo* enemy) const;
	// How many melee units of this kind may close in on enemy at once: bodies round its close-spot ring, at most
	// quota.attack_melee_max
	int GetMeleeCap(CCircuitUnit* unit, const CEnemyInfo* enemy) const;
	// The melee units that Attack sends elsewhere than the group's target (quota.attack_melee_max). Kept: one at its
	// close spot by another enemy, until that dies. Then the nearest ones closing in on the target (those already on
	// it first) take it up to its cap, each of the rest the nearest other enemy in sight within attack_melee_spread
	// of it that it can hit and may chase, isn't a blast for it, has room and isn't banned (meleeBans). Units left
	// out (no such enemy) attack the target as before, over its cap. IsCloseIn units share the cap but are never sent
	// elsewhere: past it they fight the target from range (closeOverflow)
	void AssignMeleeTargets(const std::vector<SFireClaim>& claims, int frame,
			std::map<CCircuitUnit*, CEnemyInfo*>& outTargets);
	// Attack's order for a melee unit AssignMeleeTargets sent to another enemy: to a safe close spot next to it, the
	// same search as on the group's target. false: none (the enemy is banned for all our melee units a while), and
	// Attack orders the unit on the group's target instead
	bool AttackMeleeOther(std::vector<SFireClaim>& claims, size_t self, float safeThreat, CEnemyInfo* enemy,
			int timeout);
	// A unit Attack orders: its claim (index in claims), spot range, and target (the group's, or another for melee).
	// An escort (discRadius > 0): its pick, and a second one (alt, may be nullptr) to try if the first has no spot in
	// its stay disc round spotDiscPos (each with its own radius: the current target's is grown by keep_mod)
	struct SOrder {
		size_t claim;
		float range;
		CEnemyInfo* enemy;
		float discRadius = 0.f;
		CEnemyInfo* alt = nullptr;
		float altRadius = 0.f;
	};
	// Attack's orders, longest range first: units on the group's target, melee ones AssignMeleeTargets sent
	// elsewhere, and escorts on their picks (OrderEscorts), all in one claim pass
	void OrderOnTarget(std::vector<SFireClaim>& claims, std::vector<SOrder>& orders, int frame, bool isDirect,
			float safeThreat, int timeout);
	// An escort's order: a safe firing spot in its disc by its pick (else by alt), with a FightFrom (it never chases
	// out of the disc); false: none (both are skipped by this unit type a while, spotDiscBans)
	bool OrderInDisc(std::vector<SFireClaim>& claims, const SOrder& order, float safeThreat, int timeout);
	// An escort with nothing to hit from its disc: back into it (a Move to ESCORT_HOLD_IN of the radius) if outside,
	// else it holds where it stands (fires at whatever comes into range)
	void HoldInDisc(SFireClaim& claim, float discRadius, int frame, int timeout);
	// Can unit find a firing spot by enemy inside a disc of radius r round spotDiscPos? Spots lie at FIRE_RADIUS x
	// its range from the enemy (a distance test, before any FindFireSpot)
	bool IsDiscReach(CCircuitUnit* unit, const CEnemyInfo* enemy, float r) const;
	// isClose (melee's close spots): 0-0.95x GetCloseRange from the enemy; else GetFireBand x GetFireRange: 0.6-0.95x
	// unless quota.fire_band says otherwise (a kited enemy: up to 1x, so a unit the game's own skirm holds at the edge of
	// its range keeps its place). band: this one instead (nullptr: GetFireBand's)
	bool IsInFireBand(CCircuitUnit* unit, const springai::AIFloat3& pos, bool isClose, const CEnemyInfo* enemy,
			const fireband::SBand* band = nullptr) const;
	// Its last spot, if still in that band
	bool GetKeptFireSpot(CCircuitUnit* unit, bool isClose, const CEnemyInfo* enemy, springai::AIFloat3& outPos,
			const fireband::SBand* band = nullptr) const;
	// After Attack: every unit with spots (melee too) holds without one (HOLD: every spot dangerous, or none in sight)
	// and the target is out of their weapon range, or out of sight (GetUnitSightLifts). The group would stand still for
	// as long as it keeps this target
	bool IsAllHolding() const;
	// One unit as IsAllHolding counts it (it must be IsSpotOrdered): on the target without a firing spot, and unable to
	// shoot it from where it stands
	bool IsHoldingOff(CCircuitUnit* unit, int frame) const;
	// After Attack: of the strength of the units with spots (IsSpotOrdered), the share with no safe firing spot on the
	// target: holding off (IsHoldingOff) or on a RISKY spot (or held on one, IsRiskySpotAllowed). 0: none with spots
	float GetUnsafeSpotShare(int frame) const;
	// RISKY firing spots (nowhere safe, where it stands neither): taken, the least dangerous one (default); or not: the
	// unit holds where it stands, marked as on a RISKY spot, for the squad's pull-back to take it out (CRaidTask)
	virtual bool IsRiskySpotAllowed() const { return true; }
	// Lifts (elmos above the ground) for a line of fire to this enemy: from our units' aim, at the enemy.
	// false (default): no line of fire needed. With lifts, firing spots must have one judged from the ground there, and
	// a direct walk there up or down a cliff (FindFireSpot, IsAllHolding; CTerrainManager::IsLineClear, IsWalkClear)
	virtual bool GetSightLifts(const CEnemyInfo* enemy, float& outAimLift, float& outTargetLift) const { return false; }
	// The same for one unit, with fine_lof aimed from half its own height (else the leader's lifts): false too if its
	// weapon arcs over terrain (CCircuitDef::IsHighTrajectory), as it fires from below, unseen
	bool GetUnitSightLifts(CCircuitUnit* unit, const CEnemyInfo* enemy, float& outAimLift, float& outTargetLift) const;
	// quota.fight_stall.fine_lof: the fine line-of-fire test and the height-aware range
	bool IsFineLof() const;
	// Line of fire from a unit of type cdef standing at pos to enemy at tPos, with GetUnitSightLifts' lifts: the fine
	// test over every heightmap square (IsFineLof, CTerrainManager::IsLineClearFine), else the exact sector test. As the
	// engine tests it: a Cannon's shell on its low arc (ballistics::ArcTan) over the first 15/16 of the distance
	// (CCannon::HaveFreeLineOfFire); else a straight line that stops short by half cdef's splash radius (the engine
	// fires when the ground its shot hits is within the splash radius). Never nearer than the enemy's footprint
	bool IsFireLineClear(const springai::AIFloat3& pos, CCircuitDef* cdef, const CEnemyInfo* enemy,
			const springai::AIFloat3& tPos, float aimLift, float targetLift) const;
	bool IsFireLineClear(const springai::AIFloat3& pos, CCircuitUnit* unit, const CEnemyInfo* enemy, float aimLift,
			float targetLift) const;
	// GetFireRange from ground at height y: with IsFineLof, against the enemy's height as the engine's range test
	// (CCircuitDef::GetRangeAt, plus GetRangeLift); else flat. The second form takes the flat range
	float GetFireRangeFrom(CCircuitUnit* unit, const CEnemyInfo* enemy, float y) const {
		return GetFireRangeFrom(unit, enemy, GetFireRange(unit, enemy), y);
	}
	float GetFireRangeFrom(CCircuitUnit* unit, const CEnemyInfo* enemy, float range, float y) const;
	// The point at angle on the ring of radius round tPos, on the ground. With IsFineLof, the radius shrinks by the
	// range left from that ground (CCircuitDef::GetRangeAt of cdef's range, the height difference plus lift: see
	// GetRangeLift) over range, no farther than GetCliffCap (GetSpotRadius): firing spots and firing
	// cells, each point by its own ground
	springai::AIFloat3 GetRingPoint(const springai::AIFloat3& tPos, float angle, float radius, CCircuitDef* cdef,
			float range, float lift = 0.f) const;
	// quota.fight_stall.cliff_reach (only with fine_lof)
	bool IsCliffReach() const;
	// What GetRangeAt adds to the ground-to-ground height difference: with cliff_reach, the engine measures from the
	// weapon to the target's aim point (its middle), so half the target's height less half the shooter's; else (or an
	// unknown blip) 0
	float GetRangeLift(CCircuitDef* cdef, const CEnemyInfo* enemy) const;
	// The farthest from the target a spot may be at height-aware range rangeAt (of the flat range): with cliff_reach,
	// rangeAt less share x the cliff margin, the margin growing with the range the height costs up to cliff_margin (a
	// unit stops short of its goal, and there little of the 10% ring margin is left; none on the flat), at least
	// 0.65 x rangeAt; else rangeAt
	float GetCliffCap(float range, float rangeAt, float share) const;
	// A ring radius scaled to rangeAt: radius x rangeAt / range, no farther than GetCliffCap (the full margin)
	float GetSpotRadius(float radius, float range, float rangeAt) const;
	// The planned inner cell (GetPlannedFireCell) is a firing spot for this unit: it needs a line of fire
	// (GetUnitSightLifts) and isn't artillery or anti-heavy, which keep their range; with cliff_reach, the target is in
	// its height-aware range from anywhere within PLANNED_CELL_BAND of the cell
	bool IsPlannedCellFor(CCircuitUnit* unit, const CEnemyInfo* enemy, const springai::AIFloat3& cell) const;
	// A unit IsAllHolding and the stall check count: one Attack orders with a spot range, not busy, not a straggler, not
	// an escort
	bool IsSpotOrdered(CCircuitUnit* unit, int frame) const;
	// The target is within its height-aware range (GetFireRangeFrom) of a unit standing at pos
	bool IsInFireRange(CCircuitUnit* unit, const springai::AIFloat3& pos) const;
	// quota.fight_stall (behaviour.json has the rules), for attack, raid and anti-heavy groups: units ordered on the
	// target, in range, still and neither firing nor hitting it. UpdateStalls decides the group first (the task then
	// responds and calls ResetStalls), else re-spots each stalled unit
	bool IsStallChecked() const;
	void UpdateStalls(int frame);
	bool IsGroupStalled() const { return isGroupStalled; }
	void ResetStalls(int frame);
	// The group stalled on target id again (count-th time within STALL_COUNT_RESET of the last): frames to skip it,
	// baseFrames doubling up to maxShift times (arty::FailSkipFrames). Kept across targets
	int CountStall(ICoreUnit::Id id, int frame, int baseFrames, int maxShift);
	struct SStallCount {
		int count;
		int frame;  // of the last stall
		int until;  // frame + the skip
	};
	std::map<ICoreUnit::Id, SStallCount> stallCounts;
	// A spot within STALL_SPOT_BAN of p is out for this unit (it stalled there)
	bool IsSpotBanned(CCircuitUnit* unit, const springai::AIFloat3& p, int frame) const;
public:
	// One of our units damaged an enemy (CMilitaryManager::OnEnemyDamaged): the stall check's hit
	void OnEnemyHit(CCircuitUnit* unit, const CEnemyInfo* enemy, int frame);
protected:
	// Sent to a firing spot (isRiskyOnly: a RISKY one) within 3 s: no pull-back
	bool IsOnFreshSpot(CCircuitUnit* unit, int frame, bool isRiskyOnly) const;
	// Centre of the firing-spot arc around the target for the whole group (radians, atan2(z, x)); false (default):
	// each unit's own bearing from the target
	virtual bool GetFireArcBearing(float& outBearing) const { return false; }
	// Where the group's front is centred (attack groups: the leader); false (default): none. With it, each ranged unit
	// prefers its own side of the firing-spot arc, as it stood beside the centre (FindFireSpot), so a group fans out
	// across the arc rather than closing in on the target's bearing
	virtual bool GetFireFrontCentre(springai::AIFloat3& outPos) const { return false; }
	// A firing cell the group was routed to off the firing-spot ring (attack groups: an inner ring cell, a cliff top or
	// face); false (default): none. FindFireSpot adds it and 4 spots round it, walked to on the group's route, for a
	// unit that needs a line of fire and has no spot that sees the target (never artillery or anti-heavy units), and
	// within PLANNED_CELL_BAND of it a unit is in its fire band
	virtual bool GetPlannedFireCell(const CEnemyInfo* enemy, springai::AIFloat3& outPos) const { return false; }
	// For the unit of claims[self]; the other claims crowd spots and back them up. arcBearing: GetFireArcBearing
	// (nullptr: none), then the unit's own and kept spots count only if on that arc. isClose: melee's close spots
	// (GetSpotRange), else within weapon range (Attack tries this for melee too when no close spot is safe)
	// outCands (quota.joint_spots): on SPOT, up to JOINT_CANDS safe spots of the same pass (margin or line), cheapest
	// first, with their costs; outPos is the first
	struct SSpotCand {
		springai::AIFloat3 pos;
		float cost;
	};
	static constexpr size_t JOINT_CANDS = 4;
	static constexpr float JOINT_BAND = 1.f;  // a candidate past the first one's cost + this isn't searched (a range of walk)
	FireSpot FindFireSpot(const std::vector<SFireClaim>& claims, size_t self, float safeThreat,
			const float* arcBearing, bool isClose, const CEnemyInfo* enemy, springai::AIFloat3& outPos,
			std::vector<SSpotCand>* outCands = nullptr) const;
	// FindFireSpot with the ring and the edges of this band (it tries a second one where the first has no safe spot)
	FireSpot FindBandSpot(const std::vector<SFireClaim>& claims, size_t self, float safeThreat,
			const float* arcBearing, bool isClose, const CEnemyInfo* enemy, const fireband::SBand& band,
			springai::AIFloat3& outPos, std::vector<SSpotCand>* outCands) const;
	// quota.joint_spots: the orders on the group's target (not escorts, nor melee units sent elsewhere), ranged and
	// close spots apart, 2 to JOINT_MAX of each, get their firing spots by one min-cost assignment of units to spots
	// (Hungarian) over each unit's safe candidates (FindFireSpot's outCands), spots within a crowd radius of each other
	// being one. outSpots: order index -> its result for OrderOnTarget: a SPOT from the solve, or the search's own
	// HOLD, RISKY, KITE or NONE (not searched twice); a unit none of whose safe spots was left to it isn't in it (the
	// greedy pick)
	struct SJointSpot {
		FireSpot spot;
		springai::AIFloat3 pos;
	};
	void SolveJointSpots(std::vector<SFireClaim>& claims, const std::vector<SOrder>& orders, float safeThreat,
			const float* arcBearing, std::unordered_map<size_t, SJointSpot>& outSpots) const;
	static constexpr size_t JOINT_MAX = 30;

	// Each unit's health-scaled power (pwr_mod power x sqrt(health %) x GetUnitPowerMod), in the order of 'units'. With
	// shields in the group, power has the unit's share of their charges (GetShieldShares) in place of its own full shield.
	// Health takes engine calls, so it is read once per frame, and again when the group changed or a unit was hit
	struct SUnitStrength {
		CCircuitUnit* unit;
		float power;
	};
	const std::vector<SUnitStrength>& GetUnitStrengths() const;
	// Per unit (order of 'units'): its share of the group's shields (each full charge split over the armed units
	// inside it, as the threat map splits enemy shields); empty when the group has no shields
	std::vector<float> GetShieldShares(int frame) const;
	float GetStrengthSum() const;  // sum of GetUnitStrengths
	// What a unit of ours counts for in this group's strength (judged against the raid view's threat in a raid task): 1,
	// but a raid defence group's (CRaidDefendTask::GetUnitPowerMod)
	virtual float GetUnitPowerMod(CCircuitUnit* unit) const { return 1.f; }
	// Group strength the task's escape compares threat against; <= 0: no escape, firing spots aren't limited
	virtual float GetEscapeSafeThreat() const { return -1.f; }
	// Threat at pos left out wherever the task weighs threat (GetTaskThreatAt, target picks): none, but an anchored
	// riot's enemy raiders (quota.raid_defence.riot_ignore_raiders), and the target's own out of its reach
	// (GetOwnThreatAt). isTargetPick: taken off next to GetFreeThreatAt's, so not the target's when that has it already
	float GetIgnoredThreatAt(CCircuitUnit* unit, const springai::AIFloat3& pos, bool isTargetPick = false) const;
	// Closes in on its target as a melee unit does (close spots, no kiting): the melee attribute, or an anchored riot
	// (quota.raid_defence.riot_melee)
	bool IsMeleeUnit(CCircuitUnit* unit) const;
	int attackRepeat = FRAMES_PER_SEC * 3;  // re-send attack orders this often (frames)
	// Attack, for each unit on the group's target: true = it needs no firing spot now, it keeps (or was just given) a
	// direct attack from where it is. Default: never (CGunshipTask)
	virtual bool KeepAttackRun(const std::vector<SFireClaim>& claims, size_t self, int frame, int timeout) { return false; }
	// Our strength around p for claims[self] (FindFireSpot): its own and that of the claims within SUPPORT_RADIUS of p,
	// with the group size bonus, at most safeThreat
	float GetSupportAt(const std::vector<SFireClaim>& claims, size_t self, const springai::AIFloat3& p,
			float safeThreat) const;
	bool isFireSpotChase = true;  // at a firing spot: true = Attack order (engine may chase), false = fight from the spot
	// HOLD with the target in weapon range: true = an attack on it from the unit's spot (it shoots that target first,
	// even on hold fire, and stays there after), false = fight at the spot (whatever comes into range)
	bool isHoldAttack = false;
	// > 0: a unit already ordered on the target is re-ordered for a tile change only once the target moved
	// this far (elmos) from where it was at the last orders; the repeat timer still applies
	float retargetMove = -1.f;
	springai::AIFloat3 lastOrderTargetPos;
	float fireSpotReach = -1.f;  // > 0: units farther than this x their fire range from the target get no attack order and keep travelling
	float crowdRadius = 80.f;  // other claims within this of a firing spot crowd it (FindFireSpot)
	// > 0: each other group with a claim (CMilitaryManager::GetAhClaims, read by each Attack pass that orders a unit)
	// within this of a firing spot costs it half a range of walk (FindFireSpot): different anti-heavy groups spread out.
	// The spot a unit holds (kept, or where it stands) pays only for groups on their target before it (GetSpreadRank):
	// the newcomer gives way, the incumbent fires on
	float spreadRadius = 0.f;
	F3Vec spreadClaims;
	std::vector<int64_t> spreadRanks;  // each claim's group (GetSpreadRank)
	// May a unit fire from p (FindFireSpot skips the spot if not)? Default: yes. Anti-heavy: outside its pick zones
	virtual bool IsFireSpotAllowed(const springai::AIFloat3& p) const { return true; }
	// While isSpotDisc: FindFireSpot only weighs spots within the disc (an escort's stay disc, CAttackTask)
	bool isSpotDisc = false;
	springai::AIFloat3 spotDiscPos;
	float spotDiscSqRadius = 0.f;
	// Enemies with no spot in an escort's disc lately, per unit type: skipped by that type until then (compared only)
	std::map<std::pair<const CEnemyInfo*, int>, int> spotDiscBans;
	bool IsDiscBanned(const CEnemyInfo* enemy, const CCircuitDef* cdef) const;
	// Units Attack doesn't order on the group's target (quota.escort). Default: unarmed support units (shields), which
	// never get attack orders; CAttackTask adds its escorts
	virtual bool IsEscortUnit(CCircuitUnit* unit) const;
	// Escorts' orders: unarmed ones are moved, armed ones get an SOrder with a disc in orders (or hold). Before the
	// pass, so they claim spots in it with the others. isRepeat: the repeat timer ran out. Default: none
	virtual void OrderEscorts(std::vector<SFireClaim>& claims, std::vector<SOrder>& orders, int frame, bool isRepeat,
			int timeout) {}
public:
	// Has a real weapon: an attacker that isn't a mobile bomb (a unit without a weapon whose wide death explosion
	// CCircuitDef counts as one: a shield's would)
	static bool IsArmedUnit(const CCircuitDef* cdef);
	// Support (role or "support" attribute) without a real weapon: Aspis, Funnelweb
	static bool IsUnarmedSupport(const CCircuitDef* cdef);
	// An air weapon and no ground or water one (Gremlin, Angler)
	static bool IsAntiAirOnly(const CCircuitDef* cdef);
protected:
	// Attack skips this unit (no attack order, keeps travelling). Default: fireSpotReach
	virtual bool IsOutOfReach(CCircuitUnit* unit, int frame) const;
	// Attack leaves this unit alone: it is stepping out of the target's reach while it reloads (ISquadTask scoot)
	virtual bool IsScooting(CCircuitUnit* unit) const { return false; }
	// Firing spot each unit was last sent to (pointers only compared, never dereferenced)
	struct SFireSpot {
		springai::AIFloat3 pos;
		int frame;  // when it was last ordered
		bool isRisky;
	};
	std::map<CCircuitUnit*, SFireSpot> fireSpots;
	// quota.fight_stall (UpdateStalls), per unit (pointers only compared)
	struct SStall {
		springai::AIFloat3 stillPos;  // where it stopped
		int stillSince;  // frame it stopped
		int hitFrame = -1;  // it last damaged the target; -1: not since the target was set
		int damagedFrame = -1;  // it was last damaged; -1: not since the target was set
		int banFrame = -1;  // its spot was last banned; -1: not since it stopped
	};
	std::map<CCircuitUnit*, SStall> stalls;
	struct SSpotBan {
		CCircuitUnit* unit;  // only compared
		springai::AIFloat3 pos;
		int until;
	};
	std::vector<SSpotBan> spotBans;  // all reset with the target (SetTarget)
	int groupHitFrame = -1;  // a unit of the group last damaged the target
	bool isGroupStalled = false;
	// Other enemies with no safe close spot by them lately, until when (AttackMeleeOther; pointers only compared)
	std::map<const CEnemyInfo*, int> meleeBans;
	// IsCloseIn units past the target's melee cap at the last AssignMeleeTargets: ranged spots (pointers only compared)
	std::set<CCircuitUnit*> closeOverflow;
	// Threat allowed at a spot for this strength (tasks with an escape override it)
	virtual float GetAllowedThreatAt(const springai::AIFloat3& pos, float strength) const {
		return std::numeric_limits<float>::max();
	}
	// The same, for a caller that compares it with threat (threat at or above it is danger): a task may skip work at
	// spots where that work can't change the comparison (CAttackTask: allied cover), so the result there may differ
	// from GetAllowedThreatAt but compares the same
	virtual float GetAllowedThreatFor(const springai::AIFloat3& pos, float strength, float threat) const {
		return GetAllowedThreatAt(pos, strength);
	}
	// Threat at p (GetTaskThreatAt) reaches what this strength allows there. No threat is never danger (allowances
	// are above 0), and the allowance is only worked out where there is threat
	bool IsDangerAt(CCircuitUnit* unit, const springai::AIFloat3& p, float strength) const;
	// quota.flee_reach: IsDangerAt without the threat of the enemies the group's discount leaves out, while
	// isFleeExclOn (the escape's own check). arriveSec >= 0: only those that can't fire on p by then (+ our reaction)
	bool IsFleeDangerAt(CCircuitUnit* unit, const springai::AIFloat3& p, float strength, float arriveSec = -1.f) const;
	// The feature's state for this task, made on first use; nullptr: off for this fight type
	CFleeReach* GetActiveFleeReach() const;
	SFleeState& UseFleeState();
	bool IsFleePathAhead() const;  // quota.flee_reach.path_ahead
	std::unique_ptr<SFleeState> fleeState;
	bool isFleeExclOn = false;  // the discount applies to IsFleeDangerAt (and the keep checks)

	FightType fightType;
	FightType behaviourType;  // GetBehaviourType
	springai::AIFloat3 position;  // attack/scout position

	float attackPower;
	float areaPower = 0.f;  // GetAreaPower
	float powerMod;
	int attackFrame;
	bool isSquad = false;  // an ISquadTask (IsSquadThreat)
	// NOTE: Never assign directly, use SetTarget() to avoid access to a dead target
	CEnemyInfo* target;

	std::set<CCircuitUnit*> cowards;
	std::set<CCircuitUnit*> shields;

	static F3Vec urgentPositions;  // NOTE: micro-opt
	static F3Vec enemyPositions;  // NOTE: micro-opt

public:  // flee helpers, also used by the commander flee (CBuilderManager::UpdateCommFlee)
	// AA flee cover: strength a friendly unit lends, health-scaled as squad strength is
	// (power * sqrt(health %)); 0 for nanoframes
	static float GetCoverPower(CAllyUnit* ally);
	// Flee cover: a static unit that defends against ground or water units nearby. The threat map's rule:
	// a ground/water threat range, which static AA and superweapons (range over 2000) don't get
	static bool IsStaticDefence(CCircuitDef* cdef);
	// Flee: an enemy we see now (not a last-known ghost) that can act and hit ground or water units: a mobile
	// armed unit that isn't anti-air only (mobile bombs count), not flying (isGunship: gunships count, planes
	// never do), or an unidentified radar blip that moves (a parked building blip is no danger).
	// outRange: its ground/water weapon range (a bomb's blast radius), 0 for a blip
	static bool IsGroundDanger(CEnemyInfo* enemy, bool isGunship, float& outRange);
	// IsGroundDanger's unit type test alone (no visibility or state checks)
	static bool IsGroundDangerDef(CCircuitDef* edef, bool isGunship, float& outRange);
	// Its threat as the artillery and anti-heavy flee checks weigh it: x its type's flee_thr_mod / thr_mod
	static float GetFleeThreatOf(const CEnemyInfo* enemy);
	// Flee: the nearest spot further from the danger than pos is, else the one furthest from it; nullptr if none
	static const springai::AIFloat3* PickFleeSpot(const springai::AIFloat3& pos, const springai::AIFloat3& dangerPos,
			const F3Vec& spots);
	// quota.arrival_map.rear_escape: where unit (artillery, an anti-heavy squad's leader) flees to. goal (PickFleeSpot's), or
	// if a matching enemy gets there first, the nearest of friends further from the danger and nearer than our base that it
	// gets to before one; goal if there is none. run: where it runs to now, if it does: kept till the enemy is 2 s ahead
	springai::AIFloat3 PreferFirstEscape(CCircuitUnit* unit, const springai::AIFloat3& dangerPos,
			const springai::AIFloat3& goal, const F3Vec& friends, const springai::AIFloat3& run) const;

	void MarkStrengthStale() const { strengthFrame = STALE_FRAME; }  // a unit's health changed: GetUnitStrengths reads again

private:
	static constexpr int STALE_FRAME = std::numeric_limits<int>::min();  // never a frame
	mutable std::vector<SUnitStrength> unitStrengths;  // GetUnitStrengths cache
	mutable float strengthSum = 0.f;
	mutable int strengthFrame = STALE_FRAME;  // frame it was read at
	static constexpr int NO_TARGET_FRAME = std::numeric_limits<int>::max();
	int targetFrame = NO_TARGET_FRAME;  // when the current target was set (SetTarget)
	static int nextSeniority;
	const int seniority = nextSeniority++;  // fighter tasks in creation order (GetSpreadRank)

#ifdef DEBUG_VIS
public:
	virtual void Log() override;
#endif
};

} // namespace circuit

#endif // SRC_CIRCUIT_TASK_FIGHTER_FIGHTERTASK_H_
