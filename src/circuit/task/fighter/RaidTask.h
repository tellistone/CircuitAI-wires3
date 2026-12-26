/*
 * RaidTask.h
 *
 *  Created on: Jan 6, 2016
 *      Author: rlcevg
 */

#ifndef SRC_CIRCUIT_TASK_FIGHTER_RAIDTASK_H_
#define SRC_CIRCUIT_TASK_FIGHTER_RAIDTASK_H_

#include "task/fighter/SquadTask.h"
#include "unit/CoreUnit.h"

#include <map>

namespace circuit {

class CMilitaryManager;

class CRaidTask: public ISquadTask {
public:
	CRaidTask(ITaskManager* mgr, float maxPower, float powerMod);
protected:
	CRaidTask(ITaskManager* mgr, FightType type, float maxPower, float powerMod);  // tasks built on the raid group
public:
	virtual ~CRaidTask();

	virtual bool CanAssignTo(CCircuitUnit* unit) const override;
	virtual void AssignTo(CCircuitUnit* unit) override;
	virtual void RemoveAssignee(CCircuitUnit* unit) override;

	virtual void Start(CCircuitUnit* unit) override;
	virtual void Update() override;

	virtual void OnUnitIdle(CCircuitUnit* unit) override;
	// quota.raid_turret_first: notes an enemy turret (an armed static) that hit one of our units (turretHits)
	virtual void OnUnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker) override;

	// quota.raid_rally: a raider whose group moves like ours (IsMoveCompatible at quota.attack_merge.speed_ratio)
	virtual bool IsRallyCompatible(CCircuitUnit* unit) const override;
	// The group led by unit (or the unit alone) and ours together keep all speeds within quota.attack_merge.speed_ratio
	bool IsSpeedSpreadOk(CCircuitUnit* unit) const;
	virtual bool IsFleeing(int frame) const override { return frame < fleeFrame; }  // running from an escape
	// quota.flee_reach: the poll's check of the group (IFighterTask::PollFlee)
	virtual bool PollFlee(int frame) override;
	// quota.cluster: pass on this target until the frame (a cluster's HOLD near us, or an enemy our units fled from)
	void HoldTarget(ICoreUnit::Id id, int until) {
		int& held = heldTargets[id];
		held = std::max(held, until);
	}
	// Our ground, as quota.raid_home_raiders reads it (IsOnHomeGround); quota.cluster's raid mode too
	static bool IsHomeGround(CCircuitAI* circuit, const springai::AIFloat3& pos);

protected:
	/*
	 * Hooks for tasks built on the raid group (CRaidDefendTask). The defaults are the raid group's own behaviour
	 */
	// May take more units: up to maxPower, and during a raid rally until its strength (with the group size bonus)
	// reaches the rally's goal. Units of other types may join only during a raid rally, and only compatible ones
	virtual bool HasRoom() const;
	// GetMergeTask, but in a rally every 2 updates, and judged by the straight line (IsSafeMergeLine), not influence
	virtual ISquadTask* GetRaidMergeTask();
	// May it chase a bigger raid group to join it (quota.raid_rally)? Default: yes
	virtual bool IsChaseAllowed() const { return true; }
	// May FindTarget pick this enemy, or route to it? isZone: in our protect ward's zone (CProtect::IsZoneEnemy) or a
	// released set piece's target member; isCurrent: our target until this pick. Default: any (the pick's own checks
	// still apply), but not a member of a raid that raid defence tracks (its groups deal with those) unless in contact
	// or in our way, and quota.raid_skip_home_raiders and raid_home_raiders for enemy raiders and scouts (see raiderRule)
	virtual bool IsTargetAllowed(const CEnemyInfo* enemy, bool isZone, bool isCurrent) const;
	// In contact: within the leader's GetContactReach (our current target out to TARGET_KEEP x that)
	bool IsInContact(const CEnemyInfo* enemy, bool isCurrent) const;
	// The longer of our unit type's range and the enemy's ground range, that at most our sight (one that outranges us
	// is shooting us; artillery far off isn't), + CONTACT_SLACK
	static float GetContactReach(const CCircuitDef* cdef, const CCircuitDef* edef);
	static constexpr float CONTACT_SLACK = 100.f;
	static constexpr float TARGET_KEEP = 1.25f;
	// A preferred target: the nearest one wins over the most threatening. Default: CMilitaryManager::IsRaidPreferred;
	// isTurretMode (quota.raid_turret_first): the turrets that hit us lately (turretHits) instead
	virtual bool IsPreferredTarget(const CEnemyInfo* enemy, const CCircuitDef* edef, bool isTurretMode) const;
	// May it route to enemies in contested clusters (quota.contested)? Default: yes
	virtual bool IsContestedAllowed() const { return true; }
	// How far ahead of a moving enemy it heads, to meet it where it will be (CEnemyInfo::GetInterceptPos): its routes,
	// and a moving target out of a unit's range. Default: quota.raid_lead_sec (0: where it is)
	virtual float GetLeadSec() const;
	// ... the spot a unit at from, at speed, heads for (GetLeadSec ahead at most)
	virtual springai::AIFloat3 GetLeadPos(const CEnemyInfo* enemy, const springai::AIFloat3& from, float speed) const;
	// Nothing to hunt (no target, no route to one). Default: FallbackRaid (roam the raid spots)
	virtual void OnNoTarget(bool isContestedAllowed) { FallbackRaid(isContestedAllowed); }
	// Where the escape runs to. Default: an undefended enemy mex (CMilitaryManager::GetFleeMex), else the refuge: the
	// nearest of our groups and turrets stronger than the threat where we stand, if nearer than the closest haven, else
	// that haven, else our base (GetFleeRefuge). No escape within FLEE_HOME_DIST of the refuge: running gets us nowhere
	virtual springai::AIFloat3 GetFleeHaven() const;
	static constexpr float FLEE_HOME_DIST = 400.f;
	static constexpr int FLEE_HOLD_FRAMES = FRAMES_PER_SEC * 3 / 2;  // an escape keeps running 1.5 s after the danger was last read
	// Is the escape off (a fight it was ordered into)? Default: no
	virtual bool IsEscapeOff() const { return false; }
	// A raider with no safe firing spot doesn't walk in alone to the least dangerous one: it is pulled back
	virtual bool IsRiskySpotAllowed() const override { return false; }

