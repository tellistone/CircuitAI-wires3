/*
 * SquadTask.h
 *
 *  Created on: Jan 23, 2016
 *      Author: rlcevg
 */

#ifndef SRC_CIRCUIT_TASK_FIGHTER_SQUADTASK_H_
#define SRC_CIRCUIT_TASK_FIGHTER_SQUADTASK_H_

#include "task/fighter/FighterTask.h"
#include "task/fighter/Formation.h"
#include "terrain/path/MicroPather.h"
#include "unit/CircuitDef.h"

#include <algorithm>
#include <functional>
#include <limits>
#include <memory>

namespace circuit {

class CMap;
class CQueryPathSingle;
class CQueryPathMulti;
class CTerrainManager;

class ISquadTask: public IFighterTask {
protected:
	ISquadTask(ITaskManager* mgr, FightType type, float powerMod);
public:
	virtual ~ISquadTask();

	virtual void AssignTo(CCircuitUnit* unit) override;
	virtual void RemoveAssignee(CCircuitUnit* unit) override;
	// Abort/done moves units to the idle task without RemoveAssignee: give scooting units their move state back first
	virtual void Stop(bool done) override;
	// A destroyed unit needs no move state back: drop its scoot without sending it orders
	virtual void OnUnitDestroyed(CCircuitUnit* unit, CEnemyInfo* attacker) override;

	virtual void Merge(ISquadTask* task);

	CCircuitUnit* GetLeader() const { return leader; }
	float GetLowestSpeed() const { return lowestSpeed; }  // elmos per second: the pace the group walks at
	float GetHighestRange() const { return highestRange; }
	const springai::AIFloat3& GetLeaderPos(int frame) const;
	// A turret seen for the first time (CMilitaryManager::ReactSuddenThreat) at pos: if its reach (ground or air range,
	// as the leader, at most SUDDEN_RANGE_MAX) is within GetLookAhead of the leader, re-plan at the next threat-map
	// update instead of at the next decision, and allow the flee grace for SUDDEN_GRACE_WINDOW (IsInFleeGrace)
	void OnSuddenThreat(const CCircuitDef* edef, const springai::AIFloat3& pos, int frame);
	// Target claims: a raid group (isRaidClaim) or an attack group (isAttackClaim) other than us targets this enemy and
	// its leader is clearly nearer to it than pos (under CLAIM_NEARER x our distance). Near-equal groups may both keep
	// it, so two groups don't swap one target back and forth as they move. Never within sqFreeDist of pos: a claim
	// stops us heading for an enemy, not shooting one we already reach. Never inside the base defence radius either
	bool IsClaimedByNearer(const CEnemyInfo* enemy, const springai::AIFloat3& pos, float sqFreeDist,
			bool isRaidClaim, bool isAttackClaim, int frame) const;

	/*
	 * Rallies (quota.attack_merge.rally, quota.raid_rally: CMilitaryManager::UpdateRally)
	 */
	// Raw current strength (GetStrengthSum: power x sqrt(health share)): a rally compares it with enemy blobs
	float GetRallyStrength() const { return GetStrengthSum(); }
	// Current squad strength (health-scaled power) x powerMod x the group size bonus (GetCountPowerMod). The
	// thr_mod.distance curve and base bonus are applied per judged spot. Public: quota.raid_defence sums it
	float GetSafeThreat() const;
	// May the group led by unit join this one in a rally? Default: never (tasks without rallies)
	virtual bool IsRallyCompatible(CCircuitUnit* unit) const { return false; }

