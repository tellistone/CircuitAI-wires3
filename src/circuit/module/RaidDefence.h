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

#include <functional>
#include <map>
#include <unordered_map>
#include <vector>

namespace circuit {

class CCircuitAI;
class CCircuitUnit;
class CEnemyInfo;
class CRaidDefendTask;
class CRaidTask;
class IFighterTask;
struct STerrainMapArea;

/*
 * Raid defence (quota.raid_defence): early in the game a share of our raiders defends our mexes, constructors and
 * factories, sized by the enemy raider threat on our ground, with standing pickets (min_share) at its posts.
 * Updated once a second.
 * Measure:
 * - Counted enemies: a known type of an enemy role in enemy_roles, mobile, not flying, armed against land or water,
 *   finished and not hidden, seen in LOS or radar now or within SEEN_FRAMES (fading at half weight every
 *   FADE_FRAMES out of both); an enemy commander too while within COMM_JOIN_DIST of a counted raider of the same
 *   set. Each weighs its threat x raid_thr_mod, its count weight the raid view's (the threat map's raid layers).
 * - On our ground: the ally team's territory (CInfluenceMap::IsAllyTerritory), or our held ground (CChokeMap) once
 *   the choke map is ready, while seen there (LOS or radar). Once counted, an enemy stays counted until
 *   GROUND_KEEP_FRAMES off it or out of sight.
 * - Blobs: CEnemyManager::MakeBlobs over the counted enemies on our ground, each blob's threat with the squad
 *   layers' count bonus (CThreatMap::GetCountMod). A blob is an incident. It keeps the id of an incident a second ago
 *   that it shares at least half of the smaller one's members with, the pairs sharing the most first: a raid we cut
 *   down keeps its id, and of a split raid the bigger part does.
 * - Answerable (CanOpenIncident): an area our raiders move in reaches it (none yet: any), and an undefended asset of
 *   ours is within protect's zone of it.
 * - T: the answerable incidents' threat summed, half of it for one whose protect ward has been in a no-go for
 *   NOGO_HALF_FRAMES (a raid we don't answer can't pin the whole reserve); B: the biggest. Bmax: the biggest blob of
 *   counted enemies anywhere, a peak halving every BMAX_HALF_FRAMES, never below oneRaider: the most threat one enemy
 *   raider has shown (with its own count bonus).
 * - Assets: our finished mexes (value: half the metal cost + the spot's income x INCOME_SEC), our constructors and
 *   factories (half the metal cost). A mex cluster is defended once our and allied ground turrets covering its
 *   weakest mex (power x sqrt(health share), IFighterTask::GetCoverPower) reach Bmax, and undefended again below
 *   DEFENDED_KEEP x Bmax or when one of those turrets is gone; none at all: undefended. Factories the same. Every
 *   asset in a pocket whose entrances the army holds (quota.hold_choke, CFrontline) is defended, and so is a
 *   constructor inside a defended cluster.
 * - D, the reserve's target strength: margin x T, at most max_share of our raid groups' strength (GetSafeThreat;
 *   no cap while outnumbered, see Siege), never below the standing pickets: min_share of all our raiders of the roles
 *   in whole units, each at oneOurs (the reserve's strength per defending unit, a raid group unit's while none
 *   defends), so R meets them once that many defend.
 * Reserve (defence groups, CRaidDefendTask), its strength R the groups' GetSafeThreat summed:
 * - Posts (slots), at most MAX_SLOTS (the least valuable folds into the nearest other). A post per pocket (CChokeMap)
 *   holding undefended mex clusters or factories of ours (value: their metal x (1 + EXPOSED_MOD x d(our base) / (d(our
 *   base) + d(nearest enemy base))), x RAIDED_MOD for RAIDED_FRAMES after a counted enemy hit a mex of the cluster): at
 *   its busiest entrance's hold spot (CSpotScorer, as CFrontline holds) when it has 1 or 2 entrances and the spot has
 *   no threat, kept there while its threat stays under the post's need; else at the value-weighted centre. On open
 *   ground a cluster joins the nearest post within POST_JOIN_SEC, else opens one. Re-placed every POST_FRAMES, moved
 *   only beyond POST_MOVE_DIST; a new post count waits POST_COUNT_FRAMES.
 * - Travel: every post has a threat-aware travel map (CTravelMap) for the most common movement type of our raiders
 *   of the roles, made again every POST_FRAMES.
 * - Split, every SPLIT_FRAMES and when a wave starts or ends: H = min(D, margin x B), or the pickets if more, for the
 *   posts by value, each share at least post_min x oneRaider (oneOurs until an enemy raider is seen; the smallest folds
 *   into the nearest other while it is under that); each second the posts share D by those weights.
 * - Recruit while R < RECRUIT_SHORT x D. Tier 1 (MakeTask, at once): a new raider that takes no free guard slot starts
 *   a group at the post short the most. Tier 2 (after TIER2_FRAMES): to the nearest post short of strength, calm raid
 *   groups (at any distance while T > 0 or outnumbered, else within respond_sec or on our ground), guards of the
 *   roles while T > 0 or outnumbered (not one interposing, released lately, or whose vip is beside a raid), and
 *   fighting raid groups within respond_sec of such a post beside a raid, nearest first; a whole group while it is
 *   at most WHOLE_GROUP_MOD x the shortfall, else its units nearest the post. Never a raid group fleeing, committed
 *   by quota.protect, released within RELEASE_IMMUNE_FRAMES, in a raid rally, or with scouts.
 * - Every SPLIT_FRAMES a calm group whose post keeps its need without it moves to the nearest post short of
 *   strength. A group without a post takes the nearest one short of strength, else the nearest post.
 * - Release while R > D / RELEASE_RATIO for RELEASE_FRAMES: calm groups back to raiding (a new raid group each), those
 *   without a post first, then those at posts that need nothing, then by the post's value, never below D. Calm: no
 *   target, not fleeing, not committed by quota.protect (acting or gathering).
 * - The window closing releases every group for good, the pickets too. Raider guards (guard.summon) stay on throughout
 *   and pick new raiders first, but not a raider within protect's zone of an answerable incident (IsRaidNear): it joins
 *   the reserve even when that is full, at the nearest post. A guard more than 600 elmos from its vip, beside such a
 *   raid or a protect ward in a go or gathering that isn't by its vip too, goes back to defending
 *   (CFGuardTask::IsCalledAway). A guard slot never pulls a unit out of a defence group (CFGuardTask::Pull).
 * Response (quota.protect, which must be on): each answerable incident is a protect ward (CProtect::SetIncidents).
 * - Goal: the first undefended asset within GOAL_TRACK_DIST of the blob's track ahead, else the nearest, within
 *   protect's zone. It changes when it is gone or defended, or once another asset has been the better pick for
 *   GOAL_SWITCH_FRAMES.
 * - Concede and ambush: once protect finds no committed group reaching a dying goal in time (isLate), that asset is
 *   given up for the rest of the incident, when another one is left to pick: the groups gather there and meet the
 *   raid. Not for a constructor: it flees.
 * - Gathering post, where committed groups meet in a no-go: kept while it has no threat and stays within the zone of
 *   the goal; else the post nearest the goal within the zone with no threat; else the first spot with no threat
 *   stepping from the goal away from the blob, up to the zone; else the last one for GATHER_KEEP_FRAMES; else none
 *   (they head for the goal).
 * - Protect's danger is the blob's threat on our groups' measure (no raid_thr_mod, no count bonus).
 * Home ground: defence groups judge with quota.thr_mod.distance.raid_defend (the raid curve if unset); a fleeing
 * constructor may run to a post that holds defence groups (FillFleeSpots), so the raiders chasing it meet them.
 * Siege (an early raider rush on our base), each second: E, the threat of known enemy raiders and scouts (by enemy
 * role, not flying), in sight or out of it for under siege_lost_sec, wherever last seen, divided by the ally team's
 * players; against our armed mobiles' power that hits land (GetCoverPower), commanders aside.
 * - Outnumbered (E > our mobiles, and the raiders' whole threat at least siege_min x the strongest counted enemy seen
 *   so far, so a lone scout in the opening doesn't count; held siege_hold_sec after that last held): factories that
 *   make raiders drop every other order, a unit in progress too, and make raiders only, at high priority, kept through
 *   a metal shortage (CFactoryManager, CRecruitTask); D is no longer capped by max_share; porcupine.prevent is
 *   siege_prevent for new rolls, until siege_prevent_sec after the test last held.
 * - Factory short (outnumbered, and near, the threat of the counted raiders in sight within 2 x siege_comm_dist of our
 *   factory nearest one, above its turret cover (GetCoverAt); the factory kept while short, and near as last seen
 *   while none is in sight): a defence sited on that factory toward the nearest raider (its last spot while none is
 *   in sight; siege_offset past its footprint), one at a time at NOW priority for any builder to take or help,
 *   constructors past their flee zones (scars still count), and once within siege_zero_dist of it never fleeing from
 *   danger (a health retreat still does) (CBuilderManager::MakeSiegeDefence, IsAtSiegeJob); kept up while the cover
 *   stays under near, outnumbered or not. Constructors within 2 x siege_comm_dist, nearest first, are pulled off any
 *   job but an urgent one, part-built ones too, until the job's builders build it in siege_build_sec, past the usual
 *   cap on one job's build power (CBuilderManager::PullSiegeBuilders).
 * - Factory ground (raid defence on, outnumbered or not): enemy mobiles within siege_zero_dist of our factory have
 *   thr_mod 0 for target picks while there (GetFreeThreatAt: their threat comes off the threat the fighter tasks' and
 *   the commander's combat target tests read, anywhere; others' threat stays); routes, flee and every other threat
 *   read are unchanged, and E still counts them.
 * - Commander called (factory short and a counted raider within siege_comm_dist of it; kept while short): our
 *   commander goes to the factory by that defence job and builds it, slowly while metal is short; with none to
 *   build, it fights at home as IsHomeFight allows (CBuilderManager::MakeSiegeTask).
 * Logs: RAIDDEF state every 10 s while there is something to show, RAIDDEF recruit and release, RAIDDEF minute every
 * minute.
 */
class CRaidDefence {
public:
	struct SConfig {
		bool isEnabled = false;
		CCircuitDef::RoleM roleMask = CCircuitDef::RoleMask::RAIDER;  // roles: our main roles that defend
		CCircuitDef::RoleM enemyRoleMask = CCircuitDef::RoleMask::RAIDER;  // enemy_roles: counted in T
		float mexShare = 0.33f;  // off for good once the ally team's finished mexes reach this share of the spots
		float margin = 1.3f;
		float maxShare = 0.6f;
		float minShare = 0.f;  // standing pickets: the reserve never below this share of our raiders
		float postMin = 1.25f;
		float reactSec = 8.f;
		// Siege
		float siegeMin = 2.f;  // siege_min: E counts once the raiders' threat reaches this many of the strongest one
		int siegeHoldFrames = FRAMES_PER_SEC * 10;  // siege_hold_sec: outnumbered holds this long after it last held
		float siegeCommDist = 800.f;  // siege_comm_dist: a counted raider this near the factory calls the commander
		float siegeOffset = 48.f;  // siege_offset: a defence this far past the factory's footprint
		float siegePrevent = 1.f;  // siege_prevent: porcupine.prevent while outnumbered ...
		int siegePreventFrames = FRAMES_PER_SEC * 60;  // siege_prevent_sec: ... and this long after
		float siegeBuildSec = 10.f;  // siege_build_sec: constructors pulled to the defence until they build it this fast
		float siegeZeroDist = 460.f;  // siege_zero_dist: an enemy mobile this near our factory has thr_mod 0 for target
		// picks; a constructor on the factory's defence doesn't flee within it of the job
		int siegeLostFrames = FRAMES_PER_SEC * 60;  // siege_lost_sec: a raider out of sight this long leaves E
	};
	// An asset of ours this second
	struct SAsset {
		enum class Kind: char {MEX, BUILDER, FACTORY};
		Kind kind;
		ICoreUnit::Id unitId;
		springai::AIFloat3 pos;
		float value;  // metal
		int cluster;  // the metal cluster it stands in (a constructor: within its radius), -1: none
		int pocket;  // CChokeMap::GetPockets index, -1: open ground
		bool isDefended;
	};
	// A blob of counted enemies on our ground, tracked across seconds
	struct SIncident {
		int id;
		springai::AIFloat3 pos;  // its seed
		springai::AIFloat3 vel;  // its members' mean velocity, elmos per frame
		float threat;  // its members' x raid_thr_mod, with the count bonus (T)
		float rawThreat = 0.f;  // its members' alone: the measure of our groups' strength (protect's danger)
		std::vector<ICoreUnit::Id> members;  // ascending
		bool isAnswerable;  // CanOpenIncident
		int openFrame;
		// Response
		ICoreUnit::Id goalId = -1;  // the asset it heads for (SAsset::unitId)
		ICoreUnit::Id candId = -1;  // a better pick since candFrame (GOAL_SWITCH_FRAMES)
		int candFrame = -1;
		std::vector<ICoreUnit::Id> conceded;  // the goals it gave up
		springai::AIFloat3 gather = -RgtVector;  // the gathering post; invalid: none
		int gatherFrame = -1;  // when a spot for it was last found (GATHER_KEEP_FRAMES)
	};
	// Where defence groups wait: a post by our undefended mexes and factories
	struct SSlot {
		int id = -1;
		springai::AIFloat3 pos;
		std::vector<int> pocketKey;  // its pocket's choke ids (CChokeMap::SPocket); empty: open ground
		float value = 0.f;  // the undefended metal it covers, x its exposure (RefreshPosts)
		float weight = 0.f;  // its share of D (Split)
		float need = 0.f;  // the strength it should hold (GetSafeThreat's measure)
		float have = 0.f;  // the defence groups' strength there now, and parked solo hunters at a post
		CTravelMap map;  // threat-aware travel from it
	};