	CMilitaryManager* GetMilitaryMgr() const;
	bool IsInRally() const;  // a raid rally is on and we are its host or a joiner
	bool IsCautious(int frame) const { return frame < fleeFrame + FRAMES_PER_SEC * 4; }  // just escaped
	// In a rally: the straight line to the other leader under our allowance, as our escape judges it. Else the default
	virtual bool IsSafeMergeLine(const ISquadTask* host) const override;
	// The chase route's cap (the only capped QueryPath of a raid group): x0.75 for 4 s after an escape, as FindTarget
	virtual float GetPathThreatMod() const override;

	/*
	 * Raid rally joiner (quota.raid_rally): chase the nearest bigger compatible raid group within CHASE_TRAVEL_SEC
	 * and merge into it. Fights back only at targets in range on the way. No safe route: raid normally (never wait);
	 * CHASE_FAILS empty routes in a row: raid normally for CHASE_RETRY_FRAMES
	 */
	// The group to chase now (nullptr: raid normally). Keeps the last one while it is still bigger and in reach
	CRaidTask* UpdateChase(int frame);
	bool IsChaseable(const CRaidTask* group, int frame, float sqMaxDist) const;  // bigger, compatible, reachable, near
	const CRaidTask* FindChaseTask(int frame) const;  // the nearest chaseable group within CHASE_TRAVEL_SEC
	void Chase(int frame, const CRaidTask* group);
	void ApplyChasePath(const CQueryPathSingle* query);
	const CRaidTask* chaseTask;  // the group we chase (validated against the task set before use)
	int chaseFails;  // empty chase routes in a row
	int chaseRetryFrame;  // after CHASE_FAILS: raid normally until this frame
	bool isChaseSkip;  // the last chase route came back empty: the next decision raids normally
	int chaseRouteFrame;  // the last chase route: when asked, for which goal (reused CHASE_ROUTE_FRAMES)
	springai::AIFloat3 chaseGoal;
	std::shared_ptr<PathInfo> chaseRoute;  // ...once it arrived (kept only while the leader walks it)
	bool isChaseDest;  // 'position' is a chase goal: FallbackRaid picks a new destination
	int nearFightFrame;  // beside the chased group: the last Fight order to its leader, when and where
	springai::AIFloat3 nearFightPos;  // -RgtVector: none since other orders

