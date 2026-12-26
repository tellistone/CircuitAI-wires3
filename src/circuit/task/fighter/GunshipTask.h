/*
 * GunshipTask.h
 *
 *  Created on: Jan 28, 2015
 *      Author: rlcevg
 */

#ifndef SRC_CIRCUIT_TASK_FIGHTER_GUNSHIPTASK_H_
#define SRC_CIRCUIT_TASK_FIGHTER_GUNSHIPTASK_H_

#include "task/fighter/SquadTask.h"
#include "task/fighter/AttackTask.h"  // CommEnd
#include "module/AttackBalance.h"
#include "unit/CoreUnit.h"

#include <array>
#include <functional>
#include <map>

namespace circuit {

class CMilitaryManager;
enum class AttackRoute: int;  // module/MilitaryManager.h
class CAllyCover;

/*
 * Gunship group: every aircraft that would otherwise be in an attack group (CMilitaryManager::EnqueueAttackBound): main
 * role "air" (Harpy, Nimbus), and anti-heavy ones (Revenant, Krow) while no heavy is hunted. It started as a copy of
 * CAttackTask, to be tuned for gunships on its own; what never applied to a flying group was cut where it called out to
 * attack-only code:
 * - it reinforces, merges with and absorbs only gunship groups (CMilitaryManager::FindGunshipReinforceSquad), and
 *   gathers at base with aircraft only (attack_merge.base_gather true)
 * - no attack rally, ally cover, attack balance or commander attack (all already off for a flying leader)
 * - the strategic controller, the protect's ground side and cluster attacks leave aircraft out, as before
 * Others see it as an attack group (IFighterTask::ARMY_TYPES): set pieces take it, 3 s behind the ground wave
 * The rest of the code is CAttackTask's, including branches a flying group never takes (left for later trimming).
 */
class CGunshipTask: public ISquadTask {
public:
	CGunshipTask(ITaskManager* mgr, float minPower, float powerMod);
	virtual ~CGunshipTask();

	virtual bool CanAssignTo(CCircuitUnit* unit) const override;
	// CanAssignTo without the quota.attack_merge.distance limit: IsRallyCompatible, and (quota.strategy)
	// IsObjectiveCompatible unless we are the rally host
	bool IsCompatible(CCircuitUnit* unit) const;
	// Walk to this stronger group and merge into it instead of hunting targets alone (while a safe route exists)
	void SetReinforce(CGunshipTask* squad) { reinforce = squad; }
	// Speed ratio, movement type, not a worse mover
	virtual bool IsRallyCompatible(CCircuitUnit* unit) const override;
	// A guard slot may pull unit from this group (CFGuardTask::Pull): it is alone (isFromGroup, under guard.summon: or
	// the group keeps quota.attack power without it), not fighting and not the rally host. With
	// quota.attack_merge.base_gather false a new riot walks out alone, so this is how it gets pulled
	bool IsGuardPullable(const CCircuitUnit* unit, bool isFromGroup) const;
	virtual void AssignTo(CCircuitUnit* unit) override;
	virtual void RemoveAssignee(CCircuitUnit* unit) override;
	virtual void Merge(ISquadTask* task) override;

	virtual void Start(CCircuitUnit* unit) override;
	// Merging, escape and regrouping on every update; a decision (Decide) every 2 updates, or when a unit asks
	virtual void Update() override;
	// quota.attack_balance: blocked time up to now still counts
	virtual void Stop(bool done) override;

	virtual void OnUnitIdle(CCircuitUnit* unit) override;
	virtual void OnUnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker) override;
	// The cover log first: a unit that stood only by cover's licence (NoteCoverLoss)
	virtual void OnUnitDestroyed(CCircuitUnit* unit, CEnemyInfo* attacker) override;

	// Running along an escape path, or recharging low shields (quota.attack_shield_flee): neither covers allies nor
	// counts as support (protect, attack balance)
	virtual bool IsFleeing(int frame) const override { return (frame < fleeFrame) || isShieldLow; }
	// No flee and no pull-back (UpdateEscape): a fight inside the base defence radius, or cornered there
	virtual bool IsStandingGround(int frame) const override { return IsHoldingGround(frame) || isCorneredHold; }
	// The cover this group lends our other attack groups (quota.attack_ally_cover, CAllyCover): the strength it picks
	// with (GetPickStrength: lower for a few seconds after an escape) around its leader, out to its fire range past its
	// units' spread. false: none (fleeing)
	virtual bool GetCoverDisc(int frame, springai::AIFloat3& outPos, float& outRange, float& outPower) override;
	// quota.attack_balance: outnumbered where it stands (UpdateOutnumbered), so left out of other groups' ally sums
	// (CAttackBalance). Also in log-only mode, so the skip counts mean the same in both builds
	bool IsOutnumbered() const { return isOutnumbered; }

	/*
	 * Strategic controller (quota.strategy, CStrategy). Its objective for this group: while it holds one, FindTarget
	 * only looks within quota.strategy.cap of the leader (the current target to 1.25x, contact exempt), FallbackFrontPos
	 * walks there instead of merging or heading for the front, and the group joins only a group holding the same one
	 * (or the rally host); groups with none may join it. Invalid: none, today's behaviour
	 */
	void SetObjective(const springai::AIFloat3& pos) { objective = pos; }
	bool HasObjective() const;
	// Not the controller's: under the quota.attack floor (a small group reinforces an army instead), committed
	// (protect, set piece), in the attack rally, units on loan to cluster attacks, a commander attack, or flagged as
	// outnumbered by its own balance
	bool IsStrategyTaken() const;
	// Fleeing (an escape, shields low), or has a target FindTarget capped at cap would keep: engaged, in contact, or
	// within 1.25 x cap of the leader (any target with cap 0, uncapped)
	bool IsStrategyBusy(float cap, int frame);
	float GetStrategyForce(int frame) { return GetOwnForce(frame); }  // its own force, as the balance counts it
	// Its pick allowance at the leader: the threat its strategic map treats as a wall
	float GetStrategyWall(int frame) const;
	// The spot check: pos on our ground while FindTarget is restricted to it (isOwnGroundOnly), no recent empty route
	// to an objective there, the threat there within its pick allowance, and (while its balance is live) the way there
	// crosses none of its avoid zones. The objective it holds gets the current target's margins on ground and threat
	bool IsStrategySpotOk(const springai::AIFloat3& pos, int frame);