	CRaidDefence(CCircuitAI* circuit, const SConfig& cfg);
	~CRaidDefence();

	const SConfig& GetConfig() const { return cfg; }
	bool IsEnabled() const { return cfg.isEnabled; }
	// Enabled, and the window still open (the ally team's mexes haven't reached mex_share yet)
	bool IsOn() const { return cfg.isEnabled && !isOver; }
	// An answerable raid on our ground within protect's zone of pos: a raider there doesn't leave for a guard slot
	bool IsRaidNear(const springai::AIFloat3& pos) const;
	// A main role of ours that defends (matched as guard.roles: its own name or the role it acts as)
	bool IsRole(const CCircuitDef* cdef) const;
	// The ally team's territory, or our held ground once the choke map is ready
	bool IsOurGround(const springai::AIFloat3& pos) const;

	void Update();  // once a second
	void Log();  // RAIDDEF minute, once a minute

	// Events (CMilitaryManager): our assets hit or lost, enemies we killed
	void OnUnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker);
	void OnUnitDestroyed(CCircuitUnit* unit, CEnemyInfo* attacker);
	void OnEnemyKilled(const CEnemyInfo* enemy, int attackerId);
	// It hit one of our mexes, constructors or factories within the last ATTACKER_FRAMES
	bool IsRecentAttacker(ICoreUnit::Id id, int frame) const;