	/*
	 * Commander protect (quota.protect, CProtect)
	 */
	// Committed to the commander's fight while the protect says go (CProtect::IsActing)
	bool IsProtecting() const;
	// Running along an escape path: a committed group counts 0 meanwhile. Default: never
	virtual bool IsFleeing(int frame) const { return false; }
	// The cover the group lends others (quota.attack_ally_cover, CAllyCover) around its leader. Default: none
	virtual bool GetCoverDisc(int frame, springai::AIFloat3& outPos, float& outRange, float& outPower) { return false; }
	virtual bool IsEscaping(int frame) const override { return IsFleeing(frame) || IsFleeRunning(); }
	/*
	 * Set piece attack (quota.set_piece, CSetPiece)
	 */
	bool IsInSetPiece() const;  // latched by the running set piece (CSetPiece::Has)
	// Where it waits, committed: its set piece point until its release; invalid: none
	springai::AIFloat3 GetWaitPos() const;
	// Where its committed fight is: its set piece's target, else the protect's goal; invalid: none
	springai::AIFloat3 GetCommitGoal() const;
	// Committed to a central fight: protecting or in a set piece. Rallies, merges, guard pulls and the raid defence
	// leave it alone
	bool IsCommitted() const { return IsProtecting() || IsInSetPiece(); }
	// Would its own pick reject an enemy at pos with this strength (its allowance there, ally cover included)?
	bool IsRejectedAt(const springai::AIFloat3& pos, float strength) const;

	/*
	 * Support units' speed: support units always attach to a group, whatever the speeds (a group walks at its slowest
	 * unit's pace). Hosts their support units keep up with (quota.escort.speed_min x the slowest core unit's speed, the
	 * core being the non-support units) come first when they pick one (FindReinforceSquad, CSupportTask)
	 */
	struct SSpeedMix {
		float core = std::numeric_limits<float>::max();  // the slowest non-support unit; max: none
		float support = std::numeric_limits<float>::max();  // the slowest armed support unit; max: none
		void Add(const CCircuitDef* cdef);
		bool HasCore() const { return core != std::numeric_limits<float>::max(); }
	};
	SSpeedMix GetSpeedMix() const;
	// What joins with unit: the whole group it leads (attack or gathering), else the unit alone
	static SSpeedMix GetSpeedMix(CCircuitUnit* unit);
	// A preference, never a join rule (support units always attach): we have no core, joiner has no armed support
	// units, or the slowest of them walks at speedMin x our slowest core unit's speed (shields: CSupportTask)
	bool IsKeptUpBy(const SSpeedMix& joiner, float speedMin) const;