	/*
	 * Commander attack (CMilitaryManager::EnqueueCommAttack, CBuilderManager::TryCommAttack): our commander, comm,
	 * leads this group. It joins no other group and walks to none (reinforce, rally, idle_merge), commits to no
	 * protect, and isn't judged by the attack balance, the threat floor or the own-ground rule; it neither escapes nor
	 * holds (the commander has its own flee), and with no target the commander goes back to its jobs. FindTarget takes
	 * only targets that pass the commander's filter (CBuilderManager::IsCommTargetOk). The commander comes from and
	 * goes back to the builder manager's idle task, and retreats by the builder retreat. When it leaves, merged units
	 * go on as a normal attack group (CMilitaryManager::PromoteCommAttack)
	 */
	void SetComm(CCircuitUnit* unit) { comm = unit; }
	// quota.cluster: pass on this target a while, as when no unit had a safe firing spot on it (heldBans: 6, 12, 24 s):
	// an enemy our units fled from in a cluster attack
	void HoldTarget(const CEnemyInfo* enemy, int frame);
	CCircuitUnit* GetComm() const { return comm; }
	// The commander attack unit is in (it is its commander), else nullptr
	static CGunshipTask* GetCommAttackOf(CCircuitUnit* unit);
	// The commander leaves at the next update, for reason (logged; the first reason given wins)
	void EndComm(CommEnd reason) {
		if ((comm != nullptr) && (commEnd == CommEnd::NONE)) {
			commEnd = reason;
		}
	}

protected:
	// Gunship groups take no part in the attack rally (quota.attack_merge.rally): it gathers attack groups only
	CGunshipTask* GetRallyHost() const { return nullptr; }
	bool IsRallyJoiner() const { return false; }

	// The planned firing cell's side of the current target (quota.attack_static_cells), while it is still valid
	virtual bool GetFireArcBearing(float& outBearing) const override;
	// The leader: units keep their side of it on the firing-spot arc
	virtual bool GetFireFrontCentre(springai::AIFloat3& outPos) const override;
	// The planned firing cell of the current target while it is on an inner ring and valid (GetPlannedCell)
	virtual bool GetPlannedFireCell(const CEnemyInfo* enemy, springai::AIFloat3& outPos) const override;

	/*
	 * Escorts (quota.escort). Support units (role or "support" attribute) are members like any other: they walk the
	 * group's route in its formation, count in its strength and flee with it. Only Attack orders them apart:
	 * - an unarmed one (Aspis, Funnelweb) never gets an attack order; in a fight it walks to a point round the core's
	 *   centre
	 * - an armed one, while the group's core (its non-support units) holds enough of its power (isEscortMode), fires
	 *   only from its stay disc around the core's centre: the nearest threat to the core it can hit from there (its
	 *   current one kept by keep_mod), else the group's target, else it holds in the disc. Its order goes out in the
	 *   same pass as the others' (OrderOnTarget). Otherwise (a thin core, or none) it is a normal member, unless it
	 *   has no range on the group's target (quota.escort.no_hit_hold: anti-air on a ground target): an escort then too
	 */
	virtual bool IsEscortUnit(CCircuitUnit* unit) const override;
	/*
	 * Attack runs. A gunship flies to its firing spot nose first and most can only fire ahead, so a new spot each pass,
	 * as ground units get on a moving target, keeps it from firing. Once in weapon range of the target, where its local
	 * support could stand too (as FindFireSpot judges a spot), it gets one direct attack order: the engine then holds it
	 * in range and facing the target (it must be safe where the engine takes it too). That order is left alone (sent again every RUN_REFRESH: a target lost from sight
	 * ends it) until the target changes or gets RUN_KEEP x the range away, it stands in danger, stalls, or is ordered to
	 * move; then it takes a firing spot as before
	 */
	virtual bool KeepAttackRun(const std::vector<SFireClaim>& claims, size_t self, int frame, int timeout) override;
	virtual void OrderEscorts(std::vector<SFireClaim>& claims, std::vector<SOrder>& orders, int frame, bool isRepeat,
			int timeout) override;

protected:  // CClusterAttackTask builds on these
	// A target route goal: one candidate target, or one firing cell of a cell target (quota.attack_static_cells:
	// a building, or a parked mobile)
	struct STargetGoal {
		ICoreUnit::Id id;
		springai::AIFloat3 pos;  // the target's position; for a firing cell, its anchor (GetCellAnchor)
		float key;  // ranking: squared distance x near-base scale x target_dist_mod^2 (/ quota.contested.bonus^2)
		springai::AIFloat3 cell = springai::AIFloat3();  // firing cell (IsCell only)
		int sector = -1;  // >= 0: a firing cell's goal, a wedge of that sector around the target; -1: a disc around it
		int epoch = -1;  // the anchor's epoch the cell was built under (IsCell only)
		bool isInner = false;  // the cell is on an inner ring (IsCell only): routed to as a disc round it

		bool IsCell() const { return sector >= 0; }
	};
	// A firing cell of a cell target: where the group can shoot it from, under the threat allowance
	struct SFiringCell {
		springai::AIFloat3 pos;
		int sector;
		bool isInner = false;  // on an inner ring (quota.attack_static_cells.rings: the third or fourth)
	};
	// A cell target with no safe firing cell: skipped beyond LOS range until 'until' (growing while nothing changes)
	struct SCellBan {
		int until;  // frame
		int since;  // frame of the first ban in a row: the ban and its level reset 60 s after it
		float threat;  // threat at the target's spot at the last ban: a change of more than 25% resets the ban
		int level;  // 0, 1, 2: 6, 12, 24 s
		int epoch;  // the anchor's epoch: dropped when it changes (a parked mobile moved)
		// No ring point has a line of fire (CollectFiringCells): held to 'until' (no_lof_ban_sec) or an epoch change,
		// whatever the threat; a threat ban (Ban) replaces it
		bool isNoLof = false;
	};
	// A rejected side (or whole target, sector -1) of a target, skipped until 'until'
	struct SRejection {
		int until;  // frame
		int epoch;  // a side counts only under the anchor's epoch it was rejected in
	};
	// The last target or front route that was walked, so the next decision can keep it (ReuseRoute)
	struct SRoute {
		std::shared_ptr<PathInfo> path;  // nullptr: none
		springai::AIFloat3 goal;  // the target's position, or the front's first position
		ICoreUnit::Id targetId;  // -1: front route
		int frame;  // when it arrived
		int reuseFrames;  // kept for this long (longer for a static target's firing cell: buildings don't move)
		// The firing cell it leads to and its sector (IsCell only): the side we plan to fight the target from, for as
		// long as it stays our target (GetPlannedCell)
		springai::AIFloat3 cell;
		int sector;  // -1: no cell
		float goalSlack;  // the goal may move this far and the route still counts (routes to groups); else one square
		int epoch;  // the target anchor's epoch (IsCell only): the planned side holds only under it
		bool isInner = false;  // its cell is on an inner ring (GetPlannedFireCell)

		bool IsCell() const { return sector >= 0; }
	};

	CMilitaryManager* GetMilitaryMgr() const;