	// Siege, each second while on (see above)
	struct SSiege {
		float enemy = 0.f;  // E: per player of the ally team
		float mobile = 0.f;  // our armed mobiles' power, commanders aside
		float cover = 0.f;  // the turret cover at the factory
		ICoreUnit::Id factoryId = -1;  // our factory nearest the raiders; -1: none
		springai::AIFloat3 pos;  // the counted raider nearest the factory (its last spot while none is in sight)
		float nearThreat = 0.f;  // near: the counted raiders' threat in sight within 2 x siege_comm_dist of the factory
		bool isOutnumbered = false;  // E > mobile
		bool isShort = false;  // a defence at the factory is due
		bool isCommCalled = false;
	};
	const SSiege& GetSiege() const { return siege; }
	// siege_zero_dist: the threat at pos (as unit sees it) of the enemy mobiles that near our factories this second,
	// which have thr_mod 0 for target picks; a pick takes it off the threat it reads
	float GetFreeThreatAt(CCircuitUnit* unit, const springai::AIFloat3& pos) const;
	// porcupine.prevent is siege_prevent while outnumbered and siege_prevent_sec after
	bool IsPreventCut(int frame) const {
		return (outnumberedFrame >= 0) && (frame - outnumberedFrame <= cfg.siegePreventFrames);
	}

