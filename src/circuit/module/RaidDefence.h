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
 * and strongpoints there, over the enemy's force there by the force balance (CAttackBalance::GetForceAt, aircraft
 * aside). A converge goes in to cof_attack and keeps at cof_fight.
 * Measure, each second:
 * - Raids (enemy groups): CEnemyManager::MakeBlobs over the counted enemies (an enemy_roles type, or a commander or a
 *   mobile riot: a rush; mobile, not flying, armed against land or water, seen within horizon_sec and fading to half
 *   weight every FADE_FRAMES out of sight), each with the count bonus. A raid keeps the id of one a second ago that it
 *   shares at least half of the smaller one's members with. tE, its time to a site: the site's travel map at its spot
 *   at its fastest member's speed, less the time it has been out of sight at the lost_share of the sites it is nearest
 *   (a lost raid closes on those, at least one). Tracked:
 *   it reaches a site within horizon_sec (TRACK_KEEP x horizon_sec once tracked), or it is hitting our assets (a member
 *   hit our mex, constructor or factory within ATTACKER_FRAMES; a merged site's far mex too). A rush is the set piece's
 *   (CSetPiece): not in T, and a converge's target only at a strongpoint while the set piece isn't on it.
 * - Sites: our finished factories (each its own), mexes (by metal cluster), energy and our ground constructors (the
 *   commander aside; each where it stands; joining a site within SITE_JOIN_DIST, a constructor builder_join_dist), at
 *   most max_sites (the two nearest merge, into a factory's or the more valuable one: the sites stay spread over our
 *   ground, and an outlying expansion keeps its own), and two within site_merge_dist merge too (not two factories),
 *   made again every SITE_FRAMES. Value: half the metal cost, + a mex spot's income x INCOME_SEC; a constructor its
 *   full cost + its job's (a mex it builds as much as a finished one). Each has a threat-aware travel map (CTravelMap)
 *   for our raiders' movement type: our time to it, and read at a raid's spot and speed, the raid's. Its earliest raid
 *   (rushes too), and with the phantoms in standby. Cover: the turrets covering its weakest static. Poor: cover,
 *   anchors and the called commander beat the biggest tracked raid reaching it (Bmax when none), kept down to POOR_KEEP
 *   of that; else attractive. A fire sack: a factory's site, or one with cover or anchors.
 * - Our strength at a site, interposed in time: at its post spot (outside it toward its earliest raid: anchor_leash
 *   past its static farthest out that way, or half the way left; GetOuterSpot) before that raid gets there (ours: to
 *   the site by its map and out to the spot, 0 within ANCHOR_MOVE_DIST of the spot; the raid's: its tE less the spot's
 *   hop at its speed). Those: the riots anchored to it (or at their own spot), the commander called to it, and its
 *   pickets. A site's shortfall: its force over those and its cover. With raid_factor each unit of ours (turrets too)
 *   counts x its raid_thr_mod (GetUnitPowerMod), here and in our groups' own judgments, as the raids' threat has
 *   theirs.
 * - T: the tracked raids (not rushes) reaching an attractive site within TRACK_KEEP x horizon_sec. Bmax: the biggest
 *   raid seen, a peak halving every BMAX_HALF_FRAMES, never below one raider's. D, the reserve's target: margin x T
 *   less riot_cut x the plain power (GetCoverPower, no raid_thr_mod) of the anchored riots, wherever they stand, at
 *   most max_share of our raid groups' strength (no cap while outnumbered), never below the standing pickets:
 *   min_share of our raiders of the roles, rounded up to whole units.
 * Pickets: the defence units spread a unit at a time over the posts (the attractive sites; none: every site): each free
 * one (a new recruit, back from a converge, a gone post's; not one fighting or fleeing) to the post with the fewest,
 * the soonest raided (or phantom) first, the free unit that gets there soonest; then one (not fighting) from the post
 * with the most that no raid makes for (SSite::isTarget) to the fewest while they are 2 apart, at most rebalance_share
 * of the pickets a second (at least one). Then help and rotate: the calm pickets standing at the posts no raid is due
 * at within horizon_sec join those moves, and two trade posts while that cuts the sum of their squared arrival times
 * and no raided post gets its unit later, so a gap is filled by its neighbour's picket and none crosses the base. A
 * picket arriving within SHARE_FULL_DIST of a calm group of its post joins it. A post with a constructor of ours out of
 * turret cover (SSite::isBareBuilder) and no riot or picket there counts as the fewest first. With picket_shortfall the
 * fewest and the most are by what a post holds steadily (turrets, riots wherever they stand, guards and pickets), by
 * power over our raiders' mean, so a post with turrets or a riot gets fewer pickets; the fewest are whole pickets, so
 * the soonest raided still goes first among posts within one of each other (2 apart: 2 of the moving unit's power).
 * With concentration, that share of the pickets goes to the posts by the threat reaching each (T's raids, each at every
 * post within TRACK_KEEP x horizon_sec), the rest evenly: the fewest and the most are then by how far a post is under
 * or over its share (no such raid: evenly, as with 0; near 1 the posts no raid reaches are left bare). A post's pickets
 * (a body of their own) are its tripwire while no raid in sight (or radar; or lost under WATCH_LOST_SEC) reaches the
 * site within horizon_sec (once back, till none within TRACK_KEEP x that): they watch watch_dist outside it toward its
 * soonest approach (the phantom; at most at it). Else they wait at its post spot (towards its earliest raid). They may
 * attack that raid once it is tracked, and keep their own escape; they count at the site if interposed in time.
 * Converge: a tracked raid (not a rush) whose attractive site it reaches soonest holds under cof_ideal of it in time
 * (its pickets, cover, anchors and commander) gets the pickets of the other posts (not one a tracked raid reaches
 * soonest), and with converge_guards the free raider guards (tier 2's: their vip clear of raids; they stay in the plan
 * as pickets after), those that get to the site before it first (or within dwell_share of its time to kill the site's
 * statics: GetDwellSec), till the site holds cof_ideal or none is left in time; not when all of them would leave it
 * under cof_attack. They are a detachment: they head for the post of the attractive site the raid reaches soonest
 * (switching once another is FOLLOW_SEC sooner) and may attack the raid, a fight the plan ordered (their escape off),
 * till it is gone, untracked or left to the strongpoints (COF without us of cof_attack while it isn't hitting our
 * assets), or they no longer hold cof_fight against it where it is; then a plain order (their escape back) till dealt
 * to the posts, and that raid gets no new converge for converge_cooldown_sec. The minute line counts the converges and
 * the posts they took every picket from that the deal left without one. A rush: only engaged at a strongpoint, while
 * the set piece isn't on it.
 * - Orders (CRaidDefendTask::SetOrder): the goal, the raid it may attack, a fight the plan ordered, and the boost: the
 *   strength the plan counts at the goal over its own (within FIGHT_RADIUS; changed by BOOST_CHANGE), a third source
 *   in CMilitaryManager::GetCommitBoost. A detachment's count there has the raided site's pickets. Shared fights: each
 *   group also judges, within SHARE_FULL_DIST of its leader, with its partners (the larger boost of the two): the
 *   groups (not fleeing) defending the same site (its pickets, a converge on it) or ordered against the same raid, so
 *   they share before either engages, each weighted by its distance from the leader (GetShareWeight: no step for a
 *   partner to flip across), and the site's anchored riots and called commander within FIGHT_RADIUS. Debug log RAIDDEF
 *   share when a group's starts.
 * - Lead (lead_sec): our raiders and the anchored riots head where a moving raider will be by the time they get there,
 *   at most lead_sec ahead of it, not where it is (CEnemyInfo::GetInterceptPos): a group's route to a raid out of
 *   sight, and a unit out of range of its target fights its way there (a riot within its range of its spot).
 *   A defence group heads that way for its plan's raid only while near it (interpose_near_sec of travel), and more
 *   and more for its goal instead as the raid is farther, all of the way from interpose_far_sec on: a far raid is
 *   waited for between it and our statics, not chased.
 * Strongpoints:
 * - Anchors: the solo hunters spread over the sites (the solo hunt ends only at its max_sec while raid defence is on).
 *   Calm (riot_release_sec of T under riot_release_raiders raiders, no rush on our ground, not outnumbered): the riots
 *   past riot_keep join the army, those at the sites a raid reaches latest first (one with a target once its fight is
 *   over); a new riot anchors as before, and leaves too while it stays calm. Short: a site its turrets, riots and the
 *   called commander don't hold against the biggest raid that reaches it (Bmax when none; riot_bmax: the bigger of the
 *   two). A new hunter goes to the best site: one with no riot where a constructor works out of turret cover first,
 *   then a short one, then one with no riot and no turret cover, then the fewest riots, then the nearest the front (the
 *   soonest its earliest raid, or a phantom at our line's chokes, gets there). In those counts a riot, and the called
 *   commander, is at every site within riot_spread_dist of its own (a riot guarding a constructor: of the site nearest
 *   it, within anchor_leash), so riots don't stand side by side at neighbouring sites. An anchored one goes there too
 *   when that is a better tier (riotless bare constructor, short, riotless and uncovered) than its own judged without
 *   it, or as good, short, and its own has 2 riots more, unless a tracked raid makes for its own (reaches it within
 *   horizon_sec, and no later than the attractive site it reaches soonest), or its own is short without it and the
 *   called commander (a call counts the riots in) and a raid reaches it within riot_stay_sec and no later than the
 *   better site; else it stays, whatever the odds there: it doesn't follow the raids from site to site. One riot
 *   answers a tier: the rest spread by need and count. It interposes rather than chases: half its range outside its
 *   site toward the site's earliest raid (a phantom in standby), past its static farthest out that way (at most half
 *   the way left), shifting as the raid moves (past anchor_move_dist; no raid: the site); it waits there with no target
 *   (quota.solo_hunt's parking) and hunts only within riot_leash x its range of that spot.
 *   An anchored riot (role riot), with riot_melee, closes in on its target as a melee unit does (close spots, no
 *   kiting); with riot_ignore_raiders it reads the enemy raiders (counted, not a rush) as no threat where it picks
 *   targets and firing spots. When the spot moves it walks straight toward halfway from its site to that raid till its
 *   route there comes (move_at_once). It decides each second, as a raid group does, and at once when its spot moves
 *   (others of its kind every 16 updates). Guard slots win (they pull an anchored hunter, and a new one takes a free
 *   slot first) except while a raid is on (IsRaidOn).
 * - Commander: called to a site with a shortfall of at least one raider that a raid reaches within horizon_sec if it
 *   interposes there in time, or else gets to the site before the raid (those it interposes at first, then the
 *   factory's), and can reach the site's spot or else the site;
 *   released once the shortfall without it is under one raider, or no raid comes within TRACK_KEEP x horizon_sec, for
 *   CALL_RELEASE_FRAMES, so it stays through a raid's feints (at once when another site needs it, or both its spots
 *   are out of its reach), and not called again for posture_hold_sec after (unless another site took it). There it
 *   builds the factory's turret, fights at home, or stands at its spot between the raid and our static nearest it (as
 *   an anchored riot, by its own range; else the site; CBuilderManager).
 * - Fortification: a factory with a shortfall of at least one raider (the enemy force there x fortify_share) that a
 *   raid reaches within horizon_sec gets a turret at its edge on the side with the least turret cover a turret's range
 *   out (nearest the raid among equals), on the nearest open site there that covers all of the factory, threat or not,
 *   if the constructors can build it before the raid (each for the time it has there) and fewer than fortify_max
 *   turrets stand within that turret's range of the factory; once started it is finished. The constructors that get
 *   there in time are pulled, nearest first, till it builds in strongpoint_build_sec.
 * Recruitment: tier 1 (MakeTask) a new raider while R < RECRUIT_SHORT x D; tier 2 after TIER2_FRAMES: calm raid groups,
 * and calm raider guards while a raid is on, nearest our base first, within horizon_sec + the time R has been short
 * of their travel (any distance while outnumbered); release immunity is off while a raid is on. Release while
 * R > D / RELEASE_RATIO for RELEASE_FRAMES: calm groups on their way first, never below D.
 * Siege (an early raider rush on our base): E, the threat of known enemy raiders and scouts seen within siege_lost_sec,
 * per player of the ally team, against our armed mobiles' power. Outnumbered (and the raiders' threat at least
 * siege_min x the strongest one seen; held siege_hold_sec): D is uncapped, porcupine.prevent is siege_prevent till
 * siege_prevent_sec after. What factories build is never changed. Enemy mobiles within siege_zero_dist of our factories
 * have thr_mod 0 for target picks (GetFreeThreatAt).
 * The window: the plan runs until the ally team's finished mexes reach mex_share of the map's spots; then every group
 * is released for good. Off from the start on a map more crowded than min_density (map player density, as
 * density_curve's: the map's area per player of the ally team; 0: never; quota.solo_hunt has its own). Logs: RAIDDEF state every 10 s while there is something to show; converge, anchor, call,
 * recruit and release lines; late (a raid's first hit on our assets, and how far off we were); a loss line for each
 * mex, constructor or factory lost (LogLoss); RAIDDEF minute.
 */
class CRaidDefence {
public:
	static constexpr float INCOME_SEC = 60.f;  // a mex counts its spot's income over this (CStrategy too)

	static bool IsCalm(const ISquadTask* group, int frame);  // no target, not fleeing, not committed
	struct SConfig {
		bool isEnabled = false;
		bool isRaidFactor = false;  // raid_factor: our units count x their raid_thr_mod (GetUnitPowerMod)
		// interpose_first: a group attacks its raid only once at its goal (or in contact)
		bool isInterposeFirst = false;
		bool isMoveAtOnce = false;  // move_at_once: a group walks straight at a new goal while its route is planned
		CCircuitDef::RoleM roleMask = CCircuitDef::RoleMask::RAIDER;  // roles: our main roles that defend
		CCircuitDef::RoleM enemyRoleMask = CCircuitDef::RoleMask::RAIDER;  // enemy_roles: the enemies counted in T
		CCircuitDef* blipDef = nullptr;  // blip_as: a fast unknown ground blip counts as this till seen; "": off
		float blipSpeed = 88.f;  // blip_speed (elmos/s): ZK raiders go 90 and up, constructors 87 at most
		float mexShare = 0.33f;  // off for good once the ally team's finished mexes reach this share of the spots
		int maxFrames = 0;  // max_sec: off for good at this game time too; 0: no cap
		float margin = 0.66f;
		float maxShare = 0.66f;
		float minShare = 0.2f;  // standing pickets: the reserve never below this share of our raiders
		float riotCut = 0.5f;  // riot_cut: this share of the anchored riots' plain power comes off D
		int riotCalmFrames = FRAMES_PER_SEC * 45;  // riot_release_sec: calm this long frees riots; 0 = never
		float riotCalmRaiders = 1.f;  // riot_release_raiders
		int riotKeep = 1;  // riot_keep: riots never freed
		float cofAttack = 0.66f;  // cof_attack: the least a converge goes in with (held + lenders in time)
		float cofFight = 0.5f;  // cof_fight: a converge keeps on while it holds this against its raid
		// cof_ideal: a converge takes lenders till its site holds this; a site holding it gets none
		float cofIdeal = 1.5f;
		int holdFrames = FRAMES_PER_SEC * 2;  // posture_hold_sec: a released commander isn't called again this soon
		int convergeCoolFrames = FRAMES_PER_SEC * 5;  // converge_cooldown_sec: no new converge for a raid this soon
		float anchorLeash = 460.f;
		float repathDist = 100.f;  // repath_dist: a defence group's goal moved this far: it decides and routes again
		float mergeDist = 1000.f;  // merge_dist: defence groups merge only when their leaders are this near
		float mergeCountDist = 500.f;  // merge_count_dist: a member counts in its group's strength this near its leader
		float anchorMoveDist = 100.f;  // anchor_move_dist: an anchored riot's spot moves once it shifts this far
		float riotLeash = 0.5f;  // riot_leash: an anchored riot hunts only within this x its range of its spot
		bool isRiotMelee = false;  // riot_melee: an anchored riot closes in on its target as a melee unit does
		bool isRiotFree = false;  // riot_ignore_raiders: an anchored riot reads the enemy raiders as no threat
		// picket_shortfall: the posts are filled by what they hold steadily (turrets, riots, guards and pickets, by
		// power), not by head count
		bool isPicketShortfall = false;
		float concentration = 0.f;  // concentration: this share of the pickets goes to the raided posts, by threat
		// rebalance_share: at most this share of the posts' pickets rebalance a second (rounded down, at least one)
		float rebalanceShare = 0.51f;
		// lost_share: a raid out of sight closes in on this share of the sites, the nearest (rounded up)
		float lostShare = 0.51f;
		// dwell_share: a converge's lenders may get to the site this share of the raid's time to kill all of its
		// statics after the raid does (it stands there to shoot them); 0: before the raid
		float dwellShare = 0.5f;
		// converge_guards: a converge also takes the free raider guards (as tier 2 does), not only other posts' pickets
		bool isConvergeGuards = false;
		// riot_spread_dist: riots pick sites counting a riot, and the called commander, at every site this near its own
		float riotSpreadDist = 480.f;
		// riot_stay_sec: an anchored riot whose own site is short without it and the called commander stays while a
		// raid reaches that site within this, no later than the better site; 0: off (only a tracked raid making for
		// it holds it)
		float riotStaySec = 0.f;
		// riot_bmax: riots judge every site short against the bigger of its biggest raid and Bmax (not the raid alone
		// for a site one reaches within horizon_sec, Bmax elsewhere)
		bool isRiotBmax = false;
		float watchDist = 460.f;  // watch_dist: a quiet site's pickets stand this far out toward its approach
		float horizonSec = 15.f;  // how far ahead the plan looks, in a raid's travel
		// lead_sec: our raiders and riots head where a moving raider will be, at most this far ahead
		float leadSec = 4.f;
		float leadFullSec = 2.f;  // lead_full_sec: ... all of that lead while our travel time to it is at most this
		// lead_none_sec: ... none from this on (straight at it), smoothly between; <= full: off
		float leadNoneSec = 6.f;
		// interpose_near_sec: a defence group heads for where it meets its plan's raid while our travel time to it
		// is at most this; interpose_far_sec: ... for its goal (the interpose spot) from this on, smoothly between;
		// <= near: off
		float interposeNearSec = 6.f;
		float interposeFarSec = 12.f;
		float buildSec = 10.f;  // strongpoint_build_sec: constructors pulled till the factory's turret builds this fast
		float fortifyShare = 0.67f;  // fortify_share: the factory's turret counts this share of the enemy force there
		int fortifyMax = 4;  // fortify_max: no fortify job while this many turrets stand within its turret's range
		size_t maxSites = 12;  // past this the two nearest sites merge; each site's travel map is a whole-map search
		float siteMergeDist = 360.f;  // site_merge_dist: two sites this near merge however few (not two factories)
		float builderJoinDist = 350.f;  // builder_join_dist: a constructor this near a site joins it
		// Siege
		float siegeMin = 2.f;  // E counts once the raiders' threat reaches this many of the strongest one
		int siegeHoldFrames = FRAMES_PER_SEC * 10;  // siege_hold_sec: outnumbered holds this long after it last held
		float siegePrevent = 1.f;  // porcupine.prevent while outnumbered ...
		int siegePreventFrames = FRAMES_PER_SEC * 30;  // siege_prevent_sec: ... and this long after
		float siegeZeroDist = 460.f;  // an enemy mobile this near our factory has thr_mod 0 for target picks; a
		// constructor on the factory's turret doesn't flee within it of the job
		int siegeLostFrames = FRAMES_PER_SEC * 30;  // siege_lost_sec: E forgets a raider out of sight this long
	};
	// The plan's order to one defence group, each second (CRaidDefendTask::SetOrder)
	struct SOrder {
		springai::AIFloat3 goal = -RgtVector;  // where it waits or heads; invalid: where it stands
		// whom it merges with: 0 new recruits (no post yet), a raid's id its detachment, PicketBody a post's pickets
		int body = 0;
		int raidId = -1;  // the raid whose members it may attack; -1: only what it is in contact with
		bool isFight = false;  // a fight the plan ordered: its own escape is off
		float boost = 1.f;  // its strength's multiplier within FIGHT_RADIUS of goal (GetCommitBoost)
		float shareBoost = 1.f;  // ... within SHARE_FULL_DIST of its leader: its partners (GetShareBoosts)
	};
	// A post's pickets (dispersed): a body of their own per site, below 0 (site ids start at 1)
	static int PicketBody(int siteId) { return -siteId; }
	static bool IsPicketBody(int body) { return body < 0; }
	static constexpr float FIGHT_RADIUS = 600.f;
	// A partner counts fully within SHARE_FULL_DIST of a group's leader, less and less out to SHARE_NONE_DIST
	static constexpr float SHARE_FULL_DIST = 0.5f * FIGHT_RADIUS;
	static constexpr float SHARE_NONE_DIST = 1.25f * FIGHT_RADIUS;
	// An enemy group, tracked across seconds; a phantom (no members) stands at an approach
	struct SRaid {
		int id = -1;
		springai::AIFloat3 pos;  // its seed
		float threat = 0.f;  // x raid_thr_mod, with the count bonus (T, Bmax)
		float force = 0.f;  // the force balance's enemy force at its spot
		float speed = 0.f;  // its fastest member's, elmos per second
		float range = 0.f;  // its longest weapon range
		float unseenSec = 0.f;  // since the freshest of its members was in sight or radar
		bool isRush = false;  // a commander or a mobile riot among them
		bool isTracked = false;  // it reaches a site within horizon_sec (TRACK_KEEP x once tracked)
		std::vector<ICoreUnit::Id> members;  // ascending
		std::vector<float> siteSec;  // tE to each site (the sites' order)
		// For the loss log: when it was first tracked, its time then to the site it reached soonest and our nearest
		// group's, and when we first attacked it (its pickets or a converge)
		struct SHistory {
			int trackFrame = -1;
			int siteId = -1;
			float raidSec = 0.f;
			float ourSec = 0.f;
			int attackFrame = -1;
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
	// On (IsOn) and one of its sites within protect's zone of pos: raid defence's ground, where a cluster attack
	// (quota.cluster) judges fights with cof_attack and cof_fight
	bool IsNearSite(const springai::AIFloat3& pos) const;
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

	// quota.set_piece: the raids this second; a rush in sight on our ground
	const std::vector<SRaid>& GetRaids() const { return raids; }
	bool IsRushOn() const;
	bool IsRaidMember(int raidId, ICoreUnit::Id enemyId) const;
	bool IsTrackedMember(ICoreUnit::Id enemyId) const;  // a member of a tracked raid (not a rush)

	// Tier 1 (CMilitaryManager::DefaultMakeTask, after guard slots): while the reserve is short, a new raider of the
	// roles joins the reserve; beside a raid (isRaidNear), even a full reserve takes it. nullptr: not wanted
	IFighterTask* MakeTask(CCircuitUnit* unit, bool isRaidNear = false);
	// Where a unit of ours at from, at speed, heads for a moving enemy (lead_sec, faded by lead_full_sec ..
	// lead_none_sec); with a goal (the plan's for the raid it belongs to), toward that instead while it is far
	// (interpose_near_sec .. interpose_far_sec)
	springai::AIFloat3 GetLeadPos(const CEnemyInfo* enemy, const springai::AIFloat3& from, float speed,
			const springai::AIFloat3& goal = -RgtVector) const;
	// The fire sacks: the builder flee's extra spots, a defence group's escape
	void FillFleeSpots(F3Vec& out) const;
	// A solo hunter's (quota.solo_hunt)
	struct SAnchor {
		int siteId = -1;
		springai::AIFloat3 spot = -RgtVector;  // where it waits, and the centre of its hunt (riot_leash x its range)
		springai::AIFloat3 dash = -RgtVector;  // halfway from its site to the raid the spot faces (move_at_once)
	};
	const SAnchor* FindAnchor(const CCircuitUnit* hunter) const;  // nullptr: not anchored (no spot yet)
	// riot_melee: an anchored riot (role riot) that closes in as a melee unit does (IFighterTask::IsMeleeUnit)
	bool IsMeleeRiot(const CCircuitUnit* unit) const { return cfg.isRiotMelee && IsAnchoredRiot(unit); }
	// riot_ignore_raiders: the enemy raiders' threat at pos, which an anchored riot (role riot) leaves out wherever it
	// weighs threat (IFighterTask::GetIgnoredThreatAt); 0 for any other unit
	float GetRiotFreeThreatAt(CCircuitUnit* unit, const springai::AIFloat3& pos) const;
	// Is this enemy's threat already left out for unit by GetRiotFreeThreatAt, or for target picks by GetFreeThreatAt?
	// (quota.flee_reach leaves out no enemy twice)
	bool IsRiotFreeEnemy(const CCircuitUnit* unit, ICoreUnit::Id enemyId) const;
	bool IsFreeEnemy(ICoreUnit::Id enemyId) const;
	// The commander the plan has called (CBuilderManager::IsSiegeCall)
	bool IsCalled(const CCircuitUnit* comm) const;
	// Where it is called: its site's spot (-RgtVector: none), and the site's factory (outFactory; nullptr: none)
	springai::AIFloat3 GetCallSpot(CCircuitUnit*& outFactory) const;

private:
	static constexpr float FADE_FRAMES = FRAMES_PER_SEC * 15.f;
	static constexpr float BMAX_HALF_FRAMES = FRAMES_PER_SEC * 60.f;
	static constexpr float POOR_KEEP = 0.8f;
	static constexpr float TRACK_KEEP = 1.5f;  // a tracked raid stays tracked out to this x horizon_sec
	static constexpr float COST_SHARE = 0.5f;
	static constexpr int ATTACKER_FRAMES = FRAMES_PER_SEC * 5;
	static constexpr int COVER_FRAMES = FRAMES_PER_SEC;  // the turret list's interval
	static constexpr int STATE_LOG_FRAMES = FRAMES_PER_SEC * 10;
	static constexpr int SITE_FRAMES = FRAMES_PER_SEC;  // a new mex or a constructor's move counts this soon
	static constexpr float SITE_JOIN_DIST = 600.f;  // energy this near a site joins it
	static constexpr float SITE_KEEP_DIST = 400.f;  // a new site this near an old one is that one (id, map, poor mark)
	static constexpr int MAP_FRAMES = FRAMES_PER_SEC * 3;  // a site's travel map is made again this often
	static constexpr float MAP_MOVE_DIST = 100.f;  // ... or once its site moved this far
	static constexpr size_t MAX_APPROACHES = 6;
	static constexpr float ENGAGED_SLACK = 100.f;  // a raid within an anchor's range + this is engaged
	static constexpr float ANCHOR_MOVE_DIST = 150.f;  // within this of its spot an anchored riot counts as there
	static constexpr int CALL_RELEASE_FRAMES = FRAMES_PER_SEC * 10;  // a called commander covered this long goes back
	static constexpr float WATCH_LOST_SEC = 5.f;  // a raid lost from sight this long no longer keeps pickets off watch
	static constexpr float BOOST_CHANGE = 0.1f;
	static constexpr float FOLLOW_SEC = 2.f;  // a converge switches to a site its raid reaches this much sooner
	static constexpr int ROTATE_PASSES = 16;  // the rotation's trade passes a second, at most
	// the site maps' movement type changes once another outnumbers it this much
	static constexpr float REP_SWITCH = 1.5f;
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
		float pickets = 0.f;  // its pickets interposed in time
		float riots = 0.f;  // our riots' plain power there: anchored (wherever they stand), guarding (FindGuardSite)
		int riotCount = 0;  // ... how many
		float guards = 0.f;  // our other guards there (guard slots; FindGuardSite)
		bool isTarget = false;  // a tracked raid makes for it (MeasureSites)
		float force = 0.f;  // the enemy's (GetForceAt)
		float biggest = 0.f;  // the biggest tracked raid's force that reaches it within horizon_sec; none: Bmax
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
		float GetHeld() const { return pickets + cover + anchors + comm; }  // our strength there in time
		float GetShortfall(float share = 1.f) const { return force * share - GetHeld(); }  // share: of the force
		float GetSteady() const { return cover + riots + guards; }  // what holds it in time or not (picket_shortfall)
		CTravelMap map;  // threat-aware travel to it, for our raiders' movement type
	};
	// A converge: other posts' pickets sent to a raided site
	struct SDetachment {
		springai::AIFloat3 goal = -RgtVector;  // the site's post spot
		int siteId = -1;  // the raided site
		float strength = 0.f;  // taken
		float boostTotal = 0.f;  // the strength present at its goal, kept within BOOST_CHANGE
	};
	// A defence group this second
	struct SGroup {
		CRaidDefendTask* task;
		springai::AIFloat3 pos;
		float strength;
		int body;
		bool isFleeing;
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
	void UpdateFreeRaiders(const std::vector<SCounted>& counted);
	bool IsAnchoredRiot(const CCircuitUnit* unit) const;
	float GetThreatOf(const std::vector<ICoreUnit::Id>& ids, CCircuitUnit* unit, const springai::AIFloat3& pos) const;
	void CollectGroups(int frame);
	void MeasureSites();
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
	// The unit's power if it interposes in time, or is at spot already (an anchored riot's or the called commander's
	// own)
	float GetPowerInTime(const SSite& site, ICoreUnit::Id id, const springai::AIFloat3& spot) const;
	void NoteTracked(int frame);  // the loss log's history of a raid first tracked
	float GetGroupSec(const SSite& site) const;  // our nearest defence group's time to it, at our raiders' speed
	// The earliest of these raids (rushes too if isRush) at the site, outRaid that one; NONE_SEC: none
	float GetEarliest(const std::vector<SRaid>& list, size_t site, bool isRush, const SRaid** outRaid = nullptr) const;
	float GetSoonestAttractive(const SRaid& r) const;  // its tE to the attractive site it reaches soonest
	// A tracked raid makes for it: within horizon_sec, and no later than GetSoonestAttractive
	int FindGuardSite(CCircuitUnit* unit) const;  // a guard's site: the nearest within anchor_leash; -1: none
	float GetCoverAt(const springai::AIFloat3& pos) const;
	int CountTurrets(const springai::AIFloat3& pos, float radius) const;  // ours and allied (UpdateCover's) this near
	float GetForceAt(const springai::AIFloat3& pos) const;
	float GetAnchorsNear(const springai::AIFloat3& pos, float radius, int siteId = -1) const;  // siteId: only its own
	float GetCofAt(float strength, const springai::AIFloat3& pos) const;
	float GetRaidStrength() const;  // our raid and defence groups' GetSafeThreat summed
	const SRaid* FindRaid(int id) const;
	const SRaid* FindRaidOf(ICoreUnit::Id enemyId) const;  // the raid it is a member of; nullptr: none
	int FindSite(int id) const;  // its index; -1: none
	int PostOf(const SGroup& g) const { return IsPicketBody(g.body) ? FindSite(-g.body) : -1; }  // -1: no picket
	int DefendedSite(const SGroup& g) const;  // a detachment's raided site, else its post; -1: none
	// The nearest site of list to pos that passes isOk, its index; -1: none
	template<typename IsOk> static int FindNearestSite(const std::vector<SSite>& list, const springai::AIFloat3& pos,
			IsOk isOk);

	// Pickets and converge
	std::vector<int> GetPosts() const;  // the site indices pickets spread over: the attractive sites; none: every site
	int FindSoonestHeld(const SRaid& r) const;  // the attractive site it reaches soonest; -1: none
	float GetDwellSec(const SRaid& r, const SSite& site) const;  // dwell_share x its time to kill the site's statics
	void UpdateConverge(int frame);
	float Detach(const SRaid& r, const std::vector<IFighterTask*>& from, const SSite& site, float need, int frame);
	void UpdatePickets();
	std::vector<float> GetPicketShares(const std::vector<int>& posts) const;  // by site; concentration
	// Its calm picket nearest pos, not one of skip; nullptr: none
	CCircuitUnit* GetNearestPicket(int site, const springai::AIFloat3& pos,
			const std::vector<CCircuitUnit*>& skip) const;
	SOrder GetPicketOrder(size_t site) const;
	// The strength of the body's groups (not fleeing) interposed in time at the site
	float GetBodyAt(const SSite& site, int body) const;
	// Its post: between it and the raid that reaches it soonest (in standby: the phantom)
	springai::AIFloat3 GetPostSpot(const SSite& s) const;
	// Outside the site toward front: dist past its static farthest out along the line from the site to front, at most
	// frac of the way left from there to front (at that static when front is no farther out)
	springai::AIFloat3 GetOuterSpot(const SSite& s, const springai::AIFloat3& front, float dist, float frac) const;
	bool IsTarget(const SRaid& r, bool isCurrent = false) const;  // isCurrent: kept out of sight till forgotten
	bool IsEngaged(const SRaid& r) const;
	bool IsHitting(const SRaid& r) const;  // a member hit our mex, constructor or factory within ATTACKER_FRAMES
	void NoteAttack(int raidId, int frame);  // the raid's first attack (the loss log)
	void OrderGroups();
	void UpdateBoost(SDetachment& d, int raidId);
	std::vector<float> GetShareBoosts() const;  // per group (groups' order)
	static float GetShareWeight(float sqDist);  // 1 within SHARE_FULL_DIST, fading to 0 at SHARE_NONE_DIST

	// Strongpoints
	void UpdateAnchors();
	void ReleaseRiots(const std::set<ICoreUnit::Id>& hunters);
	bool UpdateAnchor(SAnchor& a, float range) const;  // true: the spot moved
	void UpdateCall(int frame);
	CCircuitUnit* GetCommander() const;  // our first commander with a flee state (GetComms holds constructors too)
	void UpdateFortify();
	// The factory's side for its next turret: of the 8 compass points a turret's range out, on the map, the one with
	// the least turret cover there, the nearest the raid among equals; none on the map: the raid's
	springai::AIFloat3 GetFortifySide(const springai::AIFloat3& facPos, const springai::AIFloat3& raidPos,
			float range) const;

	// Reserve
	void UpdateReserve(int frame);
	void Recruit(int frame);  // tier 2
	void Release(int frame);
	void ReleaseAll(int frame);
	void ReleaseGroup(CRaidDefendTask* group, int frame);
	CRaidDefendTask* NewGroup(const SOrder& order);
	// Into a new group; a post's picket near a calm group of that post's joins it, not one led by a unit of moving
	void MoveUnits(const std::vector<CCircuitUnit*>& units, const SOrder& order,
			const std::vector<CCircuitUnit*>& moving = {});
	std::vector<CCircuitUnit*> TakeUnits(ISquadTask* group, const springai::AIFloat3& pos, float need, float wholeMod,
			float& outStrength) const;
	// A guard's units, else a squad's (TakeUnits)
	std::vector<CCircuitUnit*> TakeFrom(IFighterTask* task, const springai::AIFloat3& pos, float need, float wholeMod,
			float& outStrength) const;
	CCircuitUnit* GetFreeGuard(IFighterTask* task, int frame) const;  // its unit tier 2 and converge may take
	float GetGuardStrength(CCircuitUnit* unit) const;  // a guard's unit, in our raiders' mean (oneOurs)
	bool IsReleased(const CCircuitUnit* unit, int frame) const;  // released within RELEASE_IMMUNE_FRAMES

	void LogState(int frame);
	void LogLoss(CCircuitUnit* unit, const CEnemyInfo* attacker) const;  // RAIDDEF loss: why we didn't get there first
	void LogLate(CCircuitUnit* unit, const CEnemyInfo* attacker) const;  // RAIDDEF late: a raid's first hit, our lag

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
	bool isStandby;  // no tracked raid (rushes aside): the posts face the phantoms

	int coverFrame;
	std::vector<STurret> turrets;
	int siteFrame;
	int nextSiteId;
	std::vector<SSite> sites;

	std::vector<SGroup> groups;  // this second's
	std::map<int, SDetachment> detachments;  // raid id -> its converge
	std::map<int, int> convergeEnds;  // raid id -> the frame its last converge ended (within converge_cooldown_sec)
	std::map<ICoreUnit::Id, SAnchor> anchors;  // solo hunter unit id -> its anchor
	SCall call;

	std::set<ICoreUnit::Id> blips;  // unknown radar blips counted as blip_as (UpdateBlips)
	std::unordered_map<ICoreUnit::Id, int> attackers;  // enemy id -> the frame it last hit one of our assets
	SSiege siege;
	std::vector<ICoreUnit::Id> freeEnemies;  // the enemy mobiles by our factories, this second (GetFreeThreatAt)
	std::vector<ICoreUnit::Id> freeRaiders;  // the counted raiders not among those, this second (riot_ignore_raiders)
	float oneSiege;  // the most threat one counted enemy has shown (siege_min)
	int outnumberedFrame;  // the last frame the outnumbered test passed; -1: never
	int stateLogFrame;
	int shortFrame;  // R < RECRUIT_SHORT x D since this frame; -1: not short
	int surplusFrame;  // R > D / RELEASE_RATIO since this frame; -1: no surplus
	int calmFrame;  // calm (ReleaseRiots) since this frame; -1: not calm
	std::unordered_map<ICoreUnit::Id, int> releasedFrames;  // unit id -> the frame it was released
	std::unordered_map<int, std::string> convergeWhy;  // debug: raid id -> why converge sent it no pickets

	// RAIDDEF minute
	float lostMetal;  // our assets killed by counted enemy roles
	float defendKills;  // enemy raider metal killed by defence groups
	float raidKills;  // metal killed by raid groups off our ground
	float groundKills;  // enemy raider metal killed on our ground by anything of ours (turrets, riots, commander too)
	float shareSum;  // the share of our raid-role units in defence groups, summed per second
	int shareSamples;
	int convergeStarts;  // converges sent
	int convergeBare;  // posts a converge took every picket from, still bare after that second's deal
	std::vector<int> emptied;  // this second's posts a converge took every picket from (UpdatePickets counts them)
};

} // namespace circuit

#endif // SRC_CIRCUIT_MODULE_RAIDDEFENCE_H_