	/*
	 * Commander attack (comm)
	 */
	// The attack's end (EndComm, or the commander's limits: CBuilderManager::GetCommAttackEnd): the commander leaves,
	// true (the task may be aborted then)
	bool UpdateComm(int frame);
	// It left (RemoveAssignee, Stop): to the builder manager's idle task, its jump setting back, the end noted
	void HandCommBack(CCircuitUnit* unit, CommEnd reason);
	// Health retreat (or disarmed): the builder retreat, as for its jobs (CBuilderManager::IsWorkerRetreat), but not
	// out of a duel it is winning with their D-gun ready (CBuilderManager::IsCommDuelHeld)
	void OnCommDamaged(CCircuitUnit* unit);
	// FindTarget's filter for a commander attack; isCurrent: kept at the keep ratios
	bool IsCommTargetOk(CEnemyInfo* enemy, bool isCurrent);
	// A target the route rejected or couldn't reach: the commander leaves it alone for a while
	void NoteCommReject(ICoreUnit::Id id);
	// This route to enemy: its walk and the kill fit the time budget, and the commander is covered along it
	// (CBuilderManager::IsCommRouteOk; kept at 1.0x once a route to it was taken)
	bool IsCommRouteOk(CEnemyInfo* enemy, const F3Vec& path);

	/*
	 * Group strength and the threat it tolerates
	 */
	// GetSafeThreat (ISquadTask) of this group and squad together, with the group size bonus for both groups' units
	float GetJointSafeThreat(const CGunshipTask* squad) const;
	// quota.set_piece: waiting out of its target's weapons (and any outside armed enemy's), x CSetPiece::GetHoldMod
	virtual float GetEscapeSafeThreat() const override { return GetHoldSafeThreat(); }
	// Strength for picking a target and checking its approach: lower for a few seconds after an escape
	float GetPickStrength(int frame) const;
	// quota.escort.no_aa_power: an anti-air-only unit, while the group has an armed unit that isn't one (IsPowerless),
	// counts in the group's strength (GetUnitStrengths: every pick, keep, escape and firing spot) only against armed
	// fliers' threat at the leader (GetAirShare), and 0 in its power (GetGroundPower); a group of only anti-air keeps
	// its strength
	bool IsPowerless(const CCircuitDef* cdef) const;
	virtual float GetUnitPowerMod(CCircuitUnit* unit) const override;
	// Share of the powerless units' def power that counts: armed fliers' threat drawn at the leader / that power, max 1
	float GetAirShare() const;
	mutable int airShareFrame = -1;
	mutable float airShare = 0.f;
	// attackPower without the powerless units: what quota.attack (IsArmy, the floor, guard pulls) is judged by
	float GetGroundPower() const;
	// strength x quota.attack_keep_threat (not inside the base defence radius): what keeps the current target
	float GetKeepStrength(const springai::AIFloat3& targetPos, float strength) const;
	// quota.raid_attack_factor: FindTarget judges enemy raiders and scouts (IsRaidFactorTarget) outside the base
	// defence radius and our fire range (the current target: 1.25x both) with its pick and keep strength x this:
	// our units' raid_thr_mod (CCircuitDef::GetRaidThrMod)
	// weighted by their power, at most 1 (the route approach and the escape judge at full strength, so a target
	// is never picked more loosely than they would keep it). 1 when off
	float GetRaidFactor() const;
	static bool IsRaidFactorTarget(const CCircuitDef* edef);  // a raider or scout in any of its listed roles
	// What a check judges with: a strength and, for a joint check (both groups' strength: GetJointStrength), the
	// partner, whose cover is in it already (left out). From a bare float: our own strength, any multiple of
	// GetSafeThreat (pick, keep, cautious, raid factor)
	struct SStrength {
		SStrength(float value) : value(value), partner(nullptr) {}  // implicit: our own
		SStrength(float value, const CGunshipTask* partner) : value(value), partner(partner) {}
		float value;
		const CGunshipTask* partner;
	};
	SStrength GetJointStrength(const CGunshipTask* partner) const { return {GetJointSafeThreat(partner), partner}; }
	// The one threat allowance used everywhere (picking, approach line, escape, path ahead, firing spots,
	// flee destination): strength x cover(spot) x base_bonus(spot) / thr_mod.distance(spot) / scale(spot).
	// refSqDist: the near-base scale's reference (0: none); the 2-argument form uses the current fight's.
	// threat (>= 0): the threat the caller compares the result with there. Cover is at most 2x, so it is looked up
	// only where it can change that comparison (from the base allowance up to 2x it); elsewhere the result is the
	// base allowance, which compares the same. < 0: unknown, always looked up.
	// outCoverSource (the cover log): when the spot passes only with cover (threat known), set to its biggest source
	// (CAllyCover::Source) if still < 0; left alone otherwise
	float GetAllowedThreatAt(const springai::AIFloat3& pos, const SStrength& strength, float refSqDist,
			float threat = -1.f, int* outCoverSource = nullptr) const;
	virtual float GetAllowedThreatAt(const springai::AIFloat3& pos, float strength) const override;
	virtual float GetAllowedThreatFor(const springai::AIFloat3& pos, float strength, float threat) const override {
		return GetAllowedThreatAt(pos, strength, scaleRefSqDist, threat);
	}
	// Without cover: it depends only on distance from our base. Routes sample it along one ray (SetRouteAllowance)
	// and get cover from their threat layer instead (SetRouteCover); route caps (GetPathThreatCap) are the same
	float GetBaseAllowedThreatAt(const springai::AIFloat3& pos, float strength, float refSqDist) const;
	virtual float GetRadialAllowedThreatAt(const springai::AIFloat3& pos, float strength) const override {
		return GetBaseAllowedThreatAt(pos, strength, scaleRefSqDist);
	}
	/*
	 * Allied cover (quota.attack_ally_cover, CAllyCover): allies over a spot multiply our strength there, in every
	 * check above and in routes (SetRouteCover), so the pick, the approach, the escape and the routes always agree.
	 * None for a flying group
	 */
	CAllyCover* GetAllyCover() const;
	// The multiplier at p (CAllyCover::GetMod, against our safe threat, or with a partner the joint one); 1 when off or
	// flying. outSource: its biggest source (CAllyCover::Source)
	// isNoGroups: without the groups' discs (quota.set_piece: its boost has them)
	float GetCoverMod(const springai::AIFloat3& p, const CGunshipTask* partner, int* outSource = nullptr,
			bool isNoGroups = false) const;
	// The route's threat layer with cover (CAllyCover::MakeRouteLayer), weighed against our own strength as the
	// route's allowance, floor and path-ahead check are; partner (a joint route) still left out. Not on the cloak
	// route (its layer is a different scale)
	void SetRouteCover(IPathQuery* query, const CGunshipTask* partner) const;
	// IFighterTask::IsDangerAt with the near-base reference refSqDist (and a joint check's partner);
	// outCoverSource as GetAllowedThreatAt
	using IFighterTask::IsDangerAt;
	bool IsDangerAt(CCircuitUnit* unit, const springai::AIFloat3& p, const SStrength& strength, float refSqDist,
			int* outCoverSource = nullptr) const;
	/*
	 * The cover log (CAllyCover::Log). The checks that pick a target pass an outCoverSource to learn whether it passed
	 * only with cover
	 */
	// A new target: forget the last; source >= 0: it passed only with cover (counted once engaged)
	void NoteCoverPick(ICoreUnit::Id targetId, int source);
	// Engaged target (EngageInRange): a cover pick's first engage (CAllyCover::NoteEngagedPick), and on a new target
	// the multiplier at the leader and where it stood
	void NoteCoverEngage(int frame);
	// A new escape (Flee): a quick one after engaging a cover pick, or one on losing cover mid-fight
	void NoteCoverEscape(int frame);
	// A unit died (OnUnitDestroyed): did only cover keep it standing there (CAllyCover::NoteLoss)
	void NoteCoverLoss(CCircuitUnit* unit, int frame);
	// Threat at spots nearer our base than refSqDist (squared distance to base) counts less, floored by
	// quota.thr_mod.scale_min
	float GetNearBaseScaleAt(const springai::AIFloat3& pos, float refSqDist) const;
	// The current fight's near-base reference (scaleRefSqDist, anchorTargetId): kept only for a fight towards home,
	// i.e. a target nearer our base than refSqDist
	void SetScaleAnchor(const CEnemyInfo* enemy, float refSqDist);
	void ClearScaleAnchor();
	// inside the base defence radius (x scale)
	bool IsInBaseRadius(const springai::AIFloat3& pos, float scale = 1.f) const;

