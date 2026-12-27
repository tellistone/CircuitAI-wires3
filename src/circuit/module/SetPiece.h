/*
 * SetPiece.h
 *
 *  Created on: Nov 28, 2026
 *      Author: Claude
 */

#ifndef SRC_CIRCUIT_MODULE_SETPIECE_H_
#define SRC_CIRCUIT_MODULE_SETPIECE_H_

#include "module/ArrivalMap.h"
#include "terrain/path/TravelMap.h"
#include "unit/CoreUnit.h"
#include "util/Defines.h"

#include "AIFloat3.h"

#include <array>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace circuit {

class CCircuitAI;
class CCircuitUnit;
class CEnemyInfo;
class CScoutTask;
class CThreatMap;
class IFighterTask;
class ISquadTask;
class IUnitTask;

/*
 * Set piece attack (quota.set_piece): one planned attack, by our groups in reach landing together, on an enemy force
 * that no group would take alone, on our ground or (at a higher start ratio) anywhere else. Updated once a second,
 * after the protect. It never orders units: it latches groups, and their tasks ask it what to do (Has, GetWait,
 * IsSteppingBack, IsHeldFire, GetGoal, IsTargetMember, GetBoost, GetHoldMod). One at a time.
 * 1. Scan, while none runs: armed mobile ground enemies seen in the last 10 s and finished turrets. A target is home
 *    when its centre is in a choke-map region we held in the last held_sec (settled ours, or contested with our
 *    buildings in it), else away (neutral, enemy or contested ground; the choke map must be ready). Two passes, so the
 *    enemy's base can't crowd a raid on ours out: the enemies on our ground, then the rest within reach + 800 elmos
 *    of a group of ours. Each: blobs (CEnemyManager::MakeBlobs, at most 8) within 800 elmos of each other are one
 *    target. Home targets come first, the most dangerous (T) first; then away ones (none while quota.raid_defence is
 *    on: our raiders defend, and a rush on our ground comes first), the most valuable first (GetValue: the metal cost
 *    of the unarmed finished buildings and the raid targets but commanders within 800 elmos of its centre: constructors
 *    and mobiles with the raid_target attribute), the most dangerous first among equals.
 *    With quota.attack_window on, arrival breaks the tie between targets worth as much (GetWindow): what one is worth
 *    (T at home, the value away) counts for less, up to 1 / (1 + weight), as the time from the wave's arrival till
 *    enemies that match it are there falls short of full_sec. None is dropped for it.
 *    Skipped: one sharing half its threat with a target on cooldown, or half its members in a raid
 *    quota.raid_defence tracks (not a rush, see 2), or one a group would take alone (its allowance, ally cover
 *    included) that is on it or has no pick yet (one busy elsewhere joins instead), or one that any group of ours is
 *    in contact with already (fighting a member, or a core member's weapons reach its front + 100): a plan would pull
 *    groups out of a fight that is on. A commander or scout in contact neither stops it nor joins. T: its threat with
 *    the count bonus, plus the armed enemies outside it (mobiles and turrets) whose weapons reach into R of its edge,
 *    where our groups judge with the wave's strength (step 4): an army parked just off our ground, the turrets
 *    covering the fight. T under min_threat (a number, or a curve by game second: GetMinThreat): no set piece. Value
 *    only orders: unarmed buildings alone make no target.
 *    Raid only (every group a ground raid group or a scout: IsRaid; an attack group, gunships, an anti-heavy squad or
 *    a commander make it mixed): it is judged as raid groups see enemies. T on the raid view (each member's and
 *    outside enemy's threat x its raid_thr_mod, the count bonus with its raid count weights: SShape::GetDanger), and
 *    no target with a mobile riot among its members (the riot role among its roles; a riot turret counts in T in
 *    full). Each strength test judges the groups it is given on their own view (IsStrongEnough). A mixed pool short on
 *    the plain view is tried again with its raid groups and scouts alone. A raid-only wave takes raid joins only (and
 *    a rush's own answer, see 2; its view stays); a mixed one whose other groups are let go or lost turns raid only,
 *    and stays so (isRaidOnly).
 *    Its core: the shortest-ranged members holding 75% of its threat, every turret among them. A mobile member that
 *    outranges the core (a lone artillery unit in a raider blob) is an outlier: in T and R, but it makes no contact
 *    (the start's veto, the timing, the gate, early contact, the step back's clearance), so the wave lands together
 *    where the fight is rather than at the outlier's range, and each group then reaches its own range at once. In a run
 *    the core's range is kept while the members within it hold 60% to 75% of the threat, so one member out of sight, or
 *    a passer-by, doesn't flip an outlier into the core (every group in its reach in early contact at once) and back.
 * 2. Groups: attack and raid groups that can reach it (gunships if they hit ground), anti-heavy squads, our
 *    commanders on our ground only (the commander attack's gates, CBuilderManager::IsSetPieceFree), and (scouts) our
 *    armed ground scouts that aren't fleeing (CScoutTask::GetSetPieceUnit), each a raid group of its own once
 *    committed: a raid stint, held until the set piece lets it go, so it still counts as a scout and goes back to
 *    scouting after. Each needs its leader within reach elmos of the target's edge (commanders comm_reach), to be
 *    calm (no fight, or one with the target), not protecting or a rally's host, to hit half of T, and to get to
 *    contact within gather_sec. P: their strength with one count bonus for all their units (anti-heavy squads add
 *    none). A set piece needs one group at least: scouts and commanders alone start none.
 *    A rush (IsRush, quota.raid_defence on): a home target with an enemy commander or mobile riot among its members.
 *    Raid defence leaves it to the set piece, which answers it with our commanders and riots: our commanders (one the
 *    raid defence has called too, and one on an urgent job) and our solo hunters (quota.solo_hunt, the defence's
 *    anchors; each a one-unit attack group once committed, which hunts alone again after: UpdateSoloHunt) join it,
 *    taken first (a raid-only wave takes them late too). A solo hunter in contact neither stops it nor joins, as a
 *    commander; it adds to the scan's cheap bound for a rush only.
 *    Artillery (arty): against a target with a turret or a shielded unit among its members (an unarmed shield such as
 *    an Aspis is one: IsShieldMember), our artillery, anti-heavy too, that isn't fleeing, in reach, hitting half of T,
 *    in range within gather_sec and with a firing spot on the members by its own rules (HasSetPieceSpot) joins, at the
 *    start and each second after while the target has them (JoinArty). It adds nothing to P (nor to the end test or a
 *    group's boost). It keeps the artillery block's rules (cover, no threat, the flee line, the route cap) and shells
 *    only the members, turrets and shielded ones first: turrets at any time (they can't dodge, nor answer from beyond
 *    their range), mobile ones from the go once seen in the last 3 s, with ZK's set-target, not an attack order. It
 *    holds at a firing spot in range of the members of the highest rank present (turrets, and from the go shielded
 *    units, while any are left), else walks to the nearest one; a search that found nothing isn't made again for 6 s.
 *    With none, or no route to one, it leaves for the rest of the run (LeaveArty) and does its own work again
 *    (CArtilleryTask::Execute).
 *    Start: P > ratio x T, and the strongest group's allowance at P / ratio passes the centre; ratio: start_ratio
 *    for a home target, away_start_ratio for an away one (kept from the start). enough_ratio above 0: the nearest
 *    (by walk) are taken till P is enough_ratio x ratio x T, and every other one as near as the last taken; the rest
 *    stay free (if those fail the start test, all are taken).
 *    Walks: each group's threat-aware route to the target's centre at its pace (CTravelMap, the raid view's squad
 *    threat as a cost, per movement type; gunships fly straight), less its last straight stretch to contact (the
 *    target's edge + the longer of its range and the core's: it shoots, or is shot at, from there). A target that
 *    passes on straight lines (a route is never shorter) asks for its maps and starts once they are ready and it still
 *    passes; maps are kept while a scan reads them (4 targets at most), and the running one's are made again every 5 s
 *    or once its centre moved 400 elmos, while a timed group of that movement type waits. A map made for an earlier
 *    centre is read with the change in straight-line distance from there added (never under the straight line).
 * 3. Timing, at the start: each group's point is where it stands. Arrival: now + the longest walk + 1 s, ground raid
 *    groups (raiders, scouts) 2 s later when any other ground group is in it, gunships 3 s later when any ground group
 *    is; each group is released at its arrival - its walk, and till then waits at its point. A fleeing group has no
 *    plan: it goes when its flee ends.
 *    Follow: raid groups behind a main ground group, and gunships behind any ground group, wait at their points till a
 *    group ahead of them makes contact, whatever their clock says, then go in on their own walk (as reinforcements).
 *    The main wave's walk errs (regroups, formation), and by the clock alone the fast ones ran in first and died
 *    alone. Held, the ring keeps them their lag (2 s, 3 s) or more out; their contact is early (a step back) and
 *    moves no plan. They go by their clock once no group ahead of them is left on its way, or 15 s past their plan.
 *    Waiting, its task takes no member whose weapons don't reach its front, nor an outlier (anti-heavy squads keep
 *    their own rules), nor any other enemy whose weapons don't reach it: an unarmed building, a constructor or a radar
 *    blip by the target (IsHeldFire; melee units spreading over other enemies too). Its units keep their own fire
 *    states (fire at will, most): one with an enemy in its range fires at it, and on its patrol at its point the engine
 *    may send it after one. Waiting out of every member's range + 100 (outliers too, but not at the gate, often in
 *    one's reach, nor for gunships: in one's reach it judges its escape alone, as near an outside enemy) and of every
 *    outside armed enemy's, its escape judges with P (GetHoldMod): threat on the map runs past weapon range, and the
 *    target's fringe there would send it running from the point it waits at. It walks to a new point on a route capped
 *    for its own strength; when none gets there, on one with threat as a cost only, else straight.
 *    The closing ring: each timed group holds its time to contact at the plan's clock (its planned contact - now) or
 *    its hold (its walk at its timing; 8 s at least against a target on the move), the less. It keeps its distance,
 *    in time, as the target moves, till the clock comes down to it, then closes with the slowest group: waiting, it
 *    leaves once its walk from where it stands reaches the clock (sooner when the target moved off it); its point,
 *    off its hold by the slip margin (3 s or 15% of its walk, the longer), moves back (the target came to it) or in
 *    (it moved off) by the difference, along the line from the centre (~30 degrees round where that isn't safe or is
 *    in the members' reach); a group on its way that is early by that much stops where it stands (where safe) and
 *    waits again. Once per 3 s a group at most, and not one fleeing, stepping back or in contact. A nearer group
 *    doesn't walk out to the slowest one's distance first: walking away only to walk back would gain nothing.
 *    Slips: a timed group that can't make its planned arrival even if it goes now, by the slip margin (its route, from
 *    where it stands), moves the whole plan back by its delay, up to 30 s in all and 10 s for any one group (past
 *    that it is late; one 5 s past its share is let go while the rest pass the start test): the others wait longer,
 *    and the ring stops those on their way now early. A reinforcement the moved plan now comes after is timed into it.
 *    The gate: the clock only brings the groups near; the go sends them in together. A group (not one following)
 *    whose front is 3 s from contact before the go stops there and waits (again on its way once the target moved 5 s
 *    off it). The go comes once every timed group's front is within 4 s of contact, so they arrive within a second
 *    or two of each other however their walks erred; or 5 s past the plan, the late ones on their way still (the
 *    slips have moved the plan for them up to their caps). Every group goes at the go (the following ones: at the
 *    first contact after it, see Follow), and from then an attack group's line doesn't stand to form up first
 *    (formation.form_sec, IsGone).
 *    Early contact (a core member's weapons reach a group's front, or a group fights a member) before the go, with no
 *    margin, whether the group walked in or the enemy came to it: it steps back out of reach on its side (its front 250
 *    past every core member's range, no nearer than it stands; up to ~60 degrees round), fighting nothing on the way,
 *    and comes back in at its time, no sooner than its walk back + 2 s (which may move the plan back). Twice per group
 *    at most, and none at our base. Caught (no step back left or no point to step back to, at our base, or a contact
 *    still on it 3 s into its step back): the target came at it faster than it could back off. One with a quarter of P
 *    or more, or at our base: the fight is coming to us, so every group goes now on its own walk (a rush: no more ring
 *    or slips); a smaller one leaves the set piece and fights on its own, and the plan stands.
 *    Late joins: a group that has become a candidate since the start (step 2's tests, and its own pick doesn't pull it
 *    away) joins, once per run; with enough_ratio, only while P is under enough_ratio x ratio x T, nearest first. One
 *    that can make the planned arrival within the slip margin, before the go, is timed into the ring; else it walks
 *    straight in as a reinforcement on its own walk (in the wave on its way), with no ring or slip (before the go it
 *    waits at the gate too). One in contact with the target before the go is left alone (as at the start); after that
 *    it joins where it stands. On straight-line times it asks for its maps first.
 * 4. Fight: released groups take only members (past the 3-group cap, claims, the own-ground rule and the force
 *    balance) and what they are in contact with. Within R of the target's edge (R + 250 once present; R = max(800,
 *    its range + 250)) they judge with the wave's strength (GetBoost: the released calm groups there, the timed ones
 *    on their way, and itself, one count bonus; gunships count gunships only); with nothing to take they walk to the
 *    fight's safe edge.
 *    Anti-heavy squads take its quarries first, else its chaff, and get no boost.
 * 5. Revert: before its first contact, a group whose pick is an armed enemy outside the target leaves (unless the
 *    outside enemies in its reach are under pass_share of its strength: it fights them in passing; scouts never: their
 *    stint sees to danger), and so does one the protect takes. One let go doesn't join again.
 * 6. End: P / T under abandon_ratio for 3 s (a group stepping back still counts in P); raid only, a mobile riot
 *    among the members (cleared if the kills already make it so); nothing known within 800 elmos of its centre, or none
 *    of its own units (its members at the start) in the count for 3 s: cleared once the kills come to half of the
 *    start's threat, else lost; no group left; nothing fought or approached for stall_sec, with no group waiting for
 *    its time; the target 1500 elmos from its start (a home one: and off our ground). Its groups go back to their own
 *    decisions, its commanders to their jobs (CommEnd::SET_PIECE), and its members get a cooldown: cooldown_sec,
 *    doubled after each abandon, stall or riot end in a row on that target (up to 4x, away 8x; kept 5 minutes past its
 *    end), reset by a clear.
 * Members are a flat count each second, nothing kept from the last: every armed enemy known (a mobile seen within
 *    10 s, a finished turret) within 800 elmos of the centre, at the scan too so the start sees the T the run will.
 *    An enemy passing by counts only while it is there. The centre follows the target's own units: joiners count in
 *    T but never move it, so the wave can't drift onto the army behind without a start test of its own. Unarmed
 *    shields there (an Aspis, a shield building) are members too, joiners with no threat and outside the shape: the
 *    artillery joins for them and shells them first, and the groups take them.
 * log_only: scan, start line and label, no commit. SETPIECE log lines (with our buildings the target killed, and step
 *    backs on our ground), and a minute summary. chat: each one's outcome in public chat ("Team N set piece attack:
 *    success, the target is cleared", or aborted and why), then its numbers (P and T, at the start too, and T's part
 *    from the enemies around the target), and for no groups what its groups were doing (each a message: the engine
 *    cuts one at 127 characters).
 */