	float GetT() const { return threatT; }
	float GetB() const { return threatB; }
	float GetBmax() const { return threatBmax; }
	float GetOneRaider() const { return oneRaider; }
	float GetD() const { return needD; }
	float GetR() const { return reserveR; }
	const std::vector<SAsset>& GetAssets() const { return assets; }
	const std::vector<SIncident>& GetIncidents() const { return incidents; }

	// Tier 1 (CMilitaryManager::DefaultMakeTask, after guard slots): while the reserve is short, a new raider of the
	// roles starts a defence group at the post short the most that it can reach; beside a raid (isRaidNear), even a
	// full reserve takes it. nullptr: not wanted
	IFighterTask* MakeTask(CCircuitUnit* unit, bool isRaidNear = false);
	const std::vector<SSlot>& GetSlots() const { return slots; }
	const SSlot* FindSlot(int id) const;  // nullptr: no such slot (any more)
	bool HasRoom(int slotId) const;  // the slot holds less than it needs
	// Seconds from the slot to pos at speed (elmos per second): its travel map when that is ready, for this movement
	// type and reaches pos, else the straight line. < 0: no such slot
	float GetSlotSec(int slotId, int mobileId, const springai::AIFloat3& pos, float speed) const;
	// The builder flee's extra spots: the posts that hold defence groups
	void FillFleeSpots(F3Vec& out) const;
	// The travel map of the post at pos when it is ready and for this movement type; nullptr: none
	const CTravelMap* GetPostMap(const springai::AIFloat3& pos, int mobileId) const;

private:
	static constexpr int SEEN_FRAMES = FRAMES_PER_SEC * 20;
	static constexpr float FADE_FRAMES = FRAMES_PER_SEC * 15.f;
	static constexpr int GROUND_KEEP_FRAMES = FRAMES_PER_SEC * 5;
	static constexpr float COMM_JOIN_DIST = 600.f;
	static constexpr float BMAX_HALF_FRAMES = FRAMES_PER_SEC * 60.f;
	static constexpr float DEFENDED_KEEP = 0.8f;
	static constexpr float INCOME_SEC = 60.f;
	static constexpr float COST_SHARE = 0.5f;
	static constexpr int ATTACKER_FRAMES = FRAMES_PER_SEC * 5;
	static constexpr int COVER_FRAMES = FRAMES_PER_SEC * 5;  // the turret cover test's interval
	static constexpr int STATE_LOG_FRAMES = FRAMES_PER_SEC * 10;
	static constexpr float EXPOSED_MOD = 2.f;  // a site's value x (1 + this x its exposure, 0 at our base, 1 at theirs)
	static constexpr float RAIDED_MOD = 2.f;  // ... x this while a raider hit a mex of its cluster in RAIDED_FRAMES
	static constexpr int RAIDED_FRAMES = FRAMES_PER_SEC * 180;
	static constexpr size_t MAX_SLOTS = 6;
	static constexpr int POST_FRAMES = FRAMES_PER_SEC * 10;
	static constexpr int POST_COUNT_FRAMES = FRAMES_PER_SEC * 20;
	static constexpr float POST_MOVE_DIST = 400.f;
	static constexpr float POST_JOIN_SEC = 15.f;
	static constexpr float HUNTER_PARK_DIST = 400.f;  // a solo hunter this near its parking spot is parked
	static constexpr int SPLIT_FRAMES = FRAMES_PER_SEC * 5;
	static constexpr float RECRUIT_SHORT = 0.8f;
	static constexpr int TIER2_FRAMES = FRAMES_PER_SEC * 2;
	static constexpr float WHOLE_GROUP_MOD = 1.5f;
	static constexpr float RELEASE_RATIO = 0.7f;
	static constexpr int RELEASE_FRAMES = FRAMES_PER_SEC * 5;
	static constexpr int RELEASE_IMMUNE_FRAMES = FRAMES_PER_SEC * 30;
	static constexpr int NOGO_HALF_FRAMES = FRAMES_PER_SEC * 45;
	static constexpr float GOAL_TRACK_DIST = 600.f;
	static constexpr float GOAL_TRACK_SPEED = 0.5f;  // a blob slower than this (elmos per frame) has no track: nearest
	static constexpr int GOAL_SWITCH_FRAMES = FRAMES_PER_SEC * 3;
	static constexpr float GATHER_STEP = 150.f;

