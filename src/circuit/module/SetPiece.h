/*
 * SetPiece.h
 *
 *  Created on: Nov 28, 2026
 *      Author: Claude
 */

#ifndef SRC_CIRCUIT_MODULE_SETPIECE_H_
#define SRC_CIRCUIT_MODULE_SETPIECE_H_

#include "terrain/path/TravelMap.h"
#include "unit/CoreUnit.h"
#include "util/Defines.h"

#include "AIFloat3.h"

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

/*
 * Set piece attack (quota.set_piece): one planned attack, by every group in reach at once, on an enemy force that no
 * group would take alone, on our ground or (at a higher start ratio) anywhere else. Updated once a second, after the
 * protect. It never orders units: it latches groups (and holds their fire while they wait: SetHoldFire), and their
 * tasks ask it what to do (Has, GetWait, IsSteppingBack, IsHeldFire, GetGoal, IsTargetMember, GetBoost, GetHoldMod).
 * One at a time.
 * 1. Scan, while none runs: armed mobile ground enemies seen in the last 10 s and finished turrets. A target is home
 *    when its centre is in a choke-map region we held in the last held_sec (settled ours, or contested with our
 *    buildings in it), else away (neutral, enemy or contested ground; the choke map must be ready). Two passes, so the
 *    enemy's base can't crowd a raid on ours out: the enemies on our ground, then the rest within reach + 800 elmos
 *    of a group of ours. Each: blobs (CEnemyManager::MakeBlobs, at most 8) within 800 elmos of each other are one
 *    target. Home targets come first, then the hottest. Skipped: one sharing half its threat with a target on
 *    cooldown, or half its members with an answerable raid incident (quota.raid_defence), or one some group's own
 *    pick would take (its allowance, ally cover included), or one that any group, commander or scout of ours is in
 *    contact with already (fighting a member, or a member's weapons reach its front + 100): staging a fight that is on
 *    pulls groups out of it, and the set piece falls apart before any group gets to its point. T: its threat with the count bonus, plus the armed enemies
 *    outside it (mobiles and turrets) whose weapons reach into R of its edge, where our groups judge with the wave's
 *    strength (step 4): an army parked just off our ground, the turrets covering the fight. T under min_threat: no
 *    set piece. While an away one is still staging, the home pass runs too: a home target that starts ends it (yield).
 * 2. Groups: attack and raid groups that can reach it (gunships if they hit ground), anti-heavy squads, our
 *    commanders on our ground only (the commander attack's gates, CBuilderManager::IsSetPieceFree), and (scouts) our
 *    armed ground scouts that aren't fleeing (CScoutTask::GetSetPieceUnit), each a raid group of its own once
 *    committed: a raid stint, held until the set piece lets it go, so it still counts as a scout and goes back to
 *    scouting after. Each needs its leader within reach elmos of the target's edge (commanders comm_reach, their
 *    staging point too), to be calm (no fight, or one with the target), not protecting, gathering or a rally's host,
 *    to hit half of T, and to get to its staging or hold point within gather_sec. P: their strength with one count
 *    bonus for all their units (anti-heavy squads add none). A set piece needs one group at least: scouts and
 *    commanders alone start none.
 *    Start: P > ratio x T, and the strongest group's allowance at P / ratio passes the centre; ratio: start_ratio
 *    for a home target, away_start_ratio for an away one (the staged go too; kept from the start).
 *    Walks: each group's threat-aware route to the target's centre at its pace (CTravelMap, the raid view's squad
 *    threat as a cost, per movement type; gunships fly straight), less its last straight stretch to contact (the
 *    target's edge + the longer range of the two: it shoots, or is shot at, from there); to a staging point, the
 *    route there less the rest of it. A target that passes on straight lines (a route is never shorter) asks for its
 *    maps and starts once they are ready and it still passes; maps are kept while a scan reads them (4 targets at
 *    most), and the running one's are made again every 5 s or once its centre moved 200 elmos, while staging and
 *    till every timed group has arrived.
 * 3. Straight in by default (stage false): each group's point is where it stands, so the go comes at once and the
 *    timing alone brings them in together (staging lost most set pieces before the go: the walk to points at the edge
 *    of the target's reach gave it time to move, touch a group and pull it out, and to grow).
 *    With stage true, staged for a target (parked or on the move) whose staging distance (its longest range + 300 off
 *    its edge) is within stage_dist, outside the base defence radius: each group waits at its point, at its own
 *    strength. Reach
 *    and contact are judged at a group's front (its unit nearest the target). Its front nearer than the staging
 *    distance and out of every member's range + 250 (an idle enemy on manoeuvre chases to its range + 200): where it
 *    stands. Else on its side: nearer than that, just out of that reach (no nearer than it stands), else with its
 *    front at the staging distance (its leader a group radius, 40 x the root of its size, further out); or the same
 *    up to ~60 degrees round, 300 elmos off the other groups' points where it can be. Each out of every other enemy
 *    turret's range + 200 and safe for its own strength (a scout: its scout task's danger test). The points are made
 *    again each time the target's centre is 300 elmos off where they were made (a group out of reach and nearer than
 *    the staging distance stays put, and so does a staged group whose front is still out of every member's range +
 *    250 within the staging distance + 600 of the edge; the stage end moves back for their walks, up to twice its
 *    first budget). It
 *    walks there on a route capped for its own strength; when none gets there, on one with threat as a cost only,
 *    else straight. Waiting, its units return fire only, and its task takes no member whose weapons don't reach its
 *    front: a group that outranges the target stands within its own range and opens no fight (anti-heavy squads keep
 *    their own fire rules). Waiting out of every member's range + 100 and of every outside armed enemy's, its escape
 *    judges with P (GetHoldMod): threat on the map runs past weapon range, and the target's fringe there would send
 *    it running from the point it waits at. Any other target goes straight in the same way: each group's point is
 *    where it stands.
 *    Nothing sends every group in at once: the go comes only once every group is at its point (within 200 elmos, or
 *    1.5x its radius; kept till twice that away; a fleeing group doesn't hold it) and out of any fight, and the
 *    staged groups pass the start test; at 2x the slowest walk + 15 s after the start the groups not ready are let
 *    go and the rest go if they pass it, else it is abandoned (no go, also when none was ready). At the go each group is released at arrive - its walk
 *    to contact from where it stands, arrive = now + the longest walk + 1 s, ground raid groups (raiders, scouts) 2 s
 *    later when any other ground group is in it, gunships 3 s later; till then it waits where it stands. A fleeing
 *    group has no plan: it goes when its flee ends.
 *    The closing ring, from the go: each timed group holds its time to contact at the plan's clock (its planned
 *    contact - now) or its hold (its walk at the go, 8 s at least), the less. It keeps its distance, in time, as the
 *    target moves, till the clock comes down to it, then closes with the slowest group: waiting, it leaves once its
 *    walk from where it stands reaches the clock (sooner when the target moved off it); its point, off its hold by 3 s
 *    or 15% of its walk (the longer), moves back (the target came to it) or in (it moved off) by the difference, along
 *    the line from the centre (~30 degrees round where that isn't safe or is in the members' reach); a group on its
 *    way that is early by that much stops where it stands (where safe) and waits again. Once per 3 s a group at most,
 *    and not one fleeing, stepping back or in contact. A nearer group doesn't walk out to the slowest one's distance
 *    first: walking away only to walk back would gain nothing.
 *    Late joins, from the go: a group that has become a candidate since the start (step 2's tests) joins, once per
 *    run. One that can make the planned arrival, before any group arrived and with no rush, is timed into the ring;
 *    else it walks straight in as a reinforcement on its own walk (in the wave on its way), with no ring, slip or early
 *    contact, rather than move the plan back for all. One in contact with the target before any group arrived is left
 *    alone (as at the start); after that it joins where it stands. On straight-line times it asks for its maps first.
 *    On the way: a timed group that can't make its planned arrival even if it goes now, by 3 s or 15% of its walk
 *    (the longer; its route, from where it stands), moves the whole plan back by its delay, up to 30 s in all (past
 *    that it is late; one stuck 10 s past it is let go while the rest pass the start test): the others wait longer,
 *    and the ring stops those on their way now early. Contact (a member's weapons reach a
 *    group's front, or a group fights one) before any group is there, and before the go or ahead of its plan by 3 s or
 *    15% of its walk, is early, whether the group walked in or the enemy came to it: it steps back out of reach (as a
 *    staging point: where it stands if that is out of reach) fighting nothing on the way, and comes back in with the
 *    rest (staging: it stages again; else at its time, no sooner than its walk back + 2 s, which may move the plan
 *    back). Twice per group at most, and none at our base. Caught (no step back left or no point to step back to, at
 *    our base, or a contact still on it 3 s into its step back): before the go it leaves the set piece and fights on
 *    its own (it may rejoin once); after it, the target came at it faster than it could back off (or it had no way
 *    out): the fight is coming to us, so every group goes now on its own walk (a rush: no more ring or slips).
 * 4. Fight: released groups take only members (past the 3-group cap, claims, the own-ground rule and the force
 *    balance) and what they are in contact with. Within R of the target's edge (R + 250 once present; R = max(800,
 *    its range + 250)) they judge with the wave's strength (GetBoost: the released calm groups there, the timed ones
 *    on their way, and itself, one count bonus; gunships count gunships only); with nothing to take they walk to the
 *    fight's safe edge.
 *    Anti-heavy squads take its quarries first, else its chaff, and get no boost.
 * 5. Revert: before its first contact, a group whose pick is an armed enemy outside the target leaves (unless the
 *    outside enemies in its reach are under pass_share of its strength: it fights them in passing; scouts never: their
 *    stint sees to danger), and so does one the protect takes. It may rejoin once, before the go; one let go after
 *    the go doesn't join late.
 * 6. End: P / T under abandon_ratio for 3 s (a group stepping back still counts in P); nothing known within 800
 *    elmos of its centre; no group left; nothing fought or approached for stall_sec after the go, with no group
 *    waiting for its time; the target 1500 elmos from its start (a home one: and off our ground). Its groups go back
 *    to their own decisions
 *    (their own fire states), its commanders to their jobs (CommEnd::SET_PIECE), and its members get a cooldown:
 *    cooldown_sec, doubled after each abandon, no go or stall in a row on that target (up to 4x, away 8x; kept 5
 *    minutes past its end), reset by a kill.
 * Members are a flat count each second, nothing kept from the last: every armed enemy known (a mobile seen within
 *    10 s, a finished turret) within 800 elmos of the centre, at the scan too so the start sees the T the run will.
 *    An enemy passing by counts only while it is there (kept members held T up long after they left, and stretched
 *    the edge so the ring around it took in more). The centre follows the target's own units (its members at the
 *    start) while any is in the count: joiners count in T but don't walk it into the army behind.
 * log_only: scan, start line and label, no commit. SETPIECE log lines, and a minute summary. chat: each one's outcome
 *    in public chat ("Team N set piece attack: success, the target is cleared", or aborted and why), then its numbers
 *    (P and T, at the start too, and T's part from the enemies around the target),
 *    and for a no go or no groups what its groups were doing (each a message: the engine cuts one at 127 characters).
 */