class CSetPiece {
public:
	struct SConfig {
		bool isEnabled = false;
		bool isLogOnly = false;
		bool isLabel = true;  // the map label at its target
		bool isChat = true;  // each one's outcome in public chat
		// T under this: no set piece. [game second, T] points, linear between them and flat past the ends (a number in
		// the config: one point)
		std::vector<std::pair<float, float>> minThreat = {{0.f, 30.f}};
		bool isScouts = true;  // our armed ground scouts join too
		bool isArty = true;  // our artillery joins against turrets and shielded units
		float reach = 3000.f;  // a group's leader within this of the target's edge
		float commReach = 1000.f;  // ... a commander's
		float startRatio = 1.1f;  // a target on our ground
		float awayRatio = 1.5f;  // ... anywhere else (neutral, enemy or contested ground)
		float abandonRatio = 0.75f;
		float enoughRatio = 0.f;  // above 0 (1 at least): the nearest groups till P is this x the start ratio x T
		float gatherSec = 45.f;  // a group gets to contact within this (its route)
		int stallFrames = FRAMES_PER_SEC * 15;
		float passShare = 0.25f;
		int heldFrames = FRAMES_PER_SEC * 60;  // our ground: regions held within this
		int cooldownFrames = FRAMES_PER_SEC * 30;
	};