	/*
	 * Merging and reinforcing
	 */
	ISquadTask* GetAttackMergeTask();
	// Straight line from our leader to the host's: threat below our allowance, both groups' strength near the host
	virtual bool IsSafeMergeLine(const ISquadTask* host) const override;
	void AbsorbWeakerTasks();
	CGunshipTask* GetReinforceSquad();
	// Walk to goal (the group's leader; rally host: PickRallyGoal) by a route capped for routeStrength (joint with its
	// partner, whose cover the route then leaves out)
	void Reinforce(const int frame, bool isReuse, const springai::AIFloat3& goal, const SStrength& routeStrength);
	// quota.attack_merge.idle_merge: an army outside the rally walks to the group GetReinforceSquad picks (ranked above
	// us: CMilitaryManager::IsRankedAbove) and merges, when that group is nearer than its best target by the target
	// ranking (sqTargetKey: FindTarget's key; no target: max). Once walking, only a target ranked under
	// MERGE_BREAK_OFF_SHARE of the group's distance breaks the walk off. false: hunt, or no target and the front fallback.
	// isBackOnly (outnumbered): only to a group whose leader is nearer our base than ours
	bool SeekMerge(int frame, bool isReuse, float sqTargetKey, bool isBackOnly = false);
	// Rally: where to walk when reinforcing the host, and the strength its route is capped for (in: ours; joint with
	// the host for the spot beside it); false: nowhere to stand near its fight and we are close already
	bool PickRallyGoal(int frame, springai::AIFloat3& inOutGoal, SStrength& inOutStrength) const;
	void ApplyReinforcePath(const CQueryPathSingle* query, const springai::AIFloat3& goal, float slack);
	bool FindFightEdge(int frame, const springai::AIFloat3& hostPos, float farDist, springai::AIFloat3& outPos,
			SStrength& outStrength) const;
	// quota.protect (CProtect): committed with nothing to fight in reach, walk to the commander's fight
	void WalkToProtect(int frame, bool isReuse);
	// quota.set_piece: to its point when no capped route gets there (threat as a cost only, else straight)
	void RouteToWait(springai::AIFloat3 goal, float slack);
	// How far behind its line's front row our leader may stand (the line's depth; 0 with no line). A route's end is
	// where the front row stands, but merging is judged at the leader
	float GetLineDepth() const;
	// How far behind its line's front row our leader stands (its row's offset; 0 in the front row, or with no line).
	// A target route's end is where the front row stands, but the engage check is at the leader (EngageInRange)
	float GetLeaderLineOffset() const;
	bool IsLineAtEnd() const;  // the line is on and its front row stands at the path's end
	// Routes to a group or a fight edge: capped, reinforce costs, kept with KeepRoute for GROUP_ROUTE_REUSE_FRAMES.
	// A joint strength's partner is left out of the route's cover (SetRouteCover)
	void RunGroupRoute(int frame, const springai::AIFloat3& goal, float range, const SStrength& strength,
			std::function<void (const CQueryPathSingle*)>&& onComplete);
	bool ApplyGroupRoute(const CQueryPathSingle* query, ICoreUnit::Id routeId, const springai::AIFloat3& goal,
			float slack);

	// Engaged, or engaged within RALLY_FIGHT_MEMORY_FRAMES: as a rally host, joiners go to the fight edge
	bool IsRallyFighting(int frame) const;

	/*
	 * Escape: checked on every update. True: this update is done (running, or cornered)
	 */
	bool UpdateEscape(int frame);
	// Fighting a target inside the base defence radius: stand and fight instead of fleeing
	bool IsHoldingGround(int frame) const;
	// Engaged, and the target still passes FindTarget's own check at its spot (the keep allowance): the flee grace
	// (quota.attack_flee_grace) re-spots instead of fleeing
	bool IsFightOn(int frame) const;
	bool Flee(int frame);  // false: nowhere better to go, fight instead
	// quota.attack_shield_flee [<flee>, <resume>]: most units shielded and their average charge below <flee> of full,
	// until it is back above <resume>. Sets isShieldLow
	void UpdateShieldLow();
	// Shields low, outside the base defence radius: units under any threat hold at least quota.attack_flee_share of
	// the group's strength (IsInDanger's share, with any threat in place of the allowance)
	bool IsShieldDanger(int frame) const;
	// Nearest stronger attack group we can stand beside, else the nearest safe defence point of a cluster we hold,
	// else the closest haven, else base
	springai::AIFloat3 FindFleeDest(int frame) const;
	void ApplyFleePath(const CQueryPathSingle* query);
	bool IsFleeQueryPending() const;
	// In danger but not fleeing (hold-ground): move to the quietest spot nearby by the
	// least-threat route; already there: attack the nearest enemy we can hit. Re-checked every second.
	void Cornered(int frame);
	void ApplyCorneredPath(const CQueryPathSingle* query);
	// Nearest enemy within radius that our leader can hit (category, air)
	CEnemyInfo* FindNearestHittable(int frame, float radius) const;
	// Line formation: also while the escape runs (the flee and the cornered move keep state ROAM and walk as a line)
	virtual bool IsFormationAllowed(int frame) const override { return true; }
	virtual bool IsFormationFlee(int frame) const override;
	virtual float GetFormationRange() const override { return fireRangeLand; }

