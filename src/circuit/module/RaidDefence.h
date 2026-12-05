/*
 * RaidDefence.h
 *
 *  Created on: Nov 27, 2026
 *      Author: Claude
 */

#ifndef SRC_CIRCUIT_MODULE_RAIDDEFENCE_H_
#define SRC_CIRCUIT_MODULE_RAIDDEFENCE_H_

#include "terrain/path/TravelMap.h"
#include "unit/CircuitDef.h"
#include "unit/CoreUnit.h"
#include "util/Defines.h"

#include "AIFloat3.h"

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <unordered_map>
#include <vector>

namespace circuit {

class CAllyUnit;
class CCircuitAI;
class CCircuitUnit;
class CEnemyInfo;
class CEnemyUnit;
class CRaidDefendTask;
class IFighterTask;
class ISquadTask;

/*
 * Raid defence (quota.raid_defence): early in the game, one plan made once a second forces enemy raiders to fight our
 * defenders, on the best odds we can get, before they reach a static of ours. It commands our raiders of the roles,
 * the solo hunters (quota.solo_hunt), the commander and the constructors at the factory. Each keeps its
 * own way of moving and fighting (threat-aware routes, target picks, firing spots); the plan sets where it goes, what
 * it
 * may attack and whether a fight is the plan's, and the plan wins.
 * One number decides: the correlation of forces (COF) at a spot, our strength that can be there plus the turret cover
 * and
 * strongpoints there, over the enemy's force there by the force balance (CAttackBalance::GetForceAt, aircraft aside).
 * cof_attack and above attacks, cof_fight and above fights where it stands, under cof_withdraw withdraws. A move toward
 * the enemy waits till the posture has held posture_hold_sec, but an attack from the screen or from another attack and
 * a move toward safety are at once.
 * Measure, each second:
 * - Raids (enemy groups): CEnemyManager::MakeBlobs over the counted enemies (an enemy_roles type, or a commander or a
 *   mobile riot: a rush; mobile, not flying, armed against land or water, seen within horizon_sec and fading to half
 *   weight every FADE_FRAMES out of sight), each with the count bonus. A raid keeps the id of one a second ago that it
 *   shares at least half of the smaller one's members with. tE, its time to a site: the site's travel map at its spot
 *   at its fastest member's speed, less the time it has been out of sight (a lost raid closes on every site). Tracked:
 *   it reaches a site within horizon_sec (TRACK_KEEP x horizon_sec once tracked), or it is hitting our assets (a member
 *   hit our mex, constructor or factory within ATTACKER_FRAMES; a merged site's far mex too). A rush is the set piece's
 *   (CSetPiece): not in T, and the main body's target only at a strongpoint while the set piece isn't on it.
 * - Sites: our finished factories (each its own), mexes (by metal cluster), energy and our ground constructors (the
 *   commander aside; each at its job, else where it stands; joining a site within SITE_JOIN_DIST), at most max_sites
 *   (the two nearest merge, into a factory's or the more valuable one: the sites stay spread over our ground, and an
 *   outlying expansion keeps its own), and two within site_merge_dist merge too (not two factories), made again every
 *   SITE_FRAMES. Value: half the metal cost, + a mex spot's income
 *   x INCOME_SEC; a constructor its full cost + its job's (a mex it builds as much as a finished one). Each has a
 *   threat-aware travel map (CTravelMap) for our raiders' movement type: our time to it, and read at a raid's spot and
 *   speed, the raid's. Its earliest raid (rushes too), and with the phantoms in standby. Cover: the turrets covering
 *   its weakest static. Poor: cover, anchors and the called commander beat the biggest tracked raid reaching it (Bmax
 *   when none), kept down to POOR_KEEP of that; else attractive. A fire sack: a factory's site, or one with cover or
 *   anchors.
 * - Our strength at a site, interposed in time: at its post spot (outside it toward its earliest raid: anchor_leash
 *   past its static farthest out that way, or half the way left; GetOuterSpot) before that raid gets there (ours: to
 *   the site by its map and out to the spot, 0 within ANCHOR_MOVE_DIST of the spot; the raid's: its tE less the spot's
 *   hop at its speed). Those: the riots anchored to it (or at their own spot), the commander called to it, and the main
 *   body: at its fire sack while withdrawing, else at every site it interposes at (dispersed: its pickets). A site's
 *   shortfall: its force over those and its cover. With raid_factor each unit of ours (turrets too) counts x its
 *   raid_thr_mod (GetUnitPowerMod), here and in our groups' own judgments, as the raids' threat has theirs.
 * - Goals: each tracked raid (not a rush) gets a belief over the sites, P(s | r) ~ exp(goal_beta x c - tE /
 *   horizon_sec). c, its closing rate on a site: how much of a step along its heading (its members' mean velocity;
 *   GOAL_PROBE_SEC of its travel, at least GOAL_PROBE_DIST) shortens its route there by the site's map, both ends read
 *   on one snapshot (a remade map or a new fastest member doesn't fake a turn), -1..1; the straight line where the map
 *   can't read an end. Standing still (under STILL_SHARE of its speed) it closes on none, and out of sight c fades to 0
 *   over WATCH_LOST_SEC: nearness alone (goal_beta 0: the soonest site). Per site: the raid force heading for it (each
 *   raid's force x its belief, summed), and G, the share of those raids' threat heading for it.
 * - T: the tracked raids (not rushes) reaching an attractive site within TRACK_KEEP x horizon_sec. Bmax: the biggest
 *   raid seen, a peak halving every BMAX_HALF_FRAMES, never below one raider's. D, the reserve's target: margin x T
 *   less riot_cut x the plain power (GetCoverPower, no raid_thr_mod) of the anchored riots, wherever they stand, at
 *   most max_share of our raid groups' strength (no cap while outnumbered), never below the standing pickets:
 *   min_share of our raiders of the roles, rounded up to whole units.
 * Dispersal (disperse_sec): while no raid needs the main body, the defence units are pickets, spread a unit at a time
 * over the posts (the attractive sites; none: every site): each free one (the main body's, a detachment's, a gone
 * post's; not one fighting or fleeing) to the post with the fewest, the soonest raided (or phantom) first, and one (not
 * fighting) from the post with the most to that one while they are 2 apart. A post's pickets (a body of their own) are
 * its tripwire while no raid in sight (or radar; or lost under WATCH_LOST_SEC) reaches the site within horizon_sec
 * (once back, till none within TRACK_KEEP x that): they watch watch_dist outside it toward its soonest approach (the
 * phantom; at most at it). Else they wait at its post spot (towards its earliest raid). They may attack that raid once
 * it is tracked, and keep their own escape; they count at the site if interposed in time. A tracked raid (not a rush)
 * needs the main body when, at the attractive site it reaches soonest, its pickets (those interposed in time; while one
 * main body, the whole units it would get if the defenders were dealt out now, no more than the main body has there in
 * time) with the site's cover, anchors and commander have COF under cof_fight against it: then the units are one main
 * body (below), at once, till no raid has needed it for disperse_sec (< 0: one main body always) and the main body is
 * screening with no detachment out.
 * The main body (the defence groups of body 0; its core: the strongest cluster within CORE_DIST; the rest are on their
 * way and join an attack only once there):
 * - Withdraw, at once when COF at the core is under cof_withdraw: to the fire sack it reaches before every raid with
 *   the best COF with it counted (none: the nearest), kept till it is overrun there (the core in it, still under
 *   cof_withdraw), then the next. It holds there, its escape off while the sack holds cof_withdraw, till the screen
 *   point holds cof_fight.
 * - Attack: a raid in sight (the current one: out of sight too, till it is forgotten or a raid in sight that it may
 *   attack hits our assets), tracked, no detachment's, whose
 *   spot the core reaches within horizon_sec (the current one: TRACK_KEEP x that, not dropped at the edge), where COF
 *   with us counted reaches cof_fight if it is engaged at a strongpoint (in turret range, or within its range of an
 *   anchored riot or the called commander) or hitting our assets (fixed on them), else cof_attack. Those first, then
 *   the one that reaches an attractive site soonest; kept while it holds cof_fight. It heads for the post spot of the
 *   site the raid reaches soonest when it is that site's earliest raid and the core interposes there in time (between
 *   the raid and our statics), else for our static nearest the raid, the one the raid hits next, to meet it there: a
 *   chase of the raid's spot never catches a raid as fast as we are. Not one the strongpoints there beat on their own
 *   (COF without us of cof_fight; the current one: cof_attack) while it isn't hitting our assets: the called commander
 *   is a riot of its own, and nobody crowds it, but a raid hitting our assets shows they don't hold it. A rush: only
 *   engaged, while the set piece isn't on it.
 * - Screen, else (against the raids, not rushes; while none is tracked, standby: against phantoms, one per approach
 *   into our ground at Bmax): the spot whose worst urgency over the attractive sites not conceded is least. Urgency:
 *   our time from it to a site less the earliest raid's, + interdict_sec (we must be there that much first), x the
 *   site's weight when late, / it when early, so the weight always raises it. Weight: the site's value x (1 +
 *   goal_weight x G x how surely the main body wins there against the raid force heading for it, 0 at cof_withdraw to
 *   1 at cof_fight): it leans to the sites the raids head for, where it would win. Spots: the sites (in standby their
 *   post spots, outside them), a quarter and half of the way from the 3 attractive sites each of the 2 soonest raids
 *   reaches first towards it, and each raid's likeliest goal's post spot facing it, each stepped into a turret's range
 *   when just outside it. Safe: where the main body holds cof_withdraw (the force balance counts a raid from up to 10 s
 *   out, its own margin; under it the main body withdraws at once), and a fire sack it reaches before every raid. A
 *   site no safe spot gets to first is conceded; none held: the best fire sack. Kept unless another beats it by
 *   SCREEN_SWITCH_SEC for posture_hold_sec.
 * - Detachments: another raid the main body could attack (in reach, cof_attack in the open), the biggest first, gets
 *   units of the core, the nearest it first, till they hold cof_attack against it, while the rest keeps its posture at
 *   cof_fight; it meets and keeps after its raid as the main body does, and rejoins once its raid is gone (or out of
 *   sight while another raid in sight hits our assets), it no longer holds cof_fight or it has no group left; its
 *   groups walk to the main body's core first.
 * - Orders (CRaidDefendTask::SetOrder): the goal, the raid it may attack, a fight the plan ordered (an attack, the hold
 *   at a fire sack that holds cof_withdraw: its own escape off), and the boost: the strength the plan counts at the
 *   goal over its own (within FIGHT_RADIUS; changed with the posture or by BOOST_CHANGE), a third source in
 *   CMilitaryManager::GetCommitBoost.
 * - Lead (lead_sec): our raiders and the anchored riots head where a moving raider will be by the time they get there,
 *   at most lead_sec ahead of it, not where it is (CEnemyInfo::GetInterceptPos): a group's route to a raid out of
 *   sight, and a unit out of range of its target fights its way there (a riot within its range of its spot).
 * Strongpoints:
 * - Anchors: the solo hunters spread over the sites (the solo hunt ends only at its max_sec while raid defence is on).
 *   Calm (riot_release_sec of T under riot_release_raiders raiders, no rush on our ground, not outnumbered): the riots
 *   past riot_keep join the army, those at the sites a raid reaches latest first (one with a target once its fight is
 *   over); a new riot anchors as before, and leaves too while it stays calm. Short: a site its turrets, riots and the
 *   called commander don't hold against the biggest raid that reaches it (Bmax when none). A new hunter goes to the
 *   best site: one with no riot where a constructor works out of turret cover first, then a short one, then one with no
 *   riot and no turret cover, then the fewest riots, then the nearest the front (the soonest its earliest raid, or a
 *   phantom at our line's chokes, gets there). In those counts a riot, and the called commander, is at every site
 *   within riot_spread_dist of its own, so riots don't stand side by side at neighbouring sites. An anchored one goes
 *   there too when that is a better tier (riotless bare constructor, short, riotless and uncovered) than its own judged
 *   without it, or as good, short, and its own has 2 riots more; else it stays, whatever the odds there: it doesn't
 *   follow the raids from site to site. One riot answers a tier: the rest spread by need and count. It interposes
 *   rather than chases: half its range outside its site toward the site's earliest raid (a phantom in standby), past
 *   its static farthest out that way (at most half the way left), shifting as the raid moves (past anchor_move_dist; no
 *   raid: the site); it waits there with no target (quota.solo_hunt's parking) and hunts only within riot_leash x its
 *   range of that spot. When the spot moves it walks straight toward halfway from its site to that raid till its route
 *   there comes (move_at_once). It decides each second, as a raid group does, and at once when its spot moves (others
 *   of its kind every 16 updates). Guard slots win (they pull an anchored hunter, and a new one takes a free slot
 *   first) except while a raid is on (IsRaidOn).
 * - Commander: called to a site with a shortfall of at least one raider that a raid reaches within horizon_sec if it
 *   interposes there in time, or else gets to the site before the raid (those it interposes at first, then the
 *   factory's, then the biggest shortfall x (1 + goal_weight x G)), and can reach the site's spot or else the site;
 *   released once the shortfall without it is under one raider, or no raid comes within TRACK_KEEP x horizon_sec, for
 *   CALL_RELEASE_FRAMES, so it stays through a raid's feints (at once when another site needs it, or both its spots
 *   are out of its reach), and not called again for posture_hold_sec after (unless another site took it). There it
 *   builds the factory's turret, fights at home, or stands at its spot between the raid and our static nearest it (as
 *   an anchored riot, by its own range; else the site; CBuilderManager).
 * - Fortification: a factory with a shortfall of at least one raider that a raid reaches within horizon_sec gets a
 *   turret at its edge facing that raid, if the constructors can build it before the raid (each for the time it has
 *   there); once started it is finished. The constructors that get there in time are pulled, nearest first, till it
 *   builds in strongpoint_build_sec.
 * Recruitment: tier 1 (MakeTask) a new raider while R < RECRUIT_SHORT x D; tier 2 after TIER2_FRAMES: calm raid groups,
 * and calm raider guards while a raid is on, nearest the main body first, within horizon_sec + the time R has been
 * short
 * of their travel (any distance while outnumbered); release immunity is off while a raid is on. Release while
 * R > D / RELEASE_RATIO for RELEASE_FRAMES: calm groups on their way first, never below D.
 * Siege (an early raider rush on our base): E, the threat of known enemy raiders and scouts seen within siege_lost_sec,
 * per player of the ally team, against our armed mobiles' power. Outnumbered (and the raiders' threat at least
 * siege_min x the strongest one seen; held siege_hold_sec): D is uncapped, porcupine.prevent is siege_prevent till
 * siege_prevent_sec after. What factories build is never changed. Enemy mobiles within siege_zero_dist of our factories
 * have thr_mod 0 for target picks (GetFreeThreatAt).
 * The window: the plan runs until the ally team's finished mexes reach mex_share of the map's spots; then every group
 * is
 * released for good. Logs: RAIDDEF state every 10 s while there is something to show, with pair (the best pair of
 * screen spots' gain over one: a split's worth); posture, detachment, anchor, call, recruit and release lines; goal (a
 * raid's likeliest goal changed), late (a raid's first hit on our assets, and how far off we were), hold (why the
 * screening main body doesn't attack a raid hitting us); a loss line for each mex, constructor or factory lost
 * (LogLoss); RAIDDEF minute.
 */
class CRaidDefence {
public:
	struct SConfig {
		bool isEnabled = false;
		bool isRaidFactor = false;  // raid_factor: our units count x their raid_thr_mod (GetUnitPowerMod)
		bool isInterposeFirst = false;  // interpose_first: a group attacks its raid only once at its goal (or in contact)
		bool isMoveAtOnce = false;  // move_at_once: a group walks straight at a new goal while its route is planned
		CCircuitDef::RoleM roleMask = CCircuitDef::RoleMask::RAIDER;  // roles: our main roles that defend
		CCircuitDef::RoleM enemyRoleMask = CCircuitDef::RoleMask::RAIDER;  // enemy_roles: the enemies counted in T
		CCircuitDef* blipDef = nullptr;  // blip_as: a fast unknown ground blip counts as this till seen; "": off
		float blipSpeed = 88.f;  // blip_speed (elmos/s): ZK raiders go 90 and up, constructors 87 at most
		float mexShare = 0.33f;  // off for good once the ally team's finished mexes reach this share of the spots
		float margin = 0.66f;
		float maxShare = 0.66f;
		float minShare = 0.2f;  // standing pickets: the reserve never below this share of our raiders
		float riotCut = 0.5f;  // riot_cut: this share of the anchored riots' plain power comes off D
		int riotCalmFrames = FRAMES_PER_SEC * 45;  // riot_release_sec: calm this long frees riots; 0 = never
		float riotCalmRaiders = 1.f;  // riot_release_raiders
		int riotKeep = 1;  // riot_keep: riots never freed
		float cofAttack = 0.66f;
		float cofFight = 0.5f;
		float cofWithdraw = 0.33f;
		int holdFrames = FRAMES_PER_SEC * 2;  // posture_hold_sec
		float anchorLeash = 460.f;
		float repathDist = 100.f;  // repath_dist: a defence group's goal moved this far: it decides and routes again
		float anchorMoveDist = 100.f;  // anchor_move_dist: an anchored riot's spot moves once it shifts this far
		float riotLeash = 0.5f;  // riot_leash: an anchored riot hunts only within this x its range of its spot
		// riot_spread_dist: riots pick sites counting a riot, and the called commander, at every site this near its own
		float riotSpreadDist = 480.f;
		float watchDist = 460.f;  // watch_dist: a quiet site's pickets stand this far out toward its approach
		float horizonSec = 15.f;  // how far ahead the plan looks, in a raid's travel
		float goalBeta = 4.f;  // goal_beta: how sharply a raid's belief favours the site it heads for; 0: the soonest
		float goalWeight = 3.f;  // goal_weight: a site's raid share (where we win) raises its screen and call weight
		float interdictSec = 1.f;  // interdict_sec: the screen counts a site covered only this much before the raid
		float leadSec = 4.f;  // lead_sec: our raiders and riots head where a moving raider will be, at most this far ahead
		float leadFullSec = 2.f;  // lead_full_sec: ... all of that lead while our travel time to it is at most this
		float leadNoneSec = 6.f;  // lead_none_sec: ... none from this on (straight at it), smoothly between; <= full: off
		float buildSec = 10.f;  // strongpoint_build_sec: constructors pulled till the factory's turret builds this fast
		size_t maxSites = 12;  // past this the two nearest sites merge; each site's travel map is a whole-map search
		float siteMergeDist = 360.f;  // site_merge_dist: two sites this near merge however few (not two factories)
		int disperseFrames = FRAMES_PER_SEC * 5;  // disperse_sec: pickets again once no raid has needed the main body
		// this long; < 0: never, one main body always
		// Siege
		float siegeMin = 2.f;  // E counts once the raiders' threat reaches this many of the strongest one
		int siegeHoldFrames = FRAMES_PER_SEC * 10;  // siege_hold_sec: outnumbered holds this long after it last held
		float siegePrevent = 1.f;  // porcupine.prevent while outnumbered ...
		int siegePreventFrames = FRAMES_PER_SEC * 30;  // siege_prevent_sec: ... and this long after
		float siegeZeroDist = 460.f;  // an enemy mobile this near our factory has thr_mod 0 for target picks; a
		// constructor on the factory's turret doesn't flee within it of the job
		int siegeLostFrames = FRAMES_PER_SEC * 30;  // siege_lost_sec: E forgets a raider out of sight this long
	};
	enum class Posture: char {SCREEN, WITHDRAW, ATTACK};
	// The plan's order to one defence group, each second (CRaidDefendTask::SetOrder)
	struct SOrder {
		springai::AIFloat3 goal = -RgtVector;  // where it waits or heads; invalid: where it stands
		int body = 0;  // whom it merges with: 0 the main body, a raid's id its detachment, PicketBody a post's pickets
		int raidId = -1;  // the raid whose members it may attack; -1: only what it is in contact with
		bool isFight = false;  // a fight the plan ordered: its own escape is off
		float boost = 1.f;  // its strength's multiplier within FIGHT_RADIUS of goal (GetCommitBoost)
	};
	// A post's pickets (dispersed): a body of their own per site, below 0 (site ids start at 1)
	static int PicketBody(int siteId) { return -siteId; }
	static bool IsPicketBody(int body) { return body < 0; }
	static constexpr float FIGHT_RADIUS = 600.f;
	// An enemy group, tracked across seconds; a phantom (no members) stands at an approach
	struct SRaid {
		int id = -1;
		springai::AIFloat3 pos;  // its seed
		float threat = 0.f;  // x raid_thr_mod, with the count bonus (T, Bmax)
		float force = 0.f;  // the force balance's enemy force at its spot
		float speed = 0.f;  // its fastest member's, elmos per second
		float range = 0.f;  // its longest weapon range
		springai::AIFloat3 vel;  // its members' mean velocity, elmos per second
		float unseenSec = 0.f;  // since the freshest of its members was in sight or radar
		bool isRush = false;  // a commander or a mobile riot among them
		bool isTracked = false;  // it reaches a site within horizon_sec (TRACK_KEEP x once tracked)
		std::vector<ICoreUnit::Id> members;  // ascending
		std::vector<float> siteSec;  // tE to each site (the sites' order)
		std::vector<float> goal;  // P(s | r): its belief over the sites (their order); empty: none (untracked, a rush)
		// For the logs: when it was first tracked, its time then to the site it reached soonest and our nearest
		// group's, when the main body or a detachment first attacked it; its likeliest goal by its belief, by its
		// bearing and the soonest (site ids) as last logged
		struct SHistory {
			int trackFrame = -1;
			int siteId = -1;
			float raidSec = 0.f;
			float ourSec = 0.f;
			int attackFrame = -1;
			int goalIds[3] = {-1, -1, -1};
		} hist;
	};