class CSetPiece {
public:
	struct SConfig {
		bool isEnabled = false;
		bool isLogOnly = false;
		bool isLabel = true;  // the map label at its target
		bool isChat = true;  // each one's outcome in public chat
		float minThreat = 30.f;  // T under this: no set piece
		bool isScouts = true;  // our armed ground scouts join too
		float reach = 3000.f;  // a group's leader within this of the target's edge
		float commReach = 1000.f;  // ... a commander's
		float startRatio = 1.1f;  // a target on our ground
		float awayRatio = 1.5f;  // ... anywhere else (neutral, enemy or contested ground)
		float abandonRatio = 0.75f;
		bool isStaged = false;  // staging points; off: every set piece goes straight in
		float stageDist = 1200.f;  // the staging distance's cap (the target's range + 300); staged only when under it
		                           // (with isStaged; step-back points use it either way)
		float gatherSec = 45.f;  // a group gets to its point within this (its route)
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
	// Where a committed group waits for its release: its staging point; invalid once it may go, or not committed
	springai::AIFloat3 GetWait(const IFighterTask* task) const;
	// Walking back from an early contact to its new point: it fights nothing on the way
	bool IsSteppingBack(const IFighterTask* task) const;
	// Waiting, it holds its fire on this member: its weapons don't reach the group's front (the fight starts together)
	bool IsHeldFire(const IFighterTask* task, const CEnemyInfo* enemy) const;
	// The target's centre for a committed group; invalid otherwise
	springai::AIFloat3 GetGoal(const IFighterTask* task) const;
	// One of the target's members, for a committed group that may go
	bool IsTargetMember(const IFighterTask* task, const CEnemyInfo* enemy) const;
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
	// A committed commander attack's cover (CBuilderManager's flee): the released groups present and itself, as raw
	// strength; 0 otherwise
	float GetPresentStrength(const IFighterTask* task) const;
	// In the running set piece's zone (R off its target's edge; not log_only): no rally starts there
	bool IsNearTarget(const springai::AIFloat3& pos) const;
	// Farther than comm_reach from the target's edge: a committed commander's leash
	bool IsBeyondCommReach(const springai::AIFloat3& pos) const;
	void OnTaskEnd(const IFighterTask* task);  // CMilitaryManager::DequeueTask: no pointer outlives its task

private:
	enum class Phase: char {OFF, STAGE, GO};
	enum class EndKind: char {KILL, ABANDON, OTHER};  // the cooldown's: a kill resets it, an abandon doubles the next
	struct SMember {
		float threat;
		float range;  // its ground weapon range
		bool isTurret;
		bool isJoiner = false;  // not one of the target's own units (GetArea): in T, but the centre follows the others
	};
	using Members = std::unordered_map<ICoreUnit::Id, SMember>;
	// The geometry and size of a set of members (MakeShape)
	struct SShape {
		springai::AIFloat3 centre = -RgtVector;  // threat-weighted
		float spread = 0.f;  // its farthest member from the centre: the target's edge
		float range = 0.f;  // its longest weapon range
		float reach = 0.f;  // from the centre: its farthest member's distance + range
		float threat = 0.f;  // its members' summed
		float count = 0.f;  // their count weight
		float danger = 0.f;  // T: threat x count bonus + the outside enemies whose weapons reach into its zone
		float outside = 0.f;  // ... that last part (the log's and chat's)
		int outsideCount = 0;
		bool isParked = true;
		bool isHome = true;  // on our ground (its blob pass's; a set piece keeps its start's)
		std::vector<std::pair<springai::AIFloat3, float>> turrets;  // outside it, near its reach: pos, range
		std::vector<std::pair<springai::AIFloat3, float>> discs;  // its members: pos, range
		float GetRadius() const;  // R, from the edge
		float GetEdgeDist(const springai::AIFloat3& pos) const;
		// Its zone: within R (+ margin) of its edge, where the wave judges together (T, GetBoost, presence, rallies)
		bool IsInZone(const springai::AIFloat3& pos, float margin = 0.f) const;
	};
	struct SCommit {
		ISquadTask* task;
		springai::AIFloat3 stage = -RgtVector;  // its point (staging; straight in, or after the go: where it stood)
		springai::AIFloat3 front = -RgtVector;  // its unit nearest the target's centre (this second's)
		int releaseFrame = -1;  // it may go from then; -1: at the go
		int planFrame = -1;  // its planned first contact (Time; a rush: its own walk); -1: none (before the go, untimed)
		int arriveFrame = -1;  // its first contact with a member
		float lastDist = 0.f;  // its leader's distance to the centre at the last update
		float boost = 1.f;  // GetBoost's value this second
		bool isStaged = false;  // at its point (within its radius; kept till twice that away)
		bool isHold = false;  // waiting, out of the members' weapons and any outside armed enemy's (GetHoldMod)
		bool isPresent = false;
		bool isReleased = false;
		bool isRejoined = false;  // reverted once and back: no more rejoins
		bool isGunship = false;
		bool isRaid = false;  // a ground raid group: 2 s after the rest of the ground wave
		bool isScout = false;  // a scout's raid group (on a raid stint): no pick revert, its stint sees to danger
		bool isAntiHeavy = false;
		int steps = 0;  // its step backs (early contacts)
		int stepFrame = -1;  // its last: walking back, its contacts don't count till at its point (up to STEP_GRACE)
		int holdFrames = 0;  // the ring's hold: its walk at the go, HOLD_MIN_FRAMES at least (Close)
		int shiftFrame = -1;  // its point last moved (or it stopped on its way) by the ring
		bool isReinforce = false;  // joined late, unable to make the plan: on its own walk (no ring, slip or early contact)
	};
	struct SCandidate {  // a group (or a commander, or a scout) that may join
		ISquadTask* task;  // nullptr: a commander not yet in a commander attack, or a scout not yet in a raid group
		CScoutTask* scout = nullptr;  // the scout's own task
		CCircuitUnit* lead;
		float base;  // its strength x powerMod, no count bonus (GetJointSafeThreat's measure)
		size_t count;
		springai::AIFloat3 stage;  // its point: staging, or (straight in) where it stands
		float walkSec;  // to its point
		float goSec;  // from its point to contact
		bool isGunship;
		bool isAntiHeavy;
		bool isRouted;  // its walks are route times (a flyer: straight)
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