	/*
	 * Force balance (quota.attack_balance, CAttackBalance): the enemy forces that could join a fight soon against ours.
	 * Not for a flying group (its threat layer is anti-air) or a cloaked one (it can strike first unseen). Log-only
	 * (log_only): every check, flag and zone runs and is logged, but nothing is skipped and no move changes
	 */
	CAttackBalance* GetBalance() const;
	bool IsBalanceOn() const;
	bool IsBalanceLive() const;  // on and not log-only
	bool IsFlagged() const { return isOutnumbered && IsBalanceLive(); }  // the flag changes what we do
	bool IsInBaseCore(const springai::AIFloat3& pos) const;  // half the base defence radius: never judged
	// The force at F: CAttackBalance::GetForceAt, and our own units (GetOwnForce)
	void GetForceAt(const springai::AIFloat3& F, CAttackBalance::SForce& outForce);
	// Our units' power, each weighted by how soon it reaches the leader (the group arrives together; stragglers count
	// by when they catch up), x powerMod. Once per frame
	float GetOwnForce(int frame);
	// F for a target: min(our fire range, its distance to the leader) from its range spot toward the leader
	springai::AIFloat3 GetFirePos(const springai::AIFloat3& rangePos, int frame) const;
	// The own-spot check, at the leader (Decide, after the reinforce branch). Roaming: the flag goes on at the keep
	// line, with an avoid zone at the leader. Flagged: it comes off at the pick line. Engaged: only that clear test.
	// Any exemption clears it: the leader or the current target inside the base core, or a walk to a host
	void UpdateOutnumbered(int frame);
	// force: the own spot's, logged (nullptr: an exemption)
	void SetOutnumbered(bool value, int frame, const char* reason, const CAttackBalance::SForce* force = nullptr);
	// A candidate out of contact and the base core (FindTarget's goal loop): skipped while an avoid zone holds across
	// the line from the leader to F, or when the force at F fails its line: the keep line for the target we hold
	// (isHeld; dropped there: an avoid zone at F), else the pick line. isFirst: it would be the pick (the skip line).
	// ioChecks: this decision's checks; past MAX_BALANCE_CHECKS the rest are skipped unchecked
	bool IsBalanceSkip(const CEnemyInfo* enemy, const springai::AIFloat3& F, bool isHeld, bool isFirst, int& ioChecks,
			int frame);
	// Avoid zones: spots where we were outnumbered, so the group doesn't walk the same way into the same army again
	// (the flag going on: the leader; the target we held dropped at the keep line: its F). Up to two; a third replaces
	// the older
	void SetAvoidZone(const springai::AIFloat3& spot, int frame, const char* reason);
	// A zone holds across the line from the leader to F (passes within AVOID_ZONE_RADIUS of its spot; from inside
	// that radius, heads toward the spot): its spot fails the pick line, measured as the own-spot check would with our
	// group standing there. Tested at most once per zone per decision (targets and the front walk); a zone that
	// passes is lifted
	bool IsInAvoidZone(const springai::AIFloat3& F, int frame);
	// The skip line (BALANCE): at most once per group every BALANCE_LOG_FRAMES. enemy nullptr: the own spot;
	// isHeld: the target we hold
	void LogBalanceSkip(const char* line, const CEnemyInfo* enemy, bool isHeld, const springai::AIFloat3& F,
			const CAttackBalance::SForce& force, const char* fallback, int frame);
	// The outcome log: on a move to ENGAGE on a new target, a fight opens (CAttackBalance::OpenFight) with its E/A at
	// F; one at a time. Flee marks it
	void NoteBalanceEngage(int frame);
	// Blocked time: from this decision to the next (outnumbered, or every candidate skipped by the balance)
	void NoteBlocked(int frame) { blockSince = (blockSince < 0) ? frame : blockSince; }

	/*
	 * Targets and routes
	 */
	// One decision: reinforce a stronger group, or pick a target and engage it or route to it, else go to the
	// front. isReuse: a normal decision no unit asked to re-plan, which may keep a fresh route to the same goal
	void Decide(int frame, bool isReuse);
	// Picks the target and fills routeGoals (and screenedGoals). true: the pick is within range (IsInLeaderRange) or
	// in contact, so EngageInRange engages it
	bool FindTarget();
	// FindTarget, then engage the target if it is already within range (or walk in to it in line); true: engaged or
	// walking in. isWalking: only the in-range result matters, so no FindTarget when no enemy is near
	bool EngageInRange(int frame, bool isWalking);
	void StartFight(int frame);  // ENGAGE the current target now: its logs and orders
	// A pick in range but not in contact, while roaming: the line walks straight in to it (APPROACH_STAND x our fire
	// range short, or outside its own reach), and the fight starts at contact. False: engage at once as before
	bool ApproachInLine(int frame);
	// Walking the path ApproachInLine sent, until the fight starts (StartFight) or a decision finds nothing to engage
	// (EngageInRange). Its target may have died since (until the next update): callers that need it test it
	bool IsApproaching() const;
	// Its range spot (GetRangePos) within highestRange of the leader, and seen from there (IsSeenByUnits). Not only
	// from the leader: in line it stands its row's offset behind the front row, which stands where the route ended.
	// isCurrent: our current target, which needs no line of fire while engaged or walking in (IsSeenByUnits)
	bool IsInLeaderRange(const CEnemyInfo* enemy, const springai::AIFloat3& rangePos, bool isCurrent, int frame);
	// Lines of fire (pick, firing spots): aimed from cell_aim_height or half the leader's height above our units at
	// half the enemy's height (8-32 elmos) above it. None for flying or underwater enemies, or a flying group
	virtual bool GetSightLifts(const CEnemyInfo* enemy, float& outAimLift, float& outTargetLift) const override;
public:
	// The same for a group of cdef (CAntiHeavyTask)
	static bool GetSightLiftsFor(CMilitaryManager* militaryMgr, CCircuitDef* cdef, const CEnemyInfo* enemy,
			float& outAimLift, float& outTargetLift);
protected:  // CClusterAttackTask builds on these
	float GetGroundFireRange() const { return std::max(fireRangeLand, fireRangeWater); }
	/*
	 * Contact: an enemy we are already fighting. Within its contact reach (GetContactReach) of one of our units that
	 * isn't a straggler (within GetGroupRadius of the leader), with a line of fire from one of them (IsSeenByUnits).
	 * In FindTarget:
	 *   always:        engaged at once (no route); a rejected route doesn't matter; exempt from the raid factor and the
	 *                  own-ground rule
	 *   while engaged: the fight we accepted: judged at the keep allowance, not dropped as a runner, ranked ahead of
	 *                  every enemy not in contact (ranked so while walking in too: ApproachInLine)
	 */
	// Our fire range, or the enemy's own range if longer (a mobile that can hit the ground: IsGroundDangerDef), capped
	// at GetContactCap; + 64 elmos. Buildings and unknown types: our fire range + 64
	float GetContactReach(const CEnemyInfo* enemy) const;
	// highestRange + our firing-spot distance: never below our fire range (highestRange includes the median's own)
	float GetContactCap() const;
	// isCurrent: our current target, kept in contact out to TARGET_KEEP x its reach, and while engaged or walking in
	// with no line of fire (IsSeenByUnits). outSqDist: squared distance from our nearest unit
	bool IsInContact(const CEnemyInfo* enemy, bool isCurrent, int frame, float* outSqDist = nullptr);
	// Farthest an enemy in contact can be from the leader (the units' spread + the longest reach, kept)
	float GetContactBound(int frame);
	// One of the units contact counts (UpdateContactUnits) within range of the enemy at pos, with a line of fire to
	// it (GetSightLifts) by the route's test (CTerrainManager::IsLineClear, not exact: arriving where a route ended
	// keeps it seen, and so does a unit at its firing spot, whose test is stricter). Tried until one sees it; a unit
	// whose weapon arcs over terrain (IsHighTrajectory) always does. isCurrent: our current target needs none while
	// engaged: a line of fire starts a fight, the firing spots keep it (a target behind a crest: new spots around it;
	// none in sight: every unit holds and IsAllHolding passes on it), so the line isn't formed again at every crest.
	// Nor while walking in to it (ApproachInLine): a dip on the way doesn't drop it for a route; the walk ends at
	// contact (which needs a line of fire) or where the front row stands, and the firing spots take over there
	// outSqDist: our nearest unit's squared distance
	bool IsSeenByUnits(const CEnemyInfo* enemy, const springai::AIFloat3& pos, float range, bool isCurrent, int frame,
			float* outSqDist = nullptr);
	void UpdateContactUnits(int frame);  // contactUnits and contactSpread, once per frame