	CSetPiece(CCircuitAI* circuit, const SConfig& cfg);
	~CSetPiece();

	bool IsEnabled() const { return cfg.isEnabled; }
	bool IsLive() const { return cfg.isEnabled && !cfg.isLogOnly; }  // groups act on it (not log_only)
	void Update();  // once a second
	void ClearLabel();  // also on the AI's release

	// In the running set piece. The usual path (every pick and threat check): one compare
	bool Has(const IFighterTask* task) const {
		return !commits.empty() && (commits.find(task) != commits.end());
	}
	// Where a committed group waits for its release: its point; invalid once it may go, or not committed
	springai::AIFloat3 GetWait(const IFighterTask* task) const;
	// Walking back from an early contact to its new point: it fights nothing on the way
	bool IsSteppingBack(const IFighterTask* task) const;
	// Waiting, its task doesn't target this enemy: its weapons don't reach the group (a member: its front), or it has
	// none (the fight starts together)
	bool IsHeldFire(const IFighterTask* task, const CEnemyInfo* enemy) const;
	// The target's centre for a committed group; invalid otherwise
	springai::AIFloat3 GetGoal(const IFighterTask* task) const;
	// One of the target's members, for a committed group that may go
	bool IsTargetMember(const IFighterTask* task, const CEnemyInfo* enemy) const;
	// A committed group, past the go (the gate's, or a rush's): its groups go in together, so its line doesn't stand to
	// form up (formation.form_sec)
	bool IsGone(const IFighterTask* task) const { return (goFrame >= 0) && Has(task); }
	bool IsMember(ICoreUnit::Id id) const { return members.find(id) != members.end(); }
	// What a released group's own strength is multiplied by where it judges the fight: within R of the target's edge
	// (R + 250 once present), the strength present with itself / its own; elsewhere, or any other task, 1
	float GetBoost(const IFighterTask* task, const springai::AIFloat3& pos) const {
		return commits.empty() ? 1.f : GetGoBoost(task, pos);
	}
	// What a waiting group's escape multiplies its own strength by: out of every member's weapons (+ 100) and of any
	// outside armed enemy's, P / its own (it waits for the others, rather than run from the target's fringe on the
	// threat map); else, or any other task, 1
	float GetHoldMod(const IFighterTask* task) const {
		return commits.empty() ? 1.f : GetWaitHoldMod(task);
	}
	// In the running set piece's zone (R off its target's edge; not log_only): no rally starts there
	bool IsNearTarget(const springai::AIFloat3& pos) const;
	// Farther than comm_reach from the target's edge: a committed commander's leash
	bool IsBeyondCommReach(const springai::AIFloat3& pos) const;
	void OnTaskEnd(const IFighterTask* task);  // CMilitaryManager::DequeueTask: no pointer outlives its task
	// quota.cluster: a unit of this group is about to be lent to a cluster attack. Waiting for the set piece (not yet
	// released onto its target), the group leaves it as an ordinary squad (reverted: the abandon check decides the rest)
	void OnClusterLend(const IFighterTask* task, int frame);
	// Released onto the set piece's target: that fight is already coordinated, so its units stay out of clusters
	bool IsReleasedOnTarget(const IFighterTask* task) const;
	// Artillery (step 2, the top comment)
	bool HasArty(const IFighterTask* task) const { return arties.find(task) != arties.end(); }
	void LeaveArty(const IFighterTask* task);  // no firing spot on the members, or no route to one: not again this run
	// 0: not a member; 1: a member it may not shell yet (mobile, before the go); 2: one it may; 3: one it may, first (a
	// turret, a shielded unit)
	int GetArtyRank(const CEnemyInfo* enemy) const;
	// One of our units died (CMilitaryManager::UnitDestroyed): a building the target killed counts for the log
	void OnUnitDestroyed(const CCircuitUnit* unit, const CEnemyInfo* attacker);

private:
	enum class EndWhy: char {LOG_ONLY, CLEARED, LOST, ABANDON, STALL, LEFT, NO_GROUPS, RIOT, COUNT};
	// LOST: its task ended (OnTaskEnd); CLUSTER: a unit of it was lent to a cluster attack (OnClusterLend)
	enum class RevertWhy: char {LATE, ENGAGED, PICK, PROTECT, LOST, CLUSTER, COUNT};
	struct SMember {
		float threat;
		float raidThreat = 0.f;  // on the raid view: x its type's raid_thr_mod
		float range;  // its ground weapon range
		bool isTurret;
		bool isRiot = false;  // a mobile unit with the riot role among its roles (raid only: no start, an end)
		bool isComm = false;  // a commander (a rush: IsRush)
		bool isJoiner = false;  // not one of the target's own units (GetArea): in T, but the centre follows the others
		bool isShield = false;  // an unarmed shield (Aspis, a shield building): no threat and not in the shape
	};
	using Members = std::unordered_map<ICoreUnit::Id, SMember>;
	// The geometry and size of a set of members (MakeShape)
	struct SShape {
		springai::AIFloat3 centre = -RgtVector;  // the target's own units', threat-weighted
		float spread = 0.f;  // its farthest member from the centre: the target's edge
		float range = 0.f;  // its longest weapon range (R)
		float coreRange = 0.f;  // its core's longest (contact; MakeShape)
		float reach = 0.f;  // from the centre: its farthest core member's distance + range
		float threat = 0.f;  // its members' summed
		float danger = 0.f;  // T: threat x count bonus + the outside enemies whose weapons reach into its zone
		float outside = 0.f;  // ... that last part (the log's and chat's)
		float raidDanger = 0.f;  // the same on the raid view: x raid_thr_mod, raid count weights
		float raidOutside = 0.f;
		int outsideCount = 0;
		bool isParked = true;
		bool isHome = true;  // on our ground (its blob pass's; a set piece keeps its start's)
		bool isRiot = false;  // a member's SMember::isRiot
		bool isComm = false;  // a member's SMember::isComm
		float value = 0.f;  // away, at the scan: GetValue (the order away targets are tried in)
		float GetDanger(bool isRaid) const { return isRaid ? raidDanger : danger; }  // T on a view
		float GetOutside(bool isRaid) const { return isRaid ? raidOutside : outside; }
		std::vector<std::pair<springai::AIFloat3, float>> turrets;  // outside it, near its reach: pos, range
		std::vector<std::pair<springai::AIFloat3, float>> discs;  // its core members: pos, range
		std::vector<std::pair<springai::AIFloat3, float>> outliers;  // the rest: pos, range
		float GetRadius() const;  // R, from the edge
		float GetEdgeDist(const springai::AIFloat3& pos) const;
		// Its zone: within R (+ margin) of its edge, where the wave judges together (T, GetBoost, presence, rallies)
		bool IsInZone(const springai::AIFloat3& pos, float margin = 0.f) const;
		// A mobile member that outranges the core: it makes no contact
		bool IsOutlier(const SMember& m) const { return !m.isTurret && (m.range > coreRange); }
		bool IsInOutlierReach(const springai::AIFloat3& pos, float slack) const;
	};
	struct SCommit {
		ISquadTask* task;
		springai::AIFloat3 point = -RgtVector;  // where it waits: where it stood at its timing, then the ring's or a step back's
		springai::AIFloat3 front = -RgtVector;  // its unit nearest the target's centre (the last update's)
		int releaseFrame = -1;  // it may go from then
		int planFrame = -1;  // its planned first contact (its wave's arrival; a reinforcement's or a rush's: its own walk);
		                     // -1: none (fleeing at its timing)
		int arriveFrame = -1;  // its first contact with a member
		float lastDist = 0.f;  // its leader's distance to the centre at the last update
		float boost = 1.f;  // GetBoost's value this second
		bool isAtPoint = false;  // within its radius of its point (kept till twice that away)
		bool isHold = false;  // waiting, out of the members' weapons and any outside armed enemy's (GetHoldMod)
		bool isPresent = false;
		bool isReleased = false;
		bool isGunship = false;
		bool isRaid = false;  // a ground raid group: 2 s after the rest of the ground wave
		bool isScout = false;  // a scout's raid group (on a raid stint): no pick revert, its stint sees to danger
		bool isAntiHeavy = false;
		bool isReinforce = false;  // joined late, unable to make the plan: on its own walk (no ring or slip)
		bool isFollow = false;  // held till a group ahead of it makes contact (a raid group: a main one; gunships: ground)
		bool isGated = false;  // its front 3 s from contact before the go: it waits there for the go (Gate)
		int gateFrame = -1;  // since then
		int steps = 0;  // its step backs (early contacts)
		int stepFrame = -1;  // its last: walking back, its contacts don't count till at its point (up to STEP_GRACE)
		int holdFrames = 0;  // the ring's hold: its walk at its timing (Close)
		int shiftFrame = -1;  // its point last moved (or it stopped on its way) by the ring
		int slipFrames = 0;  // what it moved the wave's plan back by (Retime)
	};
	struct SCandidate {  // a group (or a commander, or a scout) that may join
		ISquadTask* task;  // nullptr: a commander not yet in a commander attack, or a scout not yet in a raid group
		CScoutTask* scout = nullptr;  // the scout's own task
		CCircuitUnit* lead;
		float base;  // its strength x powerMod, no count bonus (GetJointSafeThreat's measure)
		size_t count;
		float goSec;  // from where it stands to contact
		bool isGunship;
		bool isAntiHeavy;
		bool isRouted;  // its walks are route times (a flyer: straight)
		bool isFirst;  // a rush's own answer, taken first: a commander, a solo hunter
	};
	struct SRoutes {  // threat-aware travel maps from a target's centre, per movement type
		springai::AIFloat3 centre;
		int useFrame;
		std::map<int, CTravelMap> maps;
	};
	struct SCooldown {
		std::unordered_map<ICoreUnit::Id, float> threats;  // its members'
		int until;  // on cooldown till then; kept 5 min more for its streak
		int streak;  // abandons in a row on this target: the next cooldown's shift
	};
	struct SOutside {  // the armed enemies outside the target around a group (GetOutside)
		float threat = 0.f;  // within its leader's range + 200 (its pick's measure)
		bool isInReach = false;  // some one's weapons reach it (its leader + a group radius + 100)
	};
	struct SPower {  // strength and unit count, one count bonus for all (P's measure)
		float base = 0.f;
		size_t count = 0;
		void Add(float b, size_t n) { base += b; count += n; }
		void Add(const ISquadTask* task);  // GetBase, its units
		float Get(const CThreatMap* threatMap) const;
	};
	struct SFlags {
		bool isContact = false;  // some group in contact
		bool isApproach = false;  // ... or released and walking in
		bool isPending = false;  // ... or waiting for its time
	};
	// A joiner that adds to P (no anti-heavy squad), as the scan's cheap bound sees it
	struct SJoiner {
		const ISquadTask* task;  // nullptr: a commander or a scout
		CCircuitUnit* lead;
		springai::AIFloat3 pos;  // its leader's
		float base;  // GetJoinerBase
		size_t count;
		bool isComm;
		bool isSolo;  // a solo hunter: it joins a rush only
	};
	struct SPick {  // a target the scan may start on
		Members list;
		SShape shape;
		float push = 1.f;  // quota.attack_window (arrival::RankByWindow)
		float window = -1.f;
	};