	void UpdateHeld(int frame);
	bool IsHeldAt(const springai::AIFloat3& pos) const;  // in a region we held within held_sec (choke map ready)
	// An armed enemy we may count (seen within 10 s, or a finished turret): its threat and range. false: not one
	bool GetMemberInfo(const CEnemyInfo* enemy, int frame, SMember& out) const;
	SShape MakeShape(const Members& list, int frame) const;
	// T's members, a flat count with nothing kept: every armed enemy known within 800 elmos of the centre; at the scan
	// as each second after, so the start's T is the run's. firsts: the target's own units (the rest are joiners)
	Members GetArea(const springai::AIFloat3& centre, const std::unordered_set<ICoreUnit::Id>& firsts, int frame) const;
	// isHomeOnly: our ground only (while an away set piece stages: a home target takes over)
	void Scan(int frame, bool isHomeOnly);
	// A joiner that adds to P (no anti-heavy squad), as the scan's cheap bound sees it
	struct SJoiner {
		springai::AIFloat3 pos;  // its leader's
		float base;  // GetJoinerBase
		size_t count;
		bool isComm;
	};
	// One blob pass: the enemies on our ground, or those away near one of ours; blobs within 800 elmos are one target
	void AddTargets(bool isHome, const std::vector<SJoiner>& ours, int frame, std::vector<Members>& outTargets) const;
	// fn(task, lead, scout) for each that may join (MakeCandidate judges it): attack, raid and anti-heavy groups (task),
	// our commanders (lead), our scouts that may (lead, scout)
	template<typename F> void ForEachJoiner(int frame, F&& fn) const;
	// The joiners in reach of s (commanders: comm_reach, home only) together, one count bonus: P never passes it
	float GetReachPower(const std::vector<SJoiner>& ours, const SShape& s) const;
	bool IsSkipped(const Members& list, float threat, int frame) const;  // on cooldown, or a raid incident's
	// The groups that can join a target, and P. false: none, one would take it alone, or (outContact) one of ours is
	// in contact with it already: a fight that is on can't be staged without pulling groups out of it
	bool CollectCandidates(const Members& list, const SShape& s, bool isStagedPick, int frame,
			std::vector<SCandidate>& out, float& outP, bool& outContact) const;
	// Fighting a member, or a member's weapons reach its front (+ 100): any group, commander or scout of ours
	bool IsJoinerInContact(const ISquadTask* task, CCircuitUnit* lead, const Members& list, const SShape& s,
			int frame) const;
	// A staged group's point still holds as the target moves: its front out of every member's range + 250, within the
	// staging distance + 600 of the edge, and safe
	bool IsStageKept(const SCommit& c, int frame) const;
	// task nullptr: lead is a commander, or a scout (scout: its task). taken: the other groups' points
	bool MakeCandidate(ISquadTask* task, CCircuitUnit* lead, CScoutTask* scout, const Members& list, const SShape& s,
			bool isStagedPick, const std::vector<springai::AIFloat3>& taken, int frame, SCandidate& out) const;
	// Staging on (stage), its staging distance under stage_dist, outside the base defence radius (parked or on the move)
	bool IsStagedPick(const SShape& s) const;
	float GetStageDist(const SShape& s) const;  // off the target's edge: its range + 300, stage_dist at most
	// Its point out of the members' reach: where it stands, if its front is nearer than the staging distance and safe,
	// else a safe spot on its side, just out of reach if it is nearer, else with its front at that distance; invalid: none
	springai::AIFloat3 FindStage(const ISquadTask* task, const CScoutTask* scout, CCircuitUnit* lead, const SShape& s,
			const std::vector<springai::AIFloat3>& taken, int frame) const;
	// Its unit nearest the centre (task nullptr: lead)
	springai::AIFloat3 GetFrontPos(const ISquadTask* task, CCircuitUnit* lead, const springai::AIFloat3& centre,
			int frame) const;
	// Out of the outside turrets' range, a spot it can stand on, safe for its own strength
	bool IsSafeStage(const ISquadTask* task, const CScoutTask* scout, CCircuitUnit* lead, const SShape& s,
			const springai::AIFloat3& p) const;
	// Some member's weapons reach pos (+ slack)
	static bool IsInMemberReach(const SShape& s, const springai::AIFloat3& pos, float slack);
	// Along the ray from its centre (unit ux, uz): the distance past every member's range + slack
	static float GetClearDist(const SShape& s, float ux, float uz, float slack);
	std::vector<springai::AIFloat3> GetStages(const IFighterTask* except) const;  // the committed groups' points
	float GetHitShare(const CCircuitUnit* lead, const Members& list) const;  // of the members' threat it can hit
	// Its travel map from the target's centre, ready and made near it; nullptr: none (a flyer, or not yet)
	const CTravelMap* GetMap(const springai::AIFloat3& centre, const CCircuitUnit* lead) const;
	// Seconds from pos to the target's centre at speed: its route where its map is ready (never under the straight
	// line), else the straight line
	float GetCentreSec(const SShape& s, const CCircuitUnit* lead, const springai::AIFloat3& pos, float speed) const;
	// ... to contact (the longer of its range and the target's off the edge: IsInContact's measure), the route less its
	// last straight stretch
	float GetContactSec(const SShape& s, const CCircuitUnit* lead, const springai::AIFloat3& pos, float speed) const;
	// Asks for the leaders' movement types' maps from the centre (made again every 5 s, or once it moved 200 elmos)
	void RefreshRoutes(const springai::AIFloat3& centre, const std::vector<CCircuitUnit*>& leads, int frame);
	void TouchRoutes(const springai::AIFloat3& centre, int frame);  // its maps are in use: kept
	float GetStartRatio(const SShape& s) const { return s.isHome ? cfg.startRatio : cfg.awayRatio; }
	// P over its start ratio x T, and the strongest group's allowance at P / that ratio passes the centre
	bool IsStrongEnough(float power, const SShape& s, const ISquadTask* strongest) const;
	void Start(const Members& list, const SShape& s, bool isStagedPick, std::vector<SCandidate>& groups, float power,
			int frame);
	ISquadTask* Commit(const SCandidate& c, int frame);  // its task (a commander's or scout's new one); nullptr: none
	void UpdateTarget(int frame);  // members, shape; ends when all are gone
	void UpdateGroups(int frame);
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
		bool isPending = false;  // ... or waiting for its time (after the go)
	};
	SFlags UpdateCommits(int frame);  // each group: reverts, contact, step backs, release, staging, presence
	void UpdateStage(int frame);  // rejoins, re-staging, the go
	void UpdateGo(const SFlags& flags, int frame);  // stall, left
	// The start test on the committed groups (the staged ones only: isStagedOnly) but except
	bool IsWaveStrong(int frame, bool isStagedOnly, const IFighterTask* except) const;
	const SCommit* FindCommit(const IFighterTask* task) const;
	bool IsWaiting(const SCommit& c, int frame) const;  // staging, or before its release
	bool IsSteppingBack(const SCommit& c, int frame) const;  // waiting, on its way back from an early contact
	// P (all committed groups), and each released group's boost: the wave there, with one count bonus
	float UpdateBoosts(int frame);
	void Release(SCommit& c, int frame);  // it may go: off at once, not at its next decision
	// Its walk to contact from a point (its route, at its pace), and to its point (staging, hold) from where it stands
	int GetWalkFrames(const SCommit& c, const springai::AIFloat3& from) const;
	int GetBackFrames(const SCommit& c, int frame) const;
	// Its release from its point, so it arrives at its plan: no sooner than its walk back + pause
	int GetReleaseFrame(const SCommit& c, int frame, int pause) const;
	void NoteArrival(SCommit& c, int frame);  // its first contact once it may go: the arrival stats and log
	// Each group's release, so the wave arrives together, timed from where it stands. Returns the staged count
	int Time(int frame);
	void Go(const char* reason, int frame);
	void Restage(int frame);  // a staged target on the move: each group's point made again
	// Contact before any group is there: out of reach on its side, back in with the rest; false: none left or no point
	bool StepBack(SCommit& c, int frame);
	// A timed group behind the plan moves the wave's plan back by its delay: the others wait for it
	void Retime(int frame);
	// The closing ring: each timed group holds its time to contact at the plan's clock or its hold, the less (its
	// release from where it stands, its point moved back or in as the target moves, an early one stopped on its way)
	void Close(int frame);
	void Rush(SCommit& chased, int frame);  // a group caught after the go: every group goes now
	// From the go: a group that has become a candidate joins (once per run), timed into the ring if it can make the
	// plan, else as a reinforcement on its own walk
	void Join(int frame);
	void Revert(const IFighterTask* task, const char* reason, int frame);
	void End(const char* reason, EndKind kind, int frame);
	void ChatEnd(const char* reason, int frame) const;  // its outcome (End's reason) in public chat: success or why not
	void LetGo(ISquadTask* task, int frame);  // it decides again at once; a commander attack's commander to its jobs
	// It fights a member, or a member's weapons reach its front
	bool IsInContact(const ISquadTask* task, const springai::AIFloat3& front) const;
	// Its pick is an armed enemy outside the target and those around it are pass_share of its strength or more
	bool IsPulledAway(const ISquadTask* task, int frame) const;
	// An armed enemy outside the target whose weapons reach the group (its leader + a group radius + 100)
	bool IsOutsideInReach(const ISquadTask* task, CCircuitUnit* lead, int frame) const;
	float GetWaitHoldMod(const IFighterTask* task) const;
	// At the stage end with no go: each group's state (staged, fleeing, fighting, still walking) and the staged power
	void NoteNoGo(int frame);
	float GetGoBoost(const IFighterTask* task, const springai::AIFloat3& pos) const;
	void SetLabel();  // P at the start, T, and the planned arrival as game time
	void LogMinute();