	/*
	 * Firing cells (quota.attack_static_cells; GunshipCells.cpp): where the group shoots a building or a parked
	 * mobile from, beyond range. Every piece of cell state (goals, planned side, rejected sides, bans) records the
	 * anchor epoch it was built under and holds only while the target keeps that anchor (IsSameAnchor)
	 */
	// Where a target's cells are built around, and that spot's epoch. A building: its position, epoch 0. A parked
	// mobile (parked_sec; no faster than 1.25 x our slowest unit, not a nanoframe): the spot it stood still on in
	// LOS, and the frame it settled there. false: no cells (cells off, any other target, unknown type)
	bool GetCellAnchor(const CEnemyInfo* enemy, int frame, springai::AIFloat3& outPos, int& outEpoch) const;
	bool IsSameAnchor(const CEnemyInfo* enemy, int epoch, int frame) const;
	// Where range to a target is measured from: a radar-only parked mobile's anchor (its radar position wobbles by
	// the engine's radar error), else its position
	springai::AIFloat3 GetRangePos(const CEnemyInfo* enemy, int frame) const;
	// siege_bonus applies: a slow mobile type that outranges us on the ground, in view or just out of it
	bool IsSiegeTarget(const CEnemyInfo* enemy, int frame) const;
	// The target's cells around anchor, at most one per sector, judged with the pick's power and near-base
	// reference; nearOnly: the sectors facing us only (parked mobiles). false: every reachable point is above the
	// allowance (ban it). Else outCells; empty: route to it as a disc (undefended, melee group, nothing reachable,
	// or no line of sight). outIsNoLof: empty because no reachable point under the allowance had a line of fire
	bool FillFiringCells(const CEnemyInfo* enemy, const springai::AIFloat3& anchor, float power, float ref,
			bool nearOnly, std::vector<SFiringCell>& outCells, bool& outIsNoLof) const;
	// The route goals of a cell target beyond range: FillFiringCells minus its rejected sides, with the planned
	// cell (GetPlannedCell) in place of its sector's. false: skip the target (banned now, or every side
	// rejected). Else outCells; empty: route to it as a disc
	bool CollectFiringCells(const CEnemyInfo* enemy, const springai::AIFloat3& anchor, int epoch, float power,
			float ref, const springai::AIFloat3* planned, int frame, std::vector<SFiringCell>& outCells);
	// The cell the last accepted route to this target led to (lastRoute), while the target keeps that route's
	// anchor, its side isn't rejected and it is below the allowance for strength (the caller's: the keep allowance)
	bool GetPlannedCell(ICoreUnit::Id targetId, float strength, float refSqDist, springai::AIFloat3& outCell) const;
	// A line of fire from aimHeight above the ground at p to the target's lift above anchor (FillFiringCells): the
	// fine test with quota.fight_stall.fine_lof and a direct-fire leader, else true (the route's hit test decides)
	bool IsCellLineClear(const CEnemyInfo* enemy, const springai::AIFloat3& p, const springai::AIFloat3& anchor) const;
	using Bans = std::map<ICoreUnit::Id, SCellBan>;
	static bool IsBanned(const Bans& bans, ICoreUnit::Id id, int frame);
	// Ban for 6 s, longer (12, 24 s) when banned again with nothing changed. epoch < 0: not tied to an anchor
	void Ban(Bans& bans, const CEnemyInfo* enemy, int epoch, int frame);
	// Drops bans whose target died or lost its anchor (cell bans), whose threat changed by more than 25%, or that
	// started over 60 s ago; no line of fire bans (SCellBan::isNoLof) only on death, an anchor change or 'until'
	void UpdateCellBans(int frame);

	bool IsOnEnemyGround() const;  // influence at the leader < 0
	// One capped route to all candidate targets
	void RequestTargetPath(const std::vector<STargetGoal>& goals);
	void ApplyTargetPath(const CQueryPathMulti* query, const std::vector<STargetGoal>& goals);
	// The goal a route ended at (a copy; false: none alive): a firing cell whose wedge holds the end (its cell nearest
	// the end), else the first disc in range of the end, else (moved, corrected) the goal it ends nearest to, as a
	// disc (sector -1): only a route that ends in the wedge is a cell route
	bool FindReachedGoal(const CQueryPathMulti* query, const std::vector<STargetGoal>& goals,
			STargetGoal& outGoal) const;
	// Unsafe approach to g: drop its firing cell's side for REJECTED_TARGET_FRAMES, or the whole target when it is
	// a disc or the target has no other screened side left
	void RejectGoal(const STargetGoal& g, int frame);
	// sector -1: the whole target; a side (sector >= 0) only if it was rejected under this anchor epoch
	bool IsRejected(ICoreUnit::Id id, int sector, int epoch, int frame) const;
	// The ground we'd fight the target from, along this route: the line from the target to the route's end (or, for
	// a firing cell, from the route's end to the cell), and the route's last stretch as long as our range; every spot
	// below the allowance for 'strength'
	// outCoverSource as GetAllowedThreatAt
	bool IsApproachSafe(const F3Vec& path, const springai::AIFloat3& targetPos, float strength, float refSqDist,
			const springai::AIFloat3* cell = nullptr, int* outCoverSource = nullptr) const;
	// No target: an army walks to merge (SeekMerge); else route to the front line, or hold nearby
	// when past it on enemy-held ground (or no front / no safe route). isReuse: a normal decision no unit asked to
	// re-plan, which may keep a fresh route to the same front.
	// Outnumbered (IsFlagged), never toward the enemy: merge only with a group nearer our base, else the front if it is
	// nearer our base than the leader, else hold
	void FallbackFrontPos(bool isReuse = false);
	// A capped route to the nearest of goals (kept as routeId), threat as a price; hold where there is none. slack: the
	// goal may drift this far while the route is kept (GROUP_ROUTE_REUSE_FRAMES); 0: one square, ROUTE_REUSE_FRAMES
	void WalkToFront(const F3Vec& goals, ICoreUnit::Id routeId, bool isReuse, float slack = 0.f);
	void ApplyFrontPos(const CQueryPathMulti* query, const springai::AIFloat3& goal, ICoreUnit::Id routeId,
			float slack);
	// quota.strategy: to the objective (WalkToFront), standing there once within 512 elmos
	void WalkToObjective(bool isReuse);
	// unit's attack group may join ours: it holds no objective (it takes ours), or the same one
	bool IsObjectiveCompatible(CCircuitUnit* unit) const;
	// Threat cap for capped routes (target, front, reinforce): never above what the escape tolerates
	float GetPathThreatCap(const springai::AIFloat3& startPos, const F3Vec& goals) const;
	float GetPathThreatCap(const springai::AIFloat3& startPos, const F3Vec& goals, float strength) const;
	// Threat cost of a route: allied cover (SetRouteCover; partner: a joint route's), quota.attack_path_dynamic_cost,
	// and on capped routes quota.attack_path_ignore_threat
	void SetRouteThreat(IPathQuery* query, AttackRoute route, const CGunshipTask* partner = nullptr) const;
	void RunRoute(const std::shared_ptr<IPathQuery>& query, std::function<void (const IPathQuery*)>&& onComplete);
	void KeepRoute(ICoreUnit::Id targetId, const springai::AIFloat3& goal, const springai::AIFloat3* cell = nullptr,
			int sector = -1, int epoch = -1);
	// Still walking the last route to this same goal (moved less than one square, or goalSlack), planned under its
	// reuseFrames ago, with no unit in danger, nothing unsafe just ahead and (target) a safe approach still: keep it
	// (pPath) instead of planning it again
	bool ReuseRoute(ICoreUnit::Id targetId, const springai::AIFloat3& goal, int frame);