	CRaidDefence(CCircuitAI* circuit, const SConfig& cfg);
	~CRaidDefence();

	const SConfig& GetConfig() const { return cfg; }
	bool IsEnabled() const { return cfg.isEnabled; }
	// Enabled, and the window still open (the ally team's mexes haven't reached mex_share yet)
	bool IsOn() const { return cfg.isEnabled && !isOver; }
	// A raid is on (T > 0, or outnumbered): tier 2 takes calm raider guards, and the plan keeps its units from guard
	// slots. Else guard slots win: they may pull the reserve's units and anchored hunters
	bool IsRaidOn() const { return IsOn() && ((threatT > 0.f) || siege.isOutnumbered); }
	// A tracked raid (not a rush) within protect's zone of pos: a raider there doesn't leave for a guard slot
	bool IsRaidNear(const springai::AIFloat3& pos) const;
	// A main role of ours that defends (matched as guard.roles: its own name or the role it acts as); not a flyer, nor
	// a scout
	bool IsRole(const CCircuitDef* cdef) const;
	// The ally team's territory, or our held ground once the choke map is ready
	bool IsOurGround(const springai::AIFloat3& pos) const;

	void Update();  // once a second
	void Log();  // RAIDDEF minute, once a minute

	// Events (CMilitaryManager): our units hit or lost, enemies we killed
	static bool IsAsset(const CCircuitDef* cdef);  // a mex, constructor or factory (not the commander)
	void OnUnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker);
	void OnUnitDestroyed(CCircuitUnit* unit, CEnemyInfo* attacker);
	void OnEnemyKilled(const CEnemyInfo* enemy, int attackerId);
	// It hit one of our mexes, constructors or factories within the last ATTACKER_FRAMES
	bool IsRecentAttacker(ICoreUnit::Id id, int frame) const;
	// What our unit's power counts for, in the plan and in its groups' judgments: x its raid_thr_mod with raid_factor
	// (how good it is against raiders, the enemy's side of which the raids' threat already has), else 1
	float GetUnitPowerMod(const CCircuitDef* cdef) const { return cfg.isRaidFactor ? cdef->GetRaidThrMod() : 1.f; }