	/*
	 * Line formation (CFormation, behaviour.json "formation") while the squad walks its path outside combat
	 */
	// Lays the line out (at most twice a second) and releases units it finds stuck
	virtual void LateUpdate() override;
	virtual const CFormation* GetFormation() const override { return formation.IsOn() ? &formation : nullptr; }
	// May the squad walk in line now (besides walking its path in ROAM)? Default: no; tasks opt in
	virtual bool IsFormationAllowed(int frame) const { return false; }
	virtual bool IsFormationFlee(int frame) const { return false; }  // running away: rows in reverse, no waiting
	// Fire range the line's width is scaled by (formation.width_range)
	virtual float GetFormationRange() const { return lowestRange; }
	bool IsAnyEndangered() const { return !endangered.empty(); }  // a unit stood in danger at the last IsInDanger
	// How far from the leader a unit is far behind for a regroup (IsMustRegroup's distance, every unit counted)
	float GetRegroupDist() const { return std::max<float>(SQUARE_SIZE * 8 * units.size(), highestRange); }
protected:
	// Idle on purpose: the line formation steers it and it stands where its last formation move sent it, so
	// re-activating its path (Start) would only send it there again, and again once it is idle
	bool IsIdleInLine(CCircuitUnit* unit) const;
	// Standing facing, the line moves by shift (a step to a spot nearby), its front still that way; outPath: the path it
	// stands on there. False: not facing, or no room there (CFormation::SlideBy)
	bool SlideLine(const springai::AIFloat3& shift, F3Vec& outPath) { return formation.SlideBy(shift, outPath); }
	void EndLineFacing() { formation.EndFacing(); }  // the squad walks elsewhere: the line stops facing now

private:
	// Should unit lead instead of current (AssignTo, FindLeader)?
	static bool IsBetterLeader(const CCircuitUnit* unit, const CCircuitUnit* current);
	void FindLeader(decltype(units)::iterator itBegin, decltype(units)::iterator itEnd);
	// Formation on in config, allowed by the task, ROAM, and the leader walks a path (the line follows it)
	bool IsFormationActive(int frame) const;

public:
	// The group led by unit moves like ours: top speeds within speedRatio of each other, its leader no worse a mover
	// than ours (a smaller terrain area: it would take the lead (FindLeader) and drag the group back, or get stranded on
	// routes only our leader takes), and the same movement type (amphibious may join landers and floaters).
	// Public for the unarmed support walker's host pick (CSupportTask)
	bool IsMoveCompatible(CCircuitUnit* unit, float speedRatio) const;

protected:
	// Threat on the line from 'from' towards 'to' (out to maxReach) stays below allowedAt(spot, threat there) at each
	// sampled spot (one threat square apart); allowances are above 0, so no threat is always safe. The threat is
	// passed for allowances that compare the same when they skip work there (IFighterTask::GetAllowedThreatFor)
	template<typename AllowedAt>
	bool IsLineSafe(const springai::AIFloat3& from, const springai::AIFloat3& to, float maxReach,
			AllowedAt allowedAt) const;
private:
	float GetLineStep() const;  // IsLineSafe sampling step: the threat map square
	float GetLineThreatAt(springai::AIFloat3& p) const;  // corrects p onto the map, then our threat there

protected:
	bool IsMergeSafe() const;  // our leader stands on our ground (influence)
	// Nearest same-type task this one may join (no ground/influence check, see GetMergeTask)
	ISquadTask* CheckMergeTask();
	// Is the straight line from our leader to the host's leader safe to walk for merging?
	// Default: walkable and no threat at all (CQueryLineMap::IsSafeLine)
	virtual bool IsSafeMergeLine(const ISquadTask* host) const;
	// Every period updates (on updCount % period == 1, so any period that divides 32 also checks on the default's
	// updates), if the group stands where merging is safe (IsMergeSafe)
	ISquadTask* GetMergeTask(unsigned int period = 32);
	// Also releases stuck units (far from the regroup spot after 60 s, or a leader that didn't move between
	// regroups) to the idle pool; leader == nullptr afterwards if none are left
	bool IsMustRegroup();
	// Can this squad take count more units by merging (CheckMergeTask asks the host)? Default: always
	virtual bool IsRoomFor(size_t count) const { return true; }
	// IsMustRegroup ignores this unit. Default: it is scooting (stepping out of reach while it reloads)
	virtual bool IsRegroupExempt(CCircuitUnit* unit) const { return IsScooting(unit); }
	void ReleaseStuck(std::vector<CCircuitUnit*>& stuck);
	// speed caps every unit but newcomers still catching up (GetPathSpeed)
	void ActivePath(float speed = NO_SPEED_LIMIT);

	// A path's speed for this unit: speed, or no limit for a newcomer
	float GetPathSpeed(CCircuitUnit* unit, int frame, float speed) const {
		return IsNewcomer(unit, frame) ? NO_SPEED_LIMIT : speed;
	}
	// Every update (LateUpdate): newcomers whose time ran out, or that came within NEWCOMER_NEAR_DIST of the leader
	// (then they walk at the leader's speed on its path), stop being newcomers
	void UpdateNewcomers(int frame);
	bool isNewcomerOn = false;  // set by the task
	std::map<CCircuitUnit*, int> joinFrames;  // newcomer -> frame it joined
public:
	/*
	 * Newcomers (attack and raid groups: isNewcomerOn): units that joined a group that had units already (a merge, or a
	 * new unit assigned to it). Until they come within NEWCOMER_NEAR_DIST of the leader, for NEWCOMER_FRAMES (20 s) at
	 * most, they don't count for a regroup, the line formation doesn't slow for them, and they walk the group's routes at
	 * full speed, so the group never stops to wait for them. No regroup at all while the leader itself is one
	 */
	static constexpr int NEWCOMER_FRAMES = FRAMES_PER_SEC * 20;
	static constexpr float NEWCOMER_NEAR_DIST = 200.f;
	bool IsNewcomer(const CCircuitUnit* unit, int frame) const;
protected:
	// GetSafeThreat x CSetPiece::GetHoldMod: a set piece group waiting out of its target's weapons (and any outside
	// armed enemy's) judges its escape with the set piece's power
	float GetHoldSafeThreat() const;
	NSMicroPather::TestFunc GetHitTest() const;
	// Line of sight over terrain between two path-map squares (sector max elevation), from aimLift above the start to
	// targetLift above the end
	static NSMicroPather::TestFunc MakeHitTest(CTerrainManager* terrainMgr, float aimLift, float targetLift = SQUARE_SIZE);