	CCircuitAI* circuit;
	SConfig cfg;

	Phase phase = Phase::OFF;
	bool isNotReadyLogged = false;
	int startFrame = -1;
	int goFrame = -1;
	int arriveFrame = -1;  // planned (at the start, then by Time)
	int stageEndFrame = -1;  // a staged set piece that hasn't gone by then is abandoned
	int maxStageEndFrame = -1;  // ... moved back for a moving target's new points up to this (twice its first budget)
	char noGoText[160] = "";  // NoteNoGo's, for the log and chat
	struct SReverts {  // this run's groups let go before its end, by why (the chat's "no groups" and "no go" detail)
		int late = 0;  // not at its point at the stage end
		int engaged = 0;  // caught in contact while staging (no step back left)
		int pick = 0;  // pulled off by enemies outside the target
		int protect = 0;  // taken by the commander's protect, or a raid incident's gathering
		int lost = 0;  // ended (its units died or were released)
	} reverts;
	std::string GetRevertText() const;  // "2 late, 1 caught in a fight, ..." (empty: none)
	int stallFrame = -1;  // last fight or approach
	springai::AIFloat3 stageCentre = -RgtVector;  // the target's centre when the staging points were made
	int minLate = 0;  // the timed groups' first contacts off their plans: the arrival spread
	int maxLate = 0;
	int timedArrivals = 0;
	int slipFrames = 0;  // the plan moved back this much in all (Retime)
	int rushFrame = -1;  // a group caught after the go: every group went then (no ring or slips after it)
	struct SRing {  // this run's ring moves (Close)
		int backs = 0;  // points moved back (the target came nearer)
		int ins = 0;  // ... in (it moved off)
		int stops = 0;  // groups on their way stopped early
	} ring;
	float startPower = 0.f;
	float startDanger = 0.f;  // T at the start, and its outside part
	float startOutside = 0.f;
	float lastPower = 0.f;  // P at the last update
	int lowFrame = -1;  // P under abandon_ratio x T since then (an abandon after ABANDON_GRACE)
	int kills = 0;
	Members members;  // T's count, afresh each second (GetArea)
	std::unordered_set<ICoreUnit::Id> firstIds;  // the target's own units at the start: they place the centre
	std::unordered_map<ICoreUnit::Id, float> seenThreats;  // every member it had: the cooldown's
	SShape shape;
	springai::AIFloat3 startCentre = -RgtVector;
	std::unordered_map<const IFighterTask*, SCommit> commits;
	std::unordered_map<const IFighterTask*, ISquadTask*> rejoins;  // reverted once before the go: may come back
	std::unordered_set<const IFighterTask*> lateJoins;  // joined from the go (Join), or let go after it: no (more) joins
	std::vector<SCooldown> cooldowns;
	std::vector<SRoutes> routes;  // per target that passed on straight lines lately, the running one's kept fresh
	std::vector<int> heldFrames;  // per choke-map region: last frame we held it
	springai::AIFloat3 labelPos = -RgtVector;
	int nextLogFrame;
	struct SStats {
		int starts = 0;
		int staged = 0;
		int goes = 0;
		int kills = 0;  // ends with a kill
		int abandons = 0;
		int others = 0;
		int arrivals = 0;
		int steps = 0;  // step backs
		int slips = 0;  // plans moved back
		int ringBacks = 0;  // the ring's moves (Close)
		int ringIns = 0;
		int ringStops = 0;
		int rushes = 0;
		int lateJoins = 0;  // groups joined from the go
		int contactSkips = 0;  // target-seconds skipped: one of ours in contact with it already
		int spreads = 0;  // staged ends with 2+ arrivals
		float spreadSum = 0.f;
		float spreadMax = 0.f;
	} stats;
};

} // namespace circuit

#endif // SRC_CIRCUIT_MODULE_SETPIECE_H_