	// The target
	void UpdateHeld(int frame);
	bool IsHeldAt(const springai::AIFloat3& pos) const;  // in a region we held within held_sec (choke map ready)
	// An armed enemy we may count (seen within 10 s, or a finished turret): its threat and range. false: not one
	bool GetMemberInfo(const CEnemyInfo* enemy, int frame, SMember& out) const;
	// An unarmed shield (Aspis, a finished shield building; a mobile one seen in the last 10 s): a member too, a joiner
	// with no threat, so the artillery joins and shells it first and the groups take it
	bool IsShieldMember(const CEnemyInfo* enemy, int frame) const;
	// The target's own units' centre (threat-weighted; not the joiners'), and their mean velocity; invalid: none
	springai::AIFloat3 GetCentre(const Members& list, springai::AIFloat3* outVel = nullptr) const;
	// fallback: the centre when none of the target's own units is in list (invalid: an empty shape); lastCore: a run's
	// last core range, kept while between the 60% and 75% cuts (< 0: none, the 75% cut)
	SShape MakeShape(const Members& list, int frame, const springai::AIFloat3& fallback, float lastCore = -1.f) const;
	// T's members, a flat count with nothing kept: every armed enemy known within 800 elmos of the centre; at the scan
	// as each second after, so the start's T is the run's. firsts: the target's own units (the rest are joiners)
	Members GetArea(const springai::AIFloat3& centre, const std::unordered_set<ICoreUnit::Id>& firsts, int frame) const;
	void UpdateTarget(int frame);  // members, shape; ends when they are all gone, or the target's own are