	static constexpr int GATHER_KEEP_FRAMES = FRAMES_PER_SEC * 3;

	struct SCounted;
	struct SCluster {  // a metal cluster's cover, every COVER_FRAMES
		bool hasMex = false;  // one of our finished mexes stands there
		bool isDefended = false;
		float cover = 0.f;  // at its weakest mex
		std::vector<ICoreUnit::Id> turrets;  // those covering it when it was found defended
	};
	struct SFactoryCover {
		bool isDefended = false;
		std::vector<ICoreUnit::Id> turrets;
	};
	struct STurret {
		ICoreUnit::Id id;
		springai::AIFloat3 pos;
		float range;
		float power;
	};

	void CheckWindow(int frame);
	// Counted enemies anywhere and on our ground; oneRaider
	void CollectEnemies(int frame, std::vector<SCounted>& outAll, std::vector<SCounted>& outGround);
	void UpdateIncidents(int frame, std::vector<SCounted>& ground);
	void UpdateBmax(std::vector<SCounted>& all);
	void UpdateCover(int frame);  // the clusters' and factories' turret cover
	void CollectAssets(int frame);
	// One pass over our raiders of the roles: defenderAreas, the share defending (the minute line), and returns a rep:
	// one of the most common movement type among them (posts and travel maps are for it); nullptr: none
	CCircuitUnit* ScanRaiders();
	bool CanOpenIncident(const SIncident& incident) const;
	// The nearest undefended asset within radius of pos, nullptr: none
	const SAsset* FindUndefended(const springai::AIFloat3& pos, float radius) const;
	float GetRaidStrength(int* outUnits = nullptr) const;  // our raid groups' GetSafeThreat summed, and their units
	int GetPocketAt(const springai::AIFloat3& pos) const;  // CChokeMap pocket whose inner side holds pos, -1: none
	void CountPocketInner();  // pocketInner, once per update
	bool IsPocketHeld(int pocket) const;  // the army holds all its entrances (CFrontline::GetHolds)
	float GetCoverAt(const springai::AIFloat3& pos, std::vector<ICoreUnit::Id>* outTurrets) const;
	bool IsCoverKept(const std::vector<ICoreUnit::Id>& turrets) const;  // none of them gone
	void UpdateSiege(int frame);
	void LogState(int frame);