	// Siege, each second while on (see above)
	struct SSiege {
		float enemy = 0.f;  // E: per player of the ally team
		float mobile = 0.f;  // our armed mobiles' power, commanders aside
		bool isOutnumbered = false;  // E > mobile
	};
	const SSiege& GetSiege() const { return siege; }
	// siege_zero_dist: the threat at pos (as unit sees it) of the enemy mobiles that near our factories this second,
	// which have thr_mod 0 for target picks; a pick takes it off the threat it reads
	float GetFreeThreatAt(CCircuitUnit* unit, const springai::AIFloat3& pos) const;
	// porcupine.prevent is siege_prevent while outnumbered and siege_prevent_sec after
	bool IsPreventCut(int frame) const {
		return (outnumberedFrame >= 0) && (frame - outnumberedFrame <= cfg.siegePreventFrames);
	}

	// quota.set_piece: the raids this second; a rush in sight on our ground; the reserve short of D
	const std::vector<SRaid>& GetRaids() const { return raids; }
	bool IsRushOn() const;
	bool IsShort() const { return IsOn() && (shortFrame >= 0); }
	bool IsRaidMember(int raidId, ICoreUnit::Id enemyId) const;
	bool IsTrackedMember(ICoreUnit::Id enemyId) const;  // a member of a tracked raid (not a rush)