	// The start
	void Scan(int frame);
	// One blob pass: the enemies on our ground, or those away near one of ours; blobs within 800 elmos are one target,
	// each counted round its centre (GetArea) and shaped (away: its value too)
	void AddTargets(bool isHome, const std::vector<SJoiner>& ours, int frame, std::vector<SPick>& outPicks) const;
	// What an away target guards, its order: the metal cost of the unarmed finished buildings, and of the raid targets
	// that aren't commanders (CMilitaryManager::IsRaidPreferred: the raid_target attribute, or quota.raid_target_roles,
	// builders by default; ground, seen within 10 s), within 800 elmos of centre
	float GetValue(const springai::AIFloat3& centre, int frame) const;
	// fn(task, lead, scout) for each that may join (MakeCandidate judges it): attack, raid and anti-heavy groups and
	// solo hunters (task), our commanders (lead), our scouts that may (lead, scout)
	template<typename F> void ForEachJoiner(int frame, F&& fn) const;
	// Each joiner not in it (nor let go from it): fn(its contact with s, whether it is a group (else a commander, a solo
	// hunter or a scout), its candidate or nullptr); fn returns false to stop
	template<typename F> void ForEachCandidate(const Members& list, const SShape& s, int frame, F&& fn) const;
	void PruneCaches(int frame);  // the cooldowns' history, the unused routes; polls the rest
	std::vector<SJoiner> GetOurs(int frame) const;  // the joiners that add to P
	// The start test on one target, and its start (or its maps asked for). false: it doesn't start, try the next
	bool TryStart(const Members& list, const SShape& s, const std::vector<SJoiner>& ours, int frame);
	// TryStart's cheap tests, before the candidate pass: at least min_threat, under all of ours in reach could start on
	// (GetReachPower), not skipped (IsSkipped)
	bool IsWorthTrying(const Members& list, const SShape& s, const std::vector<SJoiner>& ours, int frame) const;
	float GetMinThreat(int frame) const;  // min_threat at this game time
	// Within reach of s's edge (a commander: comm_reach, and only on our ground)
	bool IsInReach(const SShape& s, const springai::AIFloat3& pos, bool isComm) const;
	// The scan's targets in the order isBefore gives, each one's worth over its push (quota.attack_window)
	template<typename F> void RankPicks(std::vector<SPick>& picks, const std::vector<SJoiner>& ours, F&& isBefore) const;
	// How long the wave could fight at the target from its arrival until enemies that match it are there
	float GetWindow(const CArrivalMap& map, const SPick& pick, const std::vector<SJoiner>& ours) const;
	// The joiners in reach of s (IsInReach; solo hunters a rush only) together, one count bonus: P never passes it
	float GetReachPower(const std::vector<SJoiner>& ours, const SShape& s) const;
	bool IsSkipped(const Members& list, float threat, int frame) const;  // on cooldown, or a tracked raid (not a rush)
	// A home target with an enemy commander or mobile riot among its members, while quota.raid_defence is on: our
	// commanders and solo hunters answer it, first
	bool IsRush(const SShape& s) const;
	// The groups that can join a target, and P. false: none, one on it (or with no pick) would take it alone, or
	// (outContact) a group of ours is in contact with it already: a plan would pull groups out of a fight that is on
	bool CollectCandidates(const Members& list, const SShape& s, int frame, std::vector<SCandidate>& out,
			float& outP, bool& outContact) const;
	bool IsArtyWanted(const Members& list) const;  // turrets or shielded units among them (and arty on)
	// While the target wants them, the artillery that can join (step 2; contact for it: its range off the edge)
	void JoinArty(int frame);
	void WakeArty(int frame) const;  // its next decision now (the go, the end)
	// task nullptr: lead is a commander, or a scout (scout: its task)
	bool MakeCandidate(ISquadTask* task, CCircuitUnit* lead, CScoutTask* scout, const Members& list, const SShape& s,
			int frame, SCandidate& out) const;
	float GetHitShare(const CCircuitUnit* lead, const Members& list) const;  // of the members' threat it can hit
	float GetStartRatio(const SShape& s) const { return s.isHome ? cfg.startRatio : cfg.awayRatio; }
	// A ground raid group, or a scout (a raid stint): it judges on the raid view
	static bool IsRaid(const SCandidate& c);
	// The order candidates are taken in: a rush's own answer first (commanders, solo hunters), then the nearest by walk
	static bool IsTakenBefore(const SCandidate& a, const SCandidate& b);
	static bool IsRaidOnly(const std::vector<SCandidate>& groups);
	// P over its start ratio x T on the groups' view (isRaid: raid groups and scouts only, never against a riot), and
	// the strongest group's allowance at P / that ratio passes the centre
	bool IsStrongEnough(float power, const SShape& s, bool isRaid, const ISquadTask* strongest) const;
	// ... with the strongest of groups (a group, not a commander or scout alone, nor an anti-heavy squad), their view
	bool IsStrongEnough(float power, const SShape& s, const std::vector<SCandidate>& groups) const;
	// P past which no more groups are taken (enough_ratio x the start ratio x T on a view); 0: off
	float GetEnough(const SShape& s, bool isRaid) const;
	// enough_ratio: the nearest groups till P is enough (and every other as near), if those pass the start test; their
	// P (power: all of them, untouched)
	float TakeNearest(const SShape& s, std::vector<SCandidate>& groups, float power) const;
	void Start(const Members& list, const SShape& s, std::vector<SCandidate>& groups, float power, int frame);
	ISquadTask* Commit(const SCandidate& c, int frame);  // its task (a commander's or scout's new one); nullptr: none