	/*
	 * Moving and holding
	 */
	// highestRange = max over all units of (weapon range, sight radius), rebuilt the same way on join, leave, merge;
	// also the group fire ranges (fireRangeLand, fireRangeWater)
	void UpdateHighestRange();
	float GetGroupRadius() const;  // quota.attack_group_radius
	// Straggler: farther from the leader than GetGroupRadius and the target out of its weapon range.
	// Gets no firing-spot order (keeps travelling)
	virtual bool IsOutOfReach(CCircuitUnit* unit, int frame) const override;
	// Attack (firing spots), and walk stragglers (IsOutOfReach) to the leader if they have no path
	void Engage(int frame);
	// quota.fight_stall: the group stalled on its target (IFighterTask::UpdateStalls). A cell target in view (a building
	// or a parked mobile): the side the leader stands on is out STALL_REJECT_FRAMES, doubling for each stall on it in a
	// row (CountStall; the planned side too), and the target is unseen till a unit hits it (IsStallUnseen); else a held
	// ban (a pass)
	void RespondToStall(int frame);
	// While the side is out after a stall on target id and no unit hit it since: not in contact or in range
	bool IsStallUnseen(ICoreUnit::Id id, int frame) const;
	// Nothing to go to: hold at the quietest reachable spot within 2x our range (never head home), avoiding the spot
	// we were last hit at while holding; isHolding, retry next decision. Stay (in line where we can) unless a spot has
	// at most HOLD_SWITCH_SHARE of the threat here, then go there: within 256 elmos straight (in line: a facing block
	// slides there, else the line walks), else along a planned path; kept until another spot is that much quieter
	// than it. isWalk false: a straight move at once (stepping out of an attacker's range)
	void HoldPosition(bool isWalk = true);
	void ApplyHoldPath(const CQueryPathSingle* query);
	// Quietest reachable spot within 2x our range (24 samples + where we stand), avoiding the last hit area;
	// returns the threat there. outHereThreat: where we stand (max inside the last hit area)
	float FindQuietSpot(const springai::AIFloat3& pos, springai::AIFloat3& outPos, float* outHereThreat = nullptr);
	void Regroup(int frame);  // the regroup's move (state REGROUP): in line where it can
	// Formation on and enough units that take a slot: a regroup, a hold or a wait may stand in line
	bool IsStandAllowed(int frame) const;
	// The unit walks path, or stands at its end (not waiting): it has had it
	static bool IsOnPath(CCircuitUnit* unit, const std::shared_ptr<PathInfo>& path);
	bool IsHoldKept() const;  // the leader walks holdPath (in line: stands on it), its travel not finished
	// The path to every unit not in danger (and with isKept, not on it already), activated
	void SendStandPath(const std::shared_ptr<PathInfo>& path, bool isKept);
	// Stand in line where we are (holding, waiting): holdPath and holdPos; false: no line (IsStandAllowed), move as
	// before
	bool StandInLine(int frame);
	// A hold's walk in line to pos, a straight one (holdPath and holdPos); false: no line, move as before
	bool WalkLineTo(const springai::AIFloat3& pos, int frame);
	// The short path the line stands on: where it stands while on, else its front row at pos facing the nearest
	// strong enemy group (away from our base if none)
	std::shared_ptr<PathInfo> MakeStandPath(const springai::AIFloat3& pos) const;
	// Units more than 600 from pos walk there, the rest stand; sets isHolding
	void GatherAt(const springai::AIFloat3& pos);
	// The leader to pos, every other unit by the same move (keeping its offset, up to 300 elmos): the group's shape kept
	void MoveGroupTo(const springai::AIFloat3& pos);
	void MoveUnitTo(CCircuitUnit* unit, const springai::AIFloat3& pos, int frame);

	/*
	 * Escorts (quota.escort, see IsEscortUnit)
	 */
	// Every update: escort mode on at core_share_on of the group's power held by its core, off below core_share_off,
	// each change held mode_hold_sec; no core: off at once
	void UpdateEscortMode(int frame);
	// The centre of the core units that aren't stragglers (within GetGroupRadius of the leader); the leader with none
	// (outPositions: those units' positions)
	springai::AIFloat3 GetCoreCentre(int frame, std::vector<springai::AIFloat3>* outPositions = nullptr) const;
	// An armed escort's stay disc: stay_radius, grown by its range past the group's fire range (at most offset_cap)
	float GetStayRadius(const CCircuitDef* cdef) const;
	// Share of an armed escort's power the target pick counts: how much of the group's fire range it reaches from its
	// disc (1 for every other unit), so the group doesn't pick fights its core would fight alone
	float GetEscortReach(const CCircuitDef* cdef) const;
	// The group's units are all unarmed support units (its last armed one left): they go back to finding a group
	// (CSupportTask), or they'd walk to the front alone
	bool ReleaseUnarmed();
	bool isEscortMode;
	int escortModeFrame;  // the other mode has been called for since this frame (-1: no change pending; -2: never set)

	float minPower;
	bool IsArmy() const { return GetGroundPower() >= minPower; }  // at or above quota.attack
	// quota.attack as a floor: past it the group may walk to targets anywhere, under it only on our ground.
	// Set at quota.attack, cleared below quota.attack x quota.attack_floor_hold (UpdatePastFloor)
	bool isPastFloor;
	bool isOwnGroundOnly;  // the last FindTarget only walked to targets on our ground (a floor or the early timer)
	void UpdatePastFloor();