	// Reserve
	void UpdateReserve(int frame, CCircuitUnit* rep);
	void RefreshPosts(int frame, CCircuitUnit* rep);
	springai::AIFloat3 GetPocketPost(int pocket, const springai::AIFloat3& centre, CCircuitUnit* rep,
			const SSlot* prev) const;
	void Split();  // the posts' weights
	void CountHave(int frame);  // R and each post's have; a group without a post gets one
	void Rebalance(int frame);
	void Recruit(int frame);  // tier 2
	void Release(int frame);
	void ReleaseAll(int frame);
	void ReleaseGroup(CRaidDefendTask* group, int frame);
	CRaidDefendTask* NewGroup(const SSlot& slot);
	// The slot nearest pos by its travel that passes isOk and that a unit in area reaches; nullptr: none
	SSlot* FindNearestSlot(STerrainMapArea* area, int mobileId, const springai::AIFloat3& pos, float speed,
			const std::function<bool (const SSlot&)>& isOk, float* outSec = nullptr);
	SSlot* FindSlotToEdit(int id);
	float GetSlotSec(const SSlot& slot, int mobileId, const springai::AIFloat3& pos, float speed) const;
	bool IsReleased(const CCircuitUnit* unit, int frame) const;  // released within RELEASE_IMMUNE_FRAMES
	static bool IsCalm(const CRaidTask* group, int frame);  // no target, not fleeing, not acting or gathering for protect