	// Places
	// Its unit nearest the centre (task nullptr: lead)
	springai::AIFloat3 GetFrontPos(const ISquadTask* task, CCircuitUnit* lead, const springai::AIFloat3& centre,
			int frame) const;
	// Out of the outside turrets' range, a spot its leader can stand on, safe for its own strength
	bool IsSafePoint(const ISquadTask* task, const springai::AIFloat3& p) const;
	// Some core member's weapons reach pos (+ slack)
	static bool IsInMemberReach(const SShape& s, const springai::AIFloat3& pos, float slack);
	// Along the ray from its centre (unit ux, uz): the distance past every core member's range + slack
	static float GetClearDist(const SShape& s, float ux, float uz, float slack);
	// A committed group's new point dist off the centre, on the line through from (isWide: up to ~60 degrees round,
	// else ~30): out of the members' reach, safe, a commander's within comm_reach. Invalid: none
	springai::AIFloat3 FindPoint(const ISquadTask* task, const springai::AIFloat3& from, float dist, bool isWide) const;
	void HoldAt(SCommit& c, const springai::AIFloat3& pos, int frame);  // it waits there now

	// Walks
	const SRoutes* FindRoutes(const springai::AIFloat3& centre) const;  // the entry made near the centre, or nullptr
	SRoutes* FindRoutes(const springai::AIFloat3& centre);
	// Its travel map from the target's centre (a flyer, or none yet: nullptr); isNear: only one made near the centre
	const CTravelMap* GetMap(const springai::AIFloat3& centre, const CCircuitUnit* lead, bool isNear) const;
	// Seconds from pos to the target's centre at speed: its route where it has a map (one made for an earlier centre:
	// + the change in straight-line distance; never under the straight line), else the straight line
	float GetCentreSec(const SShape& s, const CCircuitUnit* lead, const springai::AIFloat3& pos, float speed) const;
	// ... to contact (the longer of its range and the core's off the edge: IsInContact's measure), the route less its
	// last straight stretch
	float GetContactSec(const SShape& s, const CCircuitUnit* lead, const springai::AIFloat3& pos, float speed) const;
	// Asks for the leaders' movement types' maps from the centre (made again every 5 s, or once it moved 400 elmos)
	void RefreshRoutes(const springai::AIFloat3& centre, const std::vector<CCircuitUnit*>& leads, int frame);
	void TouchRoutes(const springai::AIFloat3& centre, int frame);  // its maps are in use: kept, and follow the target
	// Its walk to contact from a point (its route, at its pace), and to its point from where it stands
	int GetWalkFrames(const SCommit& c, const springai::AIFloat3& from) const;
	int GetBackFrames(const SCommit& c, int frame) const;