	/*
	 * Escape check of attack and raid groups. Danger: threat at or above GetAllowedThreatAt for GetEscapeSafeThreat
	 */
	// Fills 'endangered' (units standing in danger; cloaked ones can't be shot) and 'isPathAheadUnsafe' (danger on the
	// leader's path ahead within GetLookAhead). True: the endangered units hold at least fleeShare of the group's strength
	bool IsInDanger(int frame, float fleeShare);
	// quota.flee_reach: the escape's danger check (IsInDanger), with the discount while the group holds one. Raw
	// danger is checked first; the call that counts comes last (endangered and the path ahead are its)
	bool IsFleeDanger(int frame, float fleeShare);
	// The keep check (IsFightOn, FindTarget's current target): the left-out enemies' threat at ePos that may still be
	// left out, those that can't fire on our firing spot at the target before it dies and we turn
	float GetFleeKeepExcl(const CEnemyInfo* enemy, const springai::AIFloat3& ePos, bool isTargetPick) const;
	bool IsFleeLapse() const;  // a held discount lapsed into this danger (on, not log)
	void MoveEscape(int frame);  // a lapse's escape moves at once, along the cone's way out
	bool IsFleePollDue(int frame);  // the task's own PollFlee: time for its next check
	virtual springai::AIFloat3 GetFleeHaven() const { return -RgtVector; }  // where the escape runs to: the cone's side
	// What the group walks in ~4 s, at least 400 elmos
	float GetLookAhead() const;
	// Faster than 0.5 elmos per frame: a firing spot goes stale at once
	static bool IsMoving(const CEnemyInfo* enemy);
	// Endangered units that didn't make the whole group flee go to the strength-weighted centre of the safe ones, at
	// most once a second; without RISKY spots (IsRiskySpotAllowed), so do units held on one. Also when the leader is the one in danger (the group follows its path, so a stuck leader would
	// keep everyone heading into it). A unit sent to a RISKY firing spot in the last 3 s stays.
	// isKeepSpots: also leave alone units sent to any firing spot in the last 3 s (the flee grace re-spots them first)
	void PullBackEndangered(int frame, bool isKeepSpots = false);
	// Flee grace (quota.attack_flee_grace, quota.raid_flee_grace). A turret just seen beside the one we fight can put
	// units in its range over the escape's line while the fight itself still passes. isMismatch: the group would flee
	// now from a target that still passes the task's own check (IsFightOn). For graceFrames the caller re-places firing
	// spots (at once on the first update: frame == graceFrame) and pulls back endangered units instead, and flees only
	// if the danger lasts. A grace starts only within SUDDEN_GRACE_WINDOW of OnSuddenThreat, once per turret seen, runs
	// its full time from its start, and ends early once the re-spot found no safe spot for endangered units holding
	// fleeShare of our strength (IsRespotHopeless). true: in grace
	bool IsInFleeGrace(int frame, bool isMismatch, int graceFrames, float fleeShare);
	bool IsRespotHopeless(int frame, float fleeShare) const;
	// Threat cost against this task's allowance for strength (GetRadialAllowedThreatAt) at each cell of a route
	// (IPathQuery::SetThreatAllowance). isDynamic: weighed against it; isMargin: clear of ground just under the escape's
	// line where it can (quota.danger_margin; not for a cloak-routed leader, on another threat scale)
	void SetRouteAllowance(IPathQuery* query, float strength, bool isDynamic, bool isMargin, float maxWeight = 0.f) const;
	// The allowance as SetRouteAllowance samples it: along one ray from our base, so only its part that depends on
	// distance from the base. GetAllowedThreatAt, unless that has per-spot terms (CAttackTask: allied cover, which its
	// routes carry in their threat layer instead)
	virtual float GetRadialAllowedThreatAt(const springai::AIFloat3& pos, float strength) const {
		return GetAllowedThreatAt(pos, strength);
	}
	int suddenFrame = -FRAMES_PER_SEC * 60;  // last turret first seen within our reach (OnSuddenThreat), until a grace
	int graceFrame = -FRAMES_PER_SEC * 60;  // start of the last grace
	std::vector<CCircuitUnit*> endangered;  // from the last IsInDanger
	bool isPathAheadUnsafe = false;  // from the last IsInDanger
	int pullFrame = 0;  // last pull-back