	bool FindTarget();
	// quota.raid_home_raiders: pos is within the base defence radius, or in a choke-map region held by our ally team,
	// or contested with our buildings in it (CChokeMap::IsOursOrContested); off the region graph (deep water, a cliff),
	// our influence territory. True while the choke map isn't built yet (the rule waits for it)
	bool IsOnHomeGround(const springai::AIFloat3& pos) const;
	// quota.raid_home_raiders, for enemy raiders and scouts this pick (FindTarget sets it; committed fights and our
	// current target always pass). AWAY, our leader off our ground (or anywhere, quota.raid_skip_home_raiders while raid
	// defence is on): only one in contact with any of our units, or in our way (IsInTheWay). HOME: any in pick range, and
	// as a route goal only one on our ground (no walk to the border after a raider it would drop there), or there within
	// HOME_RAIDER_KEEP
	enum class RaiderRule: char {OFF, HOME, AWAY} raiderRule = RaiderRule::OFF;
	float sqRaiderPickRange = 0.f;  // HOME and IsInTheWay: FindTarget's pick range
	mutable bool isRaiderSkipped = false;  // AWAY: a raider or scout was passed on this pick (RAID log)
	// quota.raid_clear_way: in our pick range, and within the longer of the leader's and its own range (eRange) +
	// raid_clear_way elmos of a way ahead, and between the leader and that way's far end. The ways: the leader's path
	// from its nearest point on, and the straight line toward 'position', each as far as the pick range. The pick's
	// threat checks still decide: a big group clears a small one in its way, a small group still goes round a big one
	bool IsInTheWay(const CEnemyInfo* enemy, float eRange) const;
	// quota.raid_turret_first, each pick: forgets turrets dead or last hitting us longer ago than raid_turret_first
	// (our current target's entry kept fresh: one we shoot stays first till it dies or we drop it), and sets
	// isTurretFire while one left is in our pick range. Then FindTarget also picks as if those turrets were our only
	// preferred targets, and takes that pick only if one of them passed it; else the usual preferred targets stand
	void UpdateTurretFire(const springai::AIFloat3& pos, const CEnemyInfo* prevTarget);
	// quota.raid_route_range: the last pick routed to enemies (the range is ROUTE_KEEP x while it does)
	bool wasRouting = false;
	static constexpr float ROUTE_KEEP = 1.25f;
	std::map<ICoreUnit::Id, int> turretHits;  // enemy turrets that hit one of our units, and when
	bool isTurretFire = false;  // a turret that hit us lately is in our pick range (it may not pass the pick)
	void FillWayAhead() const;  // IsInTheWay's first ask in a pick
	mutable F3Vec wayAhead;  // the path ahead, the leader's position first
	mutable springai::AIFloat3 wayLineEnd;  // the straight line's end (the leader's position: no 'position')
	mutable bool isWayFilled = false;  // the ways are built for this pick
	mutable bool isWayPassed = false;  // IsInTheWay let one through this pick (RAID log)
	mutable std::map<ICoreUnit::Id, int> homeRaiderFrames;  // HOME: raiders and scouts last seen on our ground, and when
	static constexpr int HOME_RAIDER_KEEP = FRAMES_PER_SEC * 5;
	void ApplyTargetPath(const CQueryPathMulti* query);
	// isContestedAllowed: may head for a contested cluster (not after a failed route to targets: its path is uncapped)
	void FallbackRaid(bool isContestedAllowed = true);
	// quota.raider_spot: keep or pick the scored spot to roam to. true = 'position' is that spot; false = roam the
	// old way, which must pick a new destination now if isSpotDone (the spot we were heading to is done, no next one)
	bool UpdateRaidSpot(float safeThreat, bool mustRepick, bool isDanger, bool& isSpotDone);
	// The roam route to 'position': threat as a cost, the group's strength as the allowance. isKeep: the route the
	// leader walks is kept instead while it goes to the same spot, was planned under ROAM_KEEP_FRAMES ago, and has no
	// danger on the stretch ahead or to any unit
	void PlanRoamRoute(int frame, bool isKeep);
	// A new roam goal (GetRepathDist from the last), or a new nearest meet point of a route at enemies: the units walk
	// straight at it till its route comes. Default: no
	virtual bool IsMoveAtOnce() const { return false; }
	void MoveAtOnce(const springai::AIFloat3& pos, int frame);
	// A new route, or new wait orders, once the spot moved this far
	virtual float GetRepathDist() const { return 200.f; }
	void ApplyRaidPath(const CQueryPathSingle* query);
	// Wait at a spot (CRaidDefendTask's goal, a set piece's point): within PARK_RADIUS each unit holds still at its own
	// spot by it (Park, HoldUnit), else the roam route there, kept while the spot stays within GetRepathDist of its goal.
	// No path queries while it waits
	void WaitAt(int frame, const springai::AIFloat3& spot);
	// Wait orders, sent again only when something changed: the spot, a fight or an escape since, a merge, a regroup,
	// a route walked, or every PARK_ORDER_FRAMES
	void Park(int frame, const springai::AIFloat3& dest);
	void ParkUnit(CCircuitUnit* unit, int frame);
	// Stands at its own fixed spot by pos (a patrol on that spot: still, but it fights what comes in range)
	void HoldUnit(CCircuitUnit* unit, const springai::AIFloat3& pos, int frame);
	bool isParked;
	springai::AIFloat3 parkPos;
	int parkFrame;  // the last wait orders
	size_t parkCount;  // units then: after a merge the newcomers get them too