	// Reinforcing
	CGunshipTask* reinforce;  // stronger group to join; validated through CMilitaryManager::GetTasks before use
	int reinforceFails;  // consecutive reinforce paths that came back empty
	int reinforceRetryFrame;  // after giving up, don't look for a group to reinforce before this frame
	bool isDecisionReuse;  // the last decision's isReuse, for the fallbacks of its target route
	int rallyRouteFrame;  // rally: no route or spot near the host, act as a normal group until this frame
	int rallyEdgeFailFrame;  // rally: last time FindFightEdge found nowhere to stand near the host's fight

	// Rally host (quota.attack_merge.rally)
	int engageFrame;  // last Engage (IsRallyFighting)

	// Escape
	int fleeFrame;  // keep running until this frame (IsFleeing)
	int fleePathFrame;  // last escape path request
	int fleeQueryId;  // id of the escape path query still in flight, -1 = none
	springai::AIFloat3 fleeDest;  // where the current escape runs to (straight-move fallback when no path)
	bool isAtFleeDest;  // flee gave up: already within FLEE_ARRIVE_DIST of where it would run to
	ICoreUnit::Id fleeTargetId;  // target dropped by the last escape: still counts as current at the next pick (-1: none)
	bool isReplanForced;  // a forced re-plan (unsafe path ahead) was used since the last normal decision
	int corneredFrame;  // last cornered check
	springai::AIFloat3 corneredPos;  // spot we're moving to while cornered (-RgtVector: none)
	bool isCorneredHold;  // cornered while holding ground: keep holding (no flee) until the danger ends
	bool isShieldLow;  // quota.attack_shield_flee: any threat is danger, no new targets, recharge (UpdateShieldLow)

	// Targets and routes
	std::vector<STargetGoal> routeGoals;  // FindTarget: goals of the next target route, nearest first (max 16)
	std::vector<STargetGoal> screenedGoals;  // FindTarget: all screened targets before stickiness trims them (retry goals)
	// (target, sector; -1: the whole target) dropped for an unsafe route approach -> skip until frame
	std::map<std::pair<ICoreUnit::Id, int>, SRejection> rejectedUntil;
	Bans cellBans;  // cell targets with no safe firing cell or no line of fire (beyond LOS range only)
	Bans heldBans;  // targets the whole group held off from (IsAllHolding: no safe firing spot), in range or not
	// Power-weighted median of the weapon ranges of the units that can hit land / under-water targets, escorts left out
	float fireRangeLand;
	float fireRangeWater;
	int targetRouteTries;  // routes so far in this target decision (MAX_TARGET_ROUTES)
	float scaleRefSqDist;  // leader-to-base distance^2 when the current target was first picked: reference of the near-base scale
	ICoreUnit::Id anchorTargetId;  // target that scaleRefSqDist belongs to (-1: none)
	float pickSqDist;  // leader-to-base distance^2 at the last FindTarget (0: on enemy-held ground)
	float targetSqKey;  // the last FindTarget's pick: its ranking key (squared distance, scaled), for SeekMerge
	// The cover log: the last new pick that passed only with cover, and the fight engaged (NoteCoverPick, ...Engage)
	struct SCoverLog {
		ICoreUnit::Id pickId = -1;  // -1: none
		int pickSource = 0;  // CAllyCover::Source
		int pickEngageFrame = -1;  // when the group first engaged the pick (-1: not yet)
		ICoreUnit::Id engageId = -1;  // the target engaged, the multiplier at the leader then and where it stood
		float engageMod = 1.f;
		springai::AIFloat3 engagePos;
	} coverLog;
	// Contact (UpdateContactUnits): our units within GetGroupRadius of the leader (where they stand, and whether
	// their weapon arcs over terrain), their farthest distance from it, and the frame they were read at
	struct SContactUnit {
		springai::AIFloat3 pos;
		bool isHighTrajectory;
	};
	std::vector<SContactUnit> contactUnits;
	float contactSpread;
	int contactFrame;
	SRoute lastRoute;  // dropped when a unit joins or leaves: a fresh route re-sends the path at the group's new speed

	springai::AIFloat3 objective;  // quota.strategy (SetObjective); invalid: none
	springai::AIFloat3 objectiveRouteFail;  // the objective our last route to came back empty, until objectiveRouteFrame
	int objectiveRouteFrame;

	// Force balance (quota.attack_balance)
	bool isOutnumbered;  // UpdateOutnumbered
	CAttackBalance::SForce spotForce;  // at the leader, at the last own-spot check
	struct SAvoidZone {
		springai::AIFloat3 spot;
		int setFrame = -1;  // -1: none
		int testFrame = -1;  // the decision it was last tested in (a zone that passes is lifted: active = holding)
	};
	std::array<SAvoidZone, 2> avoidZones;
	float ownForce;  // GetOwnForce, for ownForceFrame
	int ownForceFrame;
	int balanceLogFrame;  // last skip line
	int blockSince;  // blocked from this frame on (NoteBlocked), counted at the next decision; -1: not blocked
	ICoreUnit::Id balanceTargetId;  // the last target engaged (NoteBalanceEngage)
	int balanceFightId;  // its fight (CAttackBalance::OpenFight); -1: none

	// Holding
	bool isHolding;  // HoldPosition is in effect (until the next decision or escape)
	springai::AIFloat3 holdPos;  // the spot holdPath walks the group to, or stands at (-RgtVector: none)
	std::shared_ptr<PathInfo> holdPath;  // the path a hold or a wait walks or stands on (set with holdPos)
	std::shared_ptr<PathInfo> regroupPath;  // the short path a regroup in line stands on (Regroup)
	std::shared_ptr<PathInfo> approachPath;  // the straight walk in line to a target in range (ApproachInLine)
	int regroupFrame = -1;  // groupFrame of the regroup that made it
	int stepFrame;  // last step back after being hit while holding
	springai::AIFloat3 hitPos;  // where we were hit while holding (avoided by HoldPosition for 30 s)
	float hitRadius;
	int hitFrame;

	// Commander attack
	// SetComm; nullptr: a normal attack group. Not nullptr: no threat cap (GetBaseAllowedThreatAt, GetPathThreatCap),
	// the commander's cover test judges every target and route instead (CBuilderManager::IsCommTargetOk, IsCommRouteOk)
	CCircuitUnit* comm = nullptr;
	CommEnd commEnd = CommEnd::NONE;  // EndComm
	bool isCommKeepFail = false;  // the last pick dropped the current target at the keep ratios
	ICoreUnit::Id commRouteId = -1;  // the target whose route the commander took (its routes are kept at 1.0x)

	struct SAttackRun {
		ICoreUnit::Id targetId;
		int frame;  // of the last attack order
		int moveOrders;  // CCircuitUnit::GetMoveOrders at that order
	};
	std::map<CCircuitUnit*, SAttackRun> attackRuns;  // KeepAttackRun (pointers only compared)
};

} // namespace circuit

#endif // SRC_CIRCUIT_TASK_FIGHTER_GUNSHIPTASK_H_