	// Tier 1 (CMilitaryManager::DefaultMakeTask, after guard slots): while the reserve is short, a new raider of the
	// roles joins the main body; beside a raid (isRaidNear), even a full reserve takes it. nullptr: not wanted
	IFighterTask* MakeTask(CCircuitUnit* unit, bool isRaidNear = false);
	// Where a unit of ours at from, at speed, heads for a moving enemy (lead_sec, faded by lead_full_sec .. lead_none_sec)
	springai::AIFloat3 GetLeadPos(const CEnemyInfo* enemy, const springai::AIFloat3& from, float speed) const;
	// The fire sacks: the builder flee's extra spots, a defence group's escape
	void FillFleeSpots(F3Vec& out) const;
	// A solo hunter's (quota.solo_hunt)
	struct SAnchor {
		int siteId = -1;
		springai::AIFloat3 spot = -RgtVector;  // where it waits, and the centre of its hunt (riot_leash x its range)
		springai::AIFloat3 dash = -RgtVector;  // halfway from its site to the raid the spot faces (move_at_once)
	};
	const SAnchor* FindAnchor(const CCircuitUnit* hunter) const;  // nullptr: not anchored (no spot yet)
	// The commander the plan has called (CBuilderManager::IsSiegeCall)
	bool IsCalled(const CCircuitUnit* comm) const;
	// Where it is called: its site's spot (-RgtVector: none), and the site's factory (outFactory; nullptr: none)
	springai::AIFloat3 GetCallSpot(CCircuitUnit*& outFactory) const;

private:
	static constexpr float FADE_FRAMES = FRAMES_PER_SEC * 15.f;
	static constexpr float BMAX_HALF_FRAMES = FRAMES_PER_SEC * 60.f;
	static constexpr float POOR_KEEP = 0.8f;
	static constexpr float TRACK_KEEP = 1.5f;  // a tracked raid stays tracked out to this x horizon_sec
	static constexpr float INCOME_SEC = 60.f;
	static constexpr float COST_SHARE = 0.5f;
	static constexpr int ATTACKER_FRAMES = FRAMES_PER_SEC * 5;
	static constexpr int COVER_FRAMES = FRAMES_PER_SEC;  // the turret list's interval
	static constexpr int STATE_LOG_FRAMES = FRAMES_PER_SEC * 10;
	static constexpr int SITE_FRAMES = FRAMES_PER_SEC * 2;  // a new mex or a constructor's new job counts this soon
	static constexpr float SITE_JOIN_DIST = 600.f;  // energy this near a site joins it
	static constexpr float SITE_KEEP_DIST = 400.f;  // a new site this near an old one is that one (id, map, poor mark)
	static constexpr int MAP_FRAMES = FRAMES_PER_SEC * 3;  // a site's travel map is made again this often
	static constexpr float MAP_MOVE_DIST = 100.f;  // ... or once its site moved this far
	static constexpr size_t MAX_APPROACHES = 6;
	static constexpr float CORE_DIST = 600.f;  // a group this near the core's seed group is in the core
	static constexpr float SCREEN_SWITCH_SEC = 2.f;
	static constexpr float COVER_STEP_DIST = 300.f;  // a spot this far outside a turret's range steps inside it ...
	static constexpr float COVER_STEP = 0.6f;  // ... to this x its range from the turret
	static constexpr float ENGAGED_SLACK = 100.f;  // a raid within an anchor's range + this is engaged
	static constexpr float ANCHOR_MOVE_DIST = 150.f;  // within this of its spot an anchored riot counts as there
	static constexpr int CALL_RELEASE_FRAMES = FRAMES_PER_SEC * 10;  // a called commander covered this long goes back
	static constexpr float WATCH_LOST_SEC = 5.f;  // a raid lost from sight this long no longer keeps pickets off watch
	static constexpr float GOAL_PROBE_SEC = 3.f;  // a raid's closing rate on a site: over this much of its travel ...
	static constexpr float GOAL_PROBE_DIST = 300.f;  // ... at least this far
	static constexpr float STILL_SHARE = 0.1f;  // a raid under this share of its speed stands still: it closes on none
	static constexpr float BOOST_CHANGE = 0.1f;
	static constexpr float REP_SWITCH = 1.5f;  // the site maps' movement type changes once another outnumbers it this much
	static constexpr float RECRUIT_SHORT = 0.8f;
	static constexpr int TIER2_FRAMES = FRAMES_PER_SEC * 2;
	static constexpr float WHOLE_GROUP_MOD = 1.5f;
	static constexpr float RELEASE_RATIO = 0.7f;
	static constexpr int RELEASE_FRAMES = FRAMES_PER_SEC * 5;
	static constexpr int RELEASE_IMMUNE_FRAMES = FRAMES_PER_SEC * 30;