	// Escape: current group strength vs threat where the units are and just ahead on the path
	float GetSafeThreatAt(const springai::AIFloat3& pos, float safeThreat) const;
	// Without quota.protect's boost (CProtect::GetBoost, a per-spot term): only the part that depends on distance from
	// our base, as routes sample it along one ray (SetRouteAllowance)
	float GetBaseSafeThreatAt(const springai::AIFloat3& pos, float safeThreat) const;
	virtual float GetRadialAllowedThreatAt(const springai::AIFloat3& pos, float strength) const override {
		return GetBaseSafeThreatAt(pos, strength);
	}
	// Firing spots (IFighterTask::Attack) skip spots the escape would call dangerous. quota.set_piece: waiting out of
	// its target's weapons (and any outside armed enemy's), x CSetPiece::GetHoldMod
	virtual float GetEscapeSafeThreat() const override { return GetHoldSafeThreat(); }
	virtual float GetAllowedThreatAt(const springai::AIFloat3& pos, float strength) const override {
		return GetSafeThreatAt(pos, strength);
	}
	bool Flee(int frame);  // false: nowhere better to go (already home), fight instead
	// quota.flee_reach: the escape's danger check (IsInDanger), with the discount while the group holds one. Raw
	// danger is checked first; the call that counts comes last (endangered and the path ahead are its)
	bool IsFleeDanger(int frame, float fleeShare);
	// The keep check (IsFightOn, FindTarget's current target): the left-out enemies' threat at ePos that may still be
	// left out, those that can't fire on our firing spot at the target before it dies and we turn
	float GetFleeKeepExcl(const CEnemyInfo* enemy, const springai::AIFloat3& ePos, bool isTargetPick) const;
	bool IsFleeLapse() const;  // a held discount lapsed into this danger (on, not log)
	bool IsSoftFlee() const;  // quota.flee_reach.soft_flee for this lapse
	void MoveEscape(int frame);  // a lapse's escape moves at once, along the cone's way out
	// Engaged on a target that stands still (firing spots), and it still passes FindTarget's own check at its spot:
	// the flee grace (quota.raid_flee_grace) re-spots instead of fleeing
	bool IsFightOn(int frame) const;
	bool IsFleeQueryPending() const;  // our escape path request is still in flight
	void ApplyFleePath(const CQueryPathSingle* query);

	float maxPower;
	int fleeFrame;  // keep running until this frame
	int fleePathFrame;  // last escape path request
	int fleeQueryId;  // pending escape path request (-1: none), not superseded by the 1 s refresh
	springai::AIFloat3 fleeDest;  // haven (or base) of the current escape: straight-move fallback when no path is found
	bool isFightPending;
	std::map<ICoreUnit::Id, int> heldTargets;  // targets with no safe firing spot in reach, fled from or stalled on: until
	static constexpr int HELD_SEC = 5;  // a held target is skipped this long (a stall: doubling, up to HELD_STALL_SHIFT)
	static constexpr int HELD_STALL_SHIFT = 3;
	bool isContestedRoute;  // the pending target route goes only to enemies in contested clusters
	int contestedFailFrame;  // when such a route last came back empty: all goals again for 10 s
	bool isContestedDest;  // 'position' is a contested cluster picked by FallbackRaid
	// quota.raider_spot: the scored spot FallbackRaid roams to, and the move position made from it (-RgtVector = none).
	// Re-picked once the spot is in our LOS, turns dangerous, or 'position' was changed by something else
	springai::AIFloat3 raidSpot;
	springai::AIFloat3 raidSpotPos;
	int raidSpotFailFrame;  // last frame no spot qualified: wait 5 s before scoring all spots again
	int roamPathFrame;  // when FallbackRaid last asked for a roam route
	springai::AIFloat3 targetDash = -RgtVector;  // where the last route at enemies sent the units straight (IsMoveAtOnce)
	springai::AIFloat3 roamGoal;  // ...and to where: re-planned only every 3 s while walking it safely
	std::shared_ptr<PathInfo> roamPath;  // the route to roamGoal once it arrived (kept only while the leader walks it)
	// Scouts on a raid stint (CMilitaryManager::SetScoutStint; CScoutTask: no safe route to its spot), whichever group
	// they are in now: back to a new scout task at danger (the scout's own flee, never the escape home), or once the
	// stint is over and we fight nothing (not while in a set piece). True: the last unit left, this task aborted
	bool UpdateScoutStints(int frame, bool isInDanger);
	// A scout on a stint keeps a scout's early warning (CFleeReach::IsScoutDanger) of enemies too strong for it alone:
	// its group may take them on, but not with scouts
	bool IsStintWarned(CCircuitUnit* unit, int frame) const;
	void AttackDirect(int frame);  // direct Attack, no firing spots (moving targets)
	void SendPendingFight(int frame);  // short roam path: the Fight order sent from Update() (not from the path callback)
	int engageFrame;  // the last decision that took a target
};

} // namespace circuit

#endif // SRC_CIRCUIT_TASK_FIGHTER_RAIDTASK_H_