	// The run
	void UpdateGroups(int frame);
	SFlags UpdateCommits(int frame);  // each group: reverts, contact, step backs, release, its point, presence
	void UpdateGo(const SFlags& flags, int frame);  // stall, left
	// The start test on the committed groups but except
	bool IsWaveStrong(int frame, const IFighterTask* except) const;
	SPower GetCommitPower() const;  // the committed groups' (anti-heavy squads add none)
	const SCommit* FindCommit(const IFighterTask* task) const;
	bool IsWaiting(const SCommit& c, int frame) const { return c.isFollow || c.isGated || (frame < c.releaseFrame); }
	// Is it to follow the groups ahead of it (a raid group: a main ground group on its way, none in yet; gunships: any
	// ground group)? Then its follow hold: let go once one ahead of it is in (on its own walk), or by its clock once
	// none is on its way or FOLLOW_WAIT past its part of the plan
	bool IsToFollow(const SCommit& c) const;
	void UpdateFollow(int frame);
	bool IsSteppingBack(const SCommit& c, int frame) const;  // waiting, on its way back from an early contact
	// On the wave's time: planned, not arrived, not fleeing, not a reinforcement (the ring's and the slips')
	bool IsTimed(const SCommit& c, int frame) const;
	int GetWaveArrive(const SCommit& c) const;  // its part of the wave's planned arrival (raid groups, gunships later)
	// P (all committed groups), and each released group's boost: the wave there, with one count bonus
	float UpdateBoosts(int frame);
	void Release(SCommit& c, int frame);  // it may go: off at once, not at its next decision
	void NoteArrival(SCommit& c, int frame);  // its first contact once it may go: the arrival stats and log
	// Each group's release, so the wave arrives together, timed from where it stands
	void Time(int frame);
	// One group's plan from where it stands (walk: its walk to contact from there): released now if that is due
	void TimeGroup(SCommit& c, int plan, int walk, int frame);
	// Contact before any group is there: out of reach on its side, back in at its time; false: none left or no point
	bool StepBack(SCommit& c, int frame);
	// A timed group behind the plan moves the wave's plan back by its delay: the others wait for it
	void Retime(int frame);
	// The closing ring: each timed group holds its time to contact at the plan's clock or its hold, the less (its
	// release from where it stands, its point moved back or in as the target moves, an early one stopped on its way)
	void Close(int frame);
	void StopEarly(SCommit& c, int clock, int frame);  // a released one early by the slip margin waits where it stands
	void ShiftPoint(SCommit& c, int clock, int frame);  // a waiting one's point off its hold by the margin moves
	// A big group caught early: every group goes now, on its own walk. allBase: P without its count bonus (the log's)
	void Rush(SCommit& chased, float allBase, int frame);
	// The gate: a group 3 s from contact waits there; the go once every timed one is within 4 s, or 5 s past the plan
	void Gate(int frame);
	void Go(int apart, int frame);  // every group goes now (the following ones at the first contact)
	// A group that has become a candidate joins (once per run), timed into the ring if it can make the plan, else as a
	// reinforcement on its own walk
	void Join(int frame);
	void Revert(const IFighterTask* task, RevertWhy why, int frame);
	void End(EndWhy why, int frame);
	EndWhy GetClearedWhy() const;  // cleared once the kills come to half of the start's threat, else lost
	void ChatEnd(EndWhy why, int frame) const;  // its outcome in public chat: success or why not
	void LetGo(ISquadTask* task, int frame);  // it decides again at once; a commander attack's commander to its jobs
	// It fights a member of list, or a core member's weapons reach its front (+ 100); task nullptr: a commander or a
	// scout in no group yet (its front: its own position)
	bool IsInContact(const ISquadTask* task, const springai::AIFloat3& front, const Members& list,
			const SShape& s) const;
	SOutside GetOutside(const ISquadTask* task, CCircuitUnit* lead, int frame) const;
	bool IsOutsidePick(const ISquadTask* task) const;  // its pick is an armed enemy outside the target
	// Its pick is an armed enemy outside the target and those around it (o) are pass_share of its strength or more
	bool IsPulledAway(const ISquadTask* task, CCircuitUnit* lead, const SOutside& o) const;
	float GetWaitHoldMod(const IFighterTask* task) const;
	float GetGoBoost(const IFighterTask* task, const springai::AIFloat3& pos) const;
	void SetLabel();  // P at the start, T, and the planned arrival as game time
	void LogMinute();