	struct SCounted;
	// Statics of ours to defend
	struct SSite {
		int id = -1;
		springai::AIFloat3 pos;
		float value = 0.f;  // metal
		ICoreUnit::Id factoryId = -1;  // a factory's site; -1: mexes and energy
		std::vector<std::pair<ICoreUnit::Id, springai::AIFloat3>> statics;
		float cover = 0.f;  // at its weakest static
		float anchors = 0.f;  // the riots anchored there, interposed in time (IsInterposed)
		float comm = 0.f;  // the commander called there, interposed in time
		float main = 0.f;  // the main body: at its fire sack while withdrawing, else wherever it interposes in time
		float force = 0.f;  // the enemy's (GetForceAt)
		float biggest = 0.f;  // the biggest tracked raid's force that reaches it within horizon_sec; none: Bmax
		float goalForce = 0.f;  // the raid force heading for it: the tracked raids' force x their belief in it, summed
		float goalShare = 0.f;  // the share of the tracked raids' threat heading for it, 0..1
		bool isBareBuilder = false;  // a constructor of ours there is out of turret cover
		float early = std::numeric_limits<float>::max();  // the earliest raid's tE (rushes too), and its spot
		springai::AIFloat3 earlyPos = -RgtVector;
		float earlyAny = std::numeric_limits<float>::max();  // ... with the phantoms in standby
		springai::AIFloat3 earlyAnyPos = -RgtVector;
		springai::AIFloat3 post = -RgtVector;  // its post spot (GetPostSpot): outside it toward its earliest raid
		float postEarly = std::numeric_limits<float>::max();  // the earliest raid's time to the post spot
		springai::AIFloat3 watch = -RgtVector;  // its pickets' spot: while isWatch, watch_dist out toward its approach
		bool isWatch = false;  // no raid in sight comes to it: its pickets watch its approach
		bool isPoor = false;
		bool IsSack() const { return (factoryId >= 0) || (cover + anchors > 0.f); }
		float GetShortfall() const { return force - cover - anchors - comm - main; }
		float GetCof(float strength) const { return (strength + cover + anchors + comm) / std::max(force, THREAT_MIN); }
		CTravelMap map;  // threat-aware travel to it, for our raiders' movement type
	};
	// The main body or a detachment
	struct SBody {
		Posture posture = Posture::SCREEN;
		int postureFrame = 0;
		int raidId = -1;  // its target
		springai::AIFloat3 goal = -RgtVector;  // the screen point, a fire sack, or its target's spot
		springai::AIFloat3 pos = -RgtVector;  // its core's seed group; invalid: no core
		float strength = 0.f;  // its core's
		float pace = 0.f;  // its core's slowest, elmos per second
		int siteId = -1;  // its fire sack (withdraw)
		springai::AIFloat3 cand = -RgtVector;  // a better screen point since candFrame
		int candFrame = -1;
		float boostTotal = 0.f;  // the strength present at its goal, kept within BOOST_CHANGE
		Posture boostPosture = Posture::SCREEN;
	};
	// A defence group this second
	struct SGroup {
		CRaidDefendTask* task;
		springai::AIFloat3 pos;
		float strength;
		int body;
		bool isFleeing;
		bool isCore;
	};
	struct STurret {
		springai::AIFloat3 pos;
		float range;
		float power;
	};
	struct SCall {
		ICoreUnit::Id commId = -1;
		SAnchor post;  // its site, and its spot there
		int coveredFrame = -1;  // the shortfall covered without it (or no raid) since
		int releaseFrame = -1;  // released then: not called again for posture_hold_sec
	};