	/*
	 * Shoot and scoot: while engaged, a unit whose weapon is still reloading and that stands within the target's ground
	 * range + its scoot margin steps back (away from the target, along the line to its scoot anchor) to just outside
	 * it, and fights again once reloaded enough, or sooner if walking back into range would take longer than the
	 * reload it has left. Out of the target's reach it stays put and reloads (other enemies are the flee's job). No
	 * scoot when there isn't time to get out and back before the weapon is ready. The rest of the squad fights on.
	 * Scoots exist only while the squad is engaged: they end when it stops.
	 * Call UpdateScoots every update; Attack, the pull-back and the regroup check skip scooting units
	 */
	static constexpr float DEFAULT_SCOOT_MARGIN = 100.f;  // reload_scoot_margin when unset (tasks may override)
	virtual bool IsScooting(CCircuitUnit* unit) const override { return scoots.find(unit) != scoots.end(); }
	// Elmos beyond the target's range a scooting unit steps to; < 0 = this unit never scoots.
	// Default: reload_scoot units (not mines or aircraft): reload_scoot_margin, else DEFAULT_SCOOT_MARGIN
	virtual float GetScootMargin(CCircuitUnit* unit) const;
	// Should this unit (GetScootMargin >= 0) be out of reach now? Default: main weapon below reload_scoot reloaded
	virtual bool IsUnitReloading(CCircuitUnit* unit, int frame) const;
	// A scooting unit is reloaded enough. Default: drop its old target so the next Attack re-orders it, and (engaged)
	// ask for an update now, or (not engaged) Start it on the squad's path
	virtual void OnScootEnd(CCircuitUnit* unit, int frame, bool isEngaged);
	virtual void OnScootStart(CCircuitUnit* unit) {}
	// The point a scoot steps back towards, along the line from the target. Default: the unit itself (straight away)
	virtual springai::AIFloat3 GetScootAnchor(CCircuitUnit* unit, const springai::AIFloat3& uPos) const { return uPos; }
	// Every update: scoot reloading units while engaged, and end the scoot of units reloaded enough, or whose walk back
	// into range takes as long as the reload they have left. Not engaged: every scoot ends.
	// A unit out of the target's reach doesn't start a scoot (it reloads there). Re-checked once a second while scooting
	void UpdateScoots(int frame);

private:
	struct SScoot {
		int frame;  // last scoot check
		springai::AIFloat3 dest;  // last spot it was sent to
	};
	using Scoots = std::map<CCircuitUnit*, SScoot>;
	// Starts (scoot == nullptr) or renews a scoot
	void Scoot(CCircuitUnit* unit, SScoot* scoot, int frame, float margin);
	// Away from the target towards the scoot anchor, just outside its ground range + margin
	springai::AIFloat3 GetScootSpot(CCircuitUnit* unit, const springai::AIFloat3& uPos, float margin) const;
	// Does walking dist take as long as the unit's weapon has left to reload?
	bool IsWalkLongerThanReload(CCircuitUnit* unit, int frame, float dist) const;
	// While scooting a unit is on hold position: the engine's idle auto-attack (weapon range + 200 elmos on
	// maneuver) would otherwise walk it straight back in after its scoot move ends or it stops. Off: GetMoveState
protected:
	void SetScootHold(CCircuitUnit* unit, bool isHold);
	// The target's ground range (0 for a radar blip: the margin alone)
	float GetTargetGroundRange() const;
private:
	// Erases the scoot, gives the unit its move state back, then OnScootEnd
	void EndScoot(Scoots::iterator it, int frame, bool isEngaged);
	Scoots scoots;  // reloading units stepping out of reach (on hold position)

protected:
	/*
	 * Threat-capped paths and the squad flee (anti-air, anti-heavy)
	 */
	static constexpr float FALLBACK_PATH_RANGE = DEFAULT_SLACK * 4;  // goal tolerance of safety, base, commander and flee paths
	static const int FLEE_REPLAN_FRAMES = FRAMES_PER_SEC * 2;  // re-plan the flee this often while the danger stays
public:  // also used by the commander flee (CBuilderManager::UpdateCommFlee)
	// Is an unidentified radar blip at p high enough above the ground (or water surface) to be a plane?
	static bool IsHighBlip(CMap* map, const springai::AIFloat3& p);
protected:
	/*
	 * Target picks: runners not worth chasing (attack, raid)
	 */
	static constexpr float CHASE_SPEED_MOD = 0.8f;  // x our top speed: a runner this fast is not chased
	static constexpr float OUTRANGE_CHASE_SPEED_MOD = 0.75f;  // x our top speed: nor this fast, if it outranges us
	static constexpr float NO_CHASE_SPEED_MOD = 0.4f;  // x the above: an enemy raider or scout, for "no_chase" units
	static_assert(CHASE_SPEED_MOD >= OUTRANGE_CHASE_SPEED_MOD, "IsRunningAway: sqSpeed >= sqOutrangeSpeed");
	static constexpr float OUTRANGE_MOD = 1.1f;  // outranges us: ground range over ours x this (not by a few elmos)
	// Enemy roles chased whatever their range (the outranging rule is off for them): anti-heavy, support, artillery
	static constexpr CCircuitDef::RoleM OUTRANGE_CHASED_ROLES = CCircuitDef::RoleMask::AH
			| CCircuitDef::RoleMask::SUPPORT | CCircuitDef::RoleMask::ARTY;
	// Is the enemy moving away from pos at sqSpeed or more (elmos per frame, squared), or at sqOutrangeSpeed or more
	// when its ground/water weapons (IsGroundDangerDef: not anti-air only) outrange ourRange x OUTRANGE_MOD and it has
	// none of OUTRANGE_CHASED_ROLES? sqSpeed must be at least sqOutrangeSpeed. Unknown type (radar blip): not outranging.
	// isNoChase (our units have the "no_chase" attribute): an enemy raider or scout beyond ourRange already counts at
	// NO_CHASE_SPEED_MOD x sqSpeed's speed
	static bool IsRunningAway(CEnemyInfo* enemy, const springai::AIFloat3& pos, float sqSpeed, float sqOutrangeSpeed,
			float ourRange, bool isNoChase = false);
	// Multiplier on GetPathThreatCap's squad allowance; < 0 = no cap at all
	virtual float GetPathThreatMod() const { return 1.f; }
	// Pathfinder threat cap for a route from startPos to goals (see .cpp): GetPathThreatAllowance, never below the
	// threat where the unit stands
	float GetPathThreatCap(CCircuitUnit* unit, const springai::AIFloat3& startPos, const F3Vec& goals) const;
	// The same without that floor (judging a spot, not a walk out of danger)
	float GetPathThreatAllowance(CCircuitUnit* unit, const springai::AIFloat3& startPos, const F3Vec& goals) const;
	// Path for unit to goal (isCapped: under GetPathThreatCap, else through any threat); apply runs if still current
	void QueryPath(CCircuitUnit* unit, const springai::AIFloat3& goal, float range, bool isCapped,
			std::function<void (const CQueryPathSingle*)>&& apply);
	// Path for the leader to the nearest of goals within range, under GetPathThreatCap
	void QueryPathMulti(const F3Vec& goals, float range, std::function<void (const CQueryPathMulti*)>&& apply);
	// The nearest enemy we see now that can act and shoot the squad (IsGroundDanger; isGunship: gunships count),
	// within its ground (or water) weapon range + GetDangerStart + margin of any squad unit; IsFleeIgnored enemies and
	// high radar blips (planes) don't count. dangerThreat: the GetFleeThreat of every such enemy, each counted once
	CEnemyInfo* FindFleeDanger(float margin, bool isGunship, float& dangerThreat) const;
	virtual bool IsFleeIgnored(CEnemyInfo* enemy) const { return false; }  // FindFleeDanger skips it
	// An enemy's reach beyond its range before the flee margin. Default: none (anti-heavy: its own start margin)
	virtual float GetDangerStart(const CEnemyInfo* enemy) const { return 0.f; }
	// What an enemy weighs against cover. Default: its threat (anti-heavy: no cover outweighs one cover can't reach)
	virtual float GetFleeThreat(CEnemyInfo* enemy) const;
	// Escorts next to pos (our and allied armed units within allyRadius: mobile ones that aren't aircraft or of
	// ownRole (main role, so squads of one kind can't cover each other), and static defences that can hit ground),
	// minus enemyThreat, reach allyThreat
	virtual bool IsFleeCovered(const springai::AIFloat3& pos, float enemyThreat, float allyThreat, float allyRadius,
			CCircuitDef::RoleT ownRole) const;
	// Flee goal for the leader away from dangerPos: a safe spot (attack/defend group leaders, else a defended mex
	// cluster, else base) or the base (PickFleeSpot); nullptr if none. Fills fleeSpots
	const springai::AIFloat3* FindFleeGoal(const springai::AIFloat3& dangerPos);
	F3Vec fleeSpots;  // FindFleeGoal scratch
	// The squad flee (anti-air, anti-heavy), every update before anything else: run from the nearest enemy within its
	// range + margin of a squad unit (FindFleeDanger), unless escorts next to the leader cover every enemy in reach
	// (IsFleeCovered; allyThreat < 0 = never covered). While fleeing the reach is range + endMargin (>= margin), so an
	// enemy at the edge can't switch the flee on and off. FleeFrom plans the run, again every FLEE_REPLAN_FRAMES while
	// the danger stays; OnFleeEnd runs once it's gone. margin < 0 = off. True while fleeing
	bool UpdateFlee(float margin, float endMargin, bool isGunship, float allyThreat, float allyRadius,
			CCircuitDef::RoleT ownRole);
	virtual void FleeFrom(const springai::AIFloat3& dangerPos) {}
	virtual void OnFleeEnd() {}
	bool IsFleeRunning() const { return isFleeing; }  // UpdateFlee's state
private:
	bool isFleeing = false;
	int fleeReplanFrame = 0;  // UpdateFlee re-plans the flee from this frame
protected:

	float lowestRange;
	float highestRange;
	float lowestSpeed;
	float highestSpeed;
	// NOTE: Using unit instead of area directly may save from processing UpdateAreaUsers
	CCircuitUnit* leader;  // slowest, weakest unit, true leader
	springai::AIFloat3 groupPos;
	springai::AIFloat3 prevGroupPos;
	std::shared_ptr<PathInfo> pPath;

	int groupFrame;
private:
	CFormation formation;  // the line while walking (LateUpdate)

#ifdef DEBUG_VIS
public:
	virtual void Log() override;
#endif
};

template<typename AllowedAt>
bool ISquadTask::IsLineSafe(const springai::AIFloat3& from, const springai::AIFloat3& to, float maxReach,
		AllowedAt allowedAt) const
{
	springai::AIFloat3 dir = to - from;
	dir.y = 0.f;
	const float dist = dir.Length2D();
	if (dist < 1.f) {
		return true;
	}
	dir /= dist;
	const float reach = std::min(maxReach, dist);
	const float step = GetLineStep();
	for (float d = step; d <= reach; d += step) {
		springai::AIFloat3 p = from + dir * d;
		const float threat = GetLineThreatAt(p);
		if ((threat > 0.f) && (threat >= allowedAt(p, threat))) {
			return false;
		}
	}
	return true;
}

} // namespace circuit

#endif // SRC_CIRCUIT_TASK_FIGHTER_SQUADTASK_H_