	// Response
	void UpdateResponse(int frame, CCircuitUnit* rep);  // the incidents' goals and gathering posts, sent to protect
	void UpdateGoal(SIncident& inc, int frame);
	const SAsset* PickGoal(const SIncident& inc) const;  // nullptr: none
	const SAsset* FindAsset(ICoreUnit::Id unitId) const;  // an undefended asset; nullptr: none (any more)
	springai::AIFloat3 GetGather(const SIncident& inc, const springai::AIFloat3& goal, CCircuitUnit* rep) const;

	CCircuitAI* circuit;
	SConfig cfg;
	bool isOver;  // the window closed

	float threatT;
	float threatB;
	float threatBmax;
	float oneRaider;
	float needD;
	float floorD;  // standing pickets: min_share of our raiders, in whole units
	unsigned int raiderCount;  // our raiders of the roles, whatever their task (ScanRaiders)
	unsigned int defendingCount;  // ... of them in defence groups
	float oneOurs;  // one of our raiders' strength (GetSafeThreat's measure): the reserve's mean per defending unit
	int nextIncidentId;
	std::vector<SIncident> incidents;  // threat descending
	std::unordered_map<ICoreUnit::Id, int> groundFrames;  // enemy id -> the frame it was last on our ground

	int coverFrame;
	std::vector<STurret> turrets;
	std::vector<SCluster> clusters;  // by metal cluster index
	std::map<ICoreUnit::Id, SFactoryCover> factoryCovers;
	std::vector<SAsset> assets;
	struct SArea {
		STerrainMapArea* area;
		float range;
	};
	std::vector<SArea> defenderAreas;  // the areas our raiders of the roles move in, with their longest range there
	std::vector<int> pocketInner;  // CChokeMap pocket -> its inner region count

	std::unordered_map<ICoreUnit::Id, int> attackers;  // enemy id -> the frame it last hit one of our assets
	std::unordered_map<int, int> raidedFrames;  // metal cluster -> the frame a counted enemy last hit a mex there
	SSiege siege;
	std::vector<ICoreUnit::Id> freeEnemies;  // the enemy mobiles by our factories, this second (GetFreeThreatAt)
	float oneSiege;  // the most threat one counted enemy has shown (siege_min)
	int outnumberedFrame;  // the last frame the outnumbered test passed; -1: never
	int stateLogFrame;

	// Reserve
	std::vector<SSlot> slots;  // the posts, at most MAX_SLOTS
	int nextSlotId;
	int postFrame;  // RefreshPosts
	int pendingPostCount;  // a new post count (-1: none), and since when (POST_COUNT_FRAMES)
	int pendingPostFrame;
	int splitFrame;
	float splitD;  // D and the pickets at the last split: a wave starts or ends when D leaves the pickets or meets them
	float splitFloorD;
	float reserveR;
	int shortFrame;  // R < RECRUIT_SHORT x D since this frame; -1: not short
	int surplusFrame;  // R > D / RELEASE_RATIO since this frame; -1: no surplus
	std::unordered_map<ICoreUnit::Id, int> releasedFrames;  // unit id -> the frame it was released

	// RAIDDEF minute
	float lostMetal;  // our assets killed by counted enemy roles
	float defendKills;  // enemy raider metal killed by defence groups
	float raidKills;  // metal killed by raid groups on enemy ground (not ours)
	float shareSum;  // the share of our raid-role units in defence groups, summed per second
	int shareSamples;
};

} // namespace circuit

#endif // SRC_CIRCUIT_MODULE_RAIDDEFENCE_H_