	// Measure
	void CheckWindow(int frame);
	void ScanRaiders();  // the counts, and rep: one of our raiders' most common movement type (none yet: the commander)
	bool IsScout(const CCircuitDef* cdef) const;  // a scout by its main role
	void UpdateCover(int frame);  // the turret list
	void UpdateSites(int frame);
	void UpdateBlips();  // the unknown ground blips that have gone faster than blip_speed, till their type is known
	const CCircuitDef* GetGuessDef(const CEnemyUnit* e) const;  // its type, or blip_as for such a blip
	float GetGuessThreat(const CEnemyUnit* e) const;  // the same for its threat (its type's damage)
	void CollectEnemies(int frame, std::vector<SCounted>& out);
	void UpdateRaids(int frame, const std::vector<SCounted>& counted);
	void MeasureRaid(SRaid& r) const;  // its tE to each site, and tracked
	void UpdatePhantoms();
	void UpdateSiege(int frame);
	void CollectGroups(int frame);
	void FindCore(SBody& body, int bodyId);
	void MeasureSites();
	void MeasureGoals();  // each tracked raid's belief (SRaid::goal), and each site's goalForce and goalShare
	// c, how much of a step along the raid's heading shortens its route to the site, -1..1: by the site's map, else (or
	// isStraight) the straight line; 0 standing still, fading out of sight
	float GetClosing(const SSite& s, const SRaid& r, bool isStraight) const;
	// How surely strength wins at the site against the raid force heading for it: 0 at cof_withdraw, 1 at cof_fight
	float GetWinShare(const SSite& s, float strength) const;
	void UpdateNeed();  // T and D