	CCircuitAI* circuit;
	SConfig cfg;

	bool isRunning = false;
	bool isRaidOnly = false;  // the running wave: raid groups and scouts only (IsRaid): T on the raid view, no riot
	bool isNotReadyLogged = false;
	int startFrame = -1;
	int arriveFrame = -1;  // the wave's planned arrival (Time; moved back by slips)
	int raidLag = 0;  // ground raid groups' arrival after it (RAID_LAG when another ground group is in it)
	int airLag = 0;  // gunships' (GUNSHIP_LAG when any ground group is)
	int firstArriveFrame = -1;  // the first group's contact
	int goFrame = -1;  // the go (Gate, or a rush): every group may go in from then
	int mainArriveFrame = -1;  // the first main ground group's (not a raid group): the raid groups follow it
	int groundArriveFrame = -1;  // the first ground group's: gunships follow it
	bool isMainOn = false;  // a main ground group on its way (not in yet), this second
	bool isGroundOn = false;  // any ground group
	std::array<int, static_cast<size_t>(RevertWhy::COUNT)> reverts;  // this run's groups let go before its end, by why
	std::string GetRevertText() const;  // "2 late, 1 caught in a fight, ..." (empty: none)
	int stallFrame = -1;  // last fight or approach
	int minLate = 0;  // the timed groups' first contacts off their plans: the arrival spread
	int maxLate = 0;
	int timedArrivals = 0;
	int slipFrames = 0;  // the plan moved back this much in all (Retime)
	bool isRushed = false;  // a big group caught early sent every group in (Rush)
	struct SRing {  // this run's ring moves (Close)
		int backs = 0;  // points moved back (the target came nearer)
		int ins = 0;  // ... in (it moved off)
		int stops = 0;  // groups on their way stopped early
	} ring;
	int steps = 0;  // this run's step backs
	int buildingsLost = 0;  // our buildings the target killed this run ...
	int buildingsLostWaiting = 0;  // ... before any group arrived
	float startPower = 0.f;
	float startDanger = 0.f;  // T at the start, and its outside part
	float startOutside = 0.f;
	float startThreat = 0.f;  // its members' at the start: half of it killed clears it
	float lastPower = 0.f;  // P at the last update
	int lowFrame = -1;  // P under abandon_ratio x T since then (an abandon after ABANDON_GRACE)
	int firstGoneFrame = -1;  // none of the target's own units in the count since then (an end after ABANDON_GRACE)
	int kills = 0;
	float killThreat = 0.f;  // the killed members' threat
	Members members;  // T's count, afresh each second (GetArea)
	std::unordered_set<ICoreUnit::Id> firstIds;  // the target's own units at the start: they place the centre
	std::unordered_map<ICoreUnit::Id, float> seenThreats;  // every member it had: the cooldown's
	SShape shape;
	springai::AIFloat3 startCentre = -RgtVector;
	std::unordered_map<const IFighterTask*, SCommit> commits;
	std::unordered_set<const IFighterTask*> lateJoins;  // joined late, let go, or arty that left: none again this run
	std::unordered_set<const IFighterTask*> arties;  // committed artillery (CArtilleryTask), a unit each
	std::vector<SCooldown> cooldowns;
	std::vector<SRoutes> routes;  // per target that passed on straight lines lately, the running one's kept fresh
	std::vector<int> heldFrames;  // per choke-map region: last frame we held it
	springai::AIFloat3 labelPos = -RgtVector;
	int nextLogFrame;
	struct SStats {
		int starts = 0;
		int kills = 0;  // ends cleared
		int abandons = 0;
		int others = 0;
		int arrivals = 0;
		int steps = 0;  // step backs ...
		int homeSteps = 0;  // ... on our ground
		int slips = 0;  // plans moved back
		int ringBacks = 0;  // the ring's moves (Close)
		int ringIns = 0;
		int ringStops = 0;
		int rushes = 0;
		int lateJoins = 0;  // groups joined after the start
		int arties = 0;  // artillery units committed
		int artyLeaves = 0;  // ... that left: no firing spot on the members, or no route to one
		int follows = 0;  // held raid groups and gunships sent in behind the first contact ahead of them
		int goes = 0;  // goes with every timed group near ...
		int lateGoes = 0;  // ... and past the plan, some still on their way
		float gateWaitSum = 0.f;  // the longest wait at the gate, per go
		int buildingsLost = 0;  // our buildings the targets killed
		int contactSkips = 0;  // target-seconds skipped: one of ours in contact with it already
		int riotSkips = 0;  // ... raid groups and scouts only, and a mobile riot among its members
		int spreads = 0;  // ends with 2+ timed arrivals
		float spreadSum = 0.f;
		float spreadMax = 0.f;
	} stats;
};

} // namespace circuit

#endif // SRC_CIRCUIT_MODULE_SETPIECE_H_