	// Time and strength
	float GetSec(const SSite& site, const springai::AIFloat3& pos, float speed) const;  // its map, else straight
	// Seconds from pos to spot at speed: the map of the site nearest spot, then the hop
	float GetSecTo(const springai::AIFloat3& pos, float speed, const springai::AIFloat3& spot) const;
	float GetArriveSec(const SSite& site, CCircuitUnit* unit) const;  // 0 there already (1.5 x anchor_leash)
	float GetArriveSec(const SSite& site, const springai::AIFloat3& pos, float speed) const;  // ... from pos
	bool IsInTime(const SSite& site, CCircuitUnit* unit, float earliest) const {
		return GetArriveSec(site, unit) <= earliest;
	}
	// Interposed: at the site's post spot, between it and its earliest raid, before that raid gets there
	float GetInterposeSec(const SSite& site, const springai::AIFloat3& pos, float speed) const;
	bool IsInterposed(const SSite& site, const springai::AIFloat3& pos, float speed) const {
		return GetInterposeSec(site, pos, speed) <= site.postEarly;
	}
	bool IsInterposed(const SSite& site, CCircuitUnit* unit) const;
	float GetOurPower(CAllyUnit* unit) const;  // IFighterTask::GetCoverPower x GetUnitPowerMod
	float GetDefencePower(const ISquadTask* group) const;  // its GetSafeThreat, a raid group's x GetUnitPowerMod
	// The unit's power if it interposes in time, or is at spot already (an anchored riot's or the called commander's own)
	float GetPowerInTime(const SSite& site, ICoreUnit::Id id, const springai::AIFloat3& spot) const;
	void NoteTracked(int frame);  // the loss log's history of a raid first tracked
	float GetGroupSec(const SSite& site) const;  // our nearest defence group's time to it, at our raiders' speed
	// The earliest of these raids (rushes too if isRush) at the site, outRaid that one; NONE_SEC: none
	float GetEarliest(const std::vector<SRaid>& list, size_t site, bool isRush, const SRaid** outRaid = nullptr) const;
	float GetSoonestAttractive(const SRaid& r) const;  // its tE to the attractive site it reaches soonest
	float GetCoverAt(const springai::AIFloat3& pos) const;
	float GetForceAt(const springai::AIFloat3& pos) const;
	float GetAnchorsNear(const springai::AIFloat3& pos, float radius) const;
	float GetCofAt(float strength, const springai::AIFloat3& pos) const;
	float GetRaidStrength() const;  // our raid and defence groups' GetSafeThreat summed
	const SRaid* FindRaid(int id) const;
	const SRaid* FindRaidOf(ICoreUnit::Id enemyId) const;  // the raid it is a member of; nullptr: none
	int FindSite(int id) const;  // its index; -1: none
	// The nearest site of list to pos that passes isOk, its index; -1: none
	template<typename IsOk> static int FindNearestSite(const std::vector<SSite>& list, const springai::AIFloat3& pos,
			IsOk isOk);

	// The main body
	bool IsTarget(const SRaid& r, bool isCurrent = false) const;  // isCurrent: kept out of sight till forgotten
	bool IsEngaged(const SRaid& r) const;
	bool IsHitting(const SRaid& r) const;  // a member hit our mex, constructor or factory within ATTACKER_FRAMES
	// Where an attack meets the raid: our static nearest it, the one it hits next (alive); none: its spot
	springai::AIFloat3 GetRaidGoal(const SBody& b, const SRaid& r) const;
	springai::AIFloat3 GetNearestStatic(const SSite& s, const springai::AIFloat3& pos) const;  // alive; -RgtVector: none
	// COF of strength at the raid reaches cof_fight if it is current, engaged at a strongpoint or hitting our assets,
	// else cof_attack
	bool IsBeaten(const SRaid& r, float strength, bool isCurrent) const;
	// Its core gets to the raid's spot within horizon_sec (the current raid: TRACK_KEEP x that)
	bool IsInReach(const SBody& b, const SRaid& r, bool isCurrent) const;
	const SRaid* PickTarget(const SBody& b, int frame) const;  // the main body's attack; nullptr: none
	bool MayAttack(const SBody& b, const SRaid& r, bool isCurrent) const;  // in reach, beaten, no detachment's
	bool IsHitByOther(const SBody& b, const SRaid& r) const;  // a raid but r that b may attack hits our assets
	void UpdateMainBody(int frame);
	void SetPosture(SBody& body, Posture posture, int raidId, const springai::AIFloat3& goal, int frame);
	void NoteAttack(int raidId, int frame);  // the raid's first attack (the loss log)
	springai::AIFloat3 GetHome() const;
	int PickSack(const SBody& b, int skip = -1) const;  // the site index (not skip); -1: none
	springai::AIFloat3 StepIntoCover(const springai::AIFloat3& pos) const;
	springai::AIFloat3 PickScreen(SBody& b, int frame);
	void UpdateDetachments(int frame);
	void OrderGroups();
	void UpdateBoost(SBody& b, int bodyId);

	// Dispersal
	std::vector<int> GetPosts() const;  // the site indices pickets spread over: the attractive sites; none: every site
	void UpdateMode(int frame);  // dispersed or one main body
	void UpdatePickets();
	SOrder GetPicketOrder(size_t site) const;
	// The strength of the body's groups (not fleeing) interposed in time at the site: its pickets', or the main body's
	float GetBodyAt(const SSite& site, int body) const;
	// Its post: between it and the raid that reaches it soonest (in standby: the phantom)
	springai::AIFloat3 GetPostSpot(const SSite& s) const;
	// Outside the site toward front: dist past its static farthest out along the line from the site to front, at most
	// frac of the way left from there to front (at that static when front is no farther out)
	springai::AIFloat3 GetOuterSpot(const SSite& s, const springai::AIFloat3& front, float dist, float frac) const;

	// Strongpoints
	void UpdateAnchors();
	void ReleaseRiots(const std::set<ICoreUnit::Id>& hunters);
	bool UpdateAnchor(SAnchor& a, float range) const;  // true: the spot moved
	void UpdateCall(int frame);
	CCircuitUnit* GetCommander() const;  // our first commander with a flee state (GetComms holds constructors too)
	void UpdateFortify();

	// Reserve
	void UpdateReserve(int frame);
	void Recruit(int frame);  // tier 2
	void Release(int frame);
	void ReleaseAll(int frame);
	void ReleaseGroup(CRaidDefendTask* group, int frame);
	CRaidDefendTask* NewGroup(const SOrder& order);
	void MoveUnits(const std::vector<CCircuitUnit*>& units, const SOrder& order);  // into a new group
	std::vector<CCircuitUnit*> TakeUnits(ISquadTask* group, const springai::AIFloat3& pos, float need, float wholeMod,
			float& outStrength) const;
	bool IsReleased(const CCircuitUnit* unit, int frame) const;  // released within RELEASE_IMMUNE_FRAMES
	static bool IsCalm(const ISquadTask* group, int frame);  // no target, not fleeing, not committed

	void LogState(int frame);
	void LogLoss(CCircuitUnit* unit, const CEnemyInfo* attacker) const;  // RAIDDEF loss: why we didn't get there first
	void LogGoal(SRaid& r) const;  // RAIDDEF goal: its likeliest goal, by belief, bearing and soonest, when one changes
	void LogLate(CCircuitUnit* unit, const CEnemyInfo* attacker) const;  // RAIDDEF late: a raid's first hit, our lag
	void LogHold(const SBody& b) const;  // RAIDDEF hold: why the screening main body doesn't attack a raid hitting us

	CCircuitAI* circuit;
	SConfig cfg;
	bool isOver;  // the window closed

	float threatT;
	float threatBmax;
	float oneRaider;  // the most threat one counted raider has shown, with its count weight
	float needD;
	float floorD;  // standing pickets: min_share of our raiders, in whole units
	float riotsD;  // riot_cut x the anchored riots' plain power, off D
	float reserveR;  // our defence groups' strength
	unsigned int raiderCount;  // our raiders of the roles, whatever their task
	float raiderPower;  // ... their GetOurPower summed
	unsigned int defendingCount;  // ... of them in defence groups
	float oneOurs;  // one of our raiders' strength: the reserve's mean per defending unit (none: of our raiders)
	CCircuitUnit* rep;  // ScanRaiders'
	int repMobileId;  // its movement type, kept (REP_SWITCH)
	float repSpeed;
	float repRange;

	int nextRaidId;
	std::vector<SRaid> raids;  // threat descending
	std::vector<SRaid> phantoms;  // one per approach
	bool isStandby;  // no tracked raid (rushes aside): the screen is against the phantoms

	int coverFrame;
	std::vector<STurret> turrets;
	int siteFrame;
	int nextSiteId;
	std::vector<SSite> sites;

	std::vector<SGroup> groups;  // this second's
	bool isDispersed;  // pickets, not one main body
	int concentrateFrame;  // the last frame a raid needed the main body; -1: none yet
	SBody main;
	std::map<int, SBody> detachments;  // raid id -> its detachment
	std::map<ICoreUnit::Id, SAnchor> anchors;  // solo hunter unit id -> its anchor
	SCall call;
	float pairGain;  // the best pair of screen spots' gain over the best one, in seconds (debug: the split's worth)

	std::set<ICoreUnit::Id> blips;  // unknown radar blips counted as blip_as (UpdateBlips)
	std::unordered_map<ICoreUnit::Id, int> attackers;  // enemy id -> the frame it last hit one of our assets
	SSiege siege;
	std::vector<ICoreUnit::Id> freeEnemies;  // the enemy mobiles by our factories, this second (GetFreeThreatAt)
	float oneSiege;  // the most threat one counted enemy has shown (siege_min)
	int outnumberedFrame;  // the last frame the outnumbered test passed; -1: never
	int stateLogFrame;
	int shortFrame;  // R < RECRUIT_SHORT x D since this frame; -1: not short
	int surplusFrame;  // R > D / RELEASE_RATIO since this frame; -1: no surplus
	int calmFrame;  // calm (ReleaseRiots) since this frame; -1: not calm
	std::unordered_map<ICoreUnit::Id, int> releasedFrames;  // unit id -> the frame it was released

	// RAIDDEF minute
	float lostMetal;  // our assets killed by counted enemy roles
	float defendKills;  // enemy raider metal killed by defence groups
	float raidKills;  // metal killed by raid groups off our ground
	float groundKills;  // enemy raider metal killed on our ground by anything of ours (turrets, riots, commander too)
	float shareSum;  // the share of our raid-role units in defence groups, summed per second
	int shareSamples;
};

} // namespace circuit

#endif // SRC_CIRCUIT_MODULE_RAIDDEFENCE_H_
