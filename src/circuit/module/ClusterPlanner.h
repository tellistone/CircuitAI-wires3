/*
 * ClusterPlanner.h
 *
 *  Created on: Dec 17, 2026
 *      Author: Claude
 */

#ifndef SRC_CIRCUIT_MODULE_CLUSTERPLANNER_H_
#define SRC_CIRCUIT_MODULE_CLUSTERPLANNER_H_

#include "module/ArrivalMap.h"
#include "task/fighter/Cluster.h"
#include "task/fighter/FighterTask.h"
#include "task/fighter/FleeReach.h"
#include "unit/CoreUnit.h"
#include "util/Defines.h"

#include "AIFloat3.h"

#include <deque>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace circuit {

class CCircuitAI;
class CCircuitDef;
class CCircuitUnit;
class CClusterRaidTask;
class CEnemyInfo;
class IFighterTask;
class IUnitTask;
class ISquadTask;
struct SFleeState;

/*
 * Cluster attacks (quota.cluster): the first fights, won together. Owned by CMilitaryManager, which runs Update every
 * frame (the pass every 6 frames, new clusters' first orders in between).
 *
 * Each pass:
 * - Near: one of our included units is near an enemy when a mobile armed enemy in radar or LOS that it can hit could be
 *   within the longer of the two weapon ranges within 2 s at their combined speed (3 s to stop being near), or it was hit
 *   in the last 2 s. The commander: a mobile armed enemy in radar or LOS has it within that enemy's weapon range, or it
 *   was hit.
 * - Link: from the near units (seeds), any included unit whose time to meet a member (distance over the two speeds) is
 *   within join_sec joins; members of one cluster stay linked within keep_sec. A unit joins only if it could reach a
 *   seed within horizon_sec, and only units on the same move area link. A connected group of 2 or more is a candidate.
 *   Nobody leaves a cluster that falls back.
 * - Match: each candidate goes to the existing cluster attack holding the largest share of its strength (a split: the
 *   other part gets a new one; a merge: the stronger takes everyone, the other ends releasing nobody).
 * - Judge (Judge): the ratio of our strength to theirs at the fight point, each unit counted by its travel time to
 *   weapon range of it. FIGHT at or above the line, FALL BACK below it under threat, else HOLD. A new candidate on HOLD
 *   lends nobody; a cluster on HOLD releases everyone. Raiding and scouting squads among them hold its enemies as targets
 *   for 1 s. A FALL BACK lasts only while under fire (IsUnderFire: hit lately, or an enemy that can fight within its
 *   range + CLEAR_SEC of its walk of a member): clear, the cluster is released (a new candidate forms none). A member
 *   idle in a fall back (IsIdleInFallBack) goes back to its squad at once.
 * - Lend (per unit, the squad keeps the rest) and release (back to the squad it came from, if that squad is within
 *   horizon_sec; else a new task). Loans always name the unit's squad, never a cluster.
 * - Raid mode (StartRaid): a candidate whose units are all raiders and scouts (escorts aside, no commander), off our
 *   ground (CRaidTask::IsHomeGround; to start, its centre and its fight point; to stay, either), is a raid group
 *   (CClusterRaidTask): the raid group's rules decide its targets, engage and escape, with no Decide, fall back, cornered
 *   or HOLD. The planner keeps who is in it, its release (no member near, or no target and no escape for release_sec)
 *   and the debug view. Escorts stay with their squads. Out of it (another kind of unit joins, or it is on our ground):
 *   judged afresh as a cluster attack.
 *
 * Included: scouts, raid groups, attack groups, raid defence (raid defend, guard and defend tasks), the commander (by
 * its commander-attack gates) and set-piece groups still waiting. Escorts (unarmed support, anti-air only) follow their
 * squad once all its other units are lent. Anti-air (an anti-air squad's units, an attack group's anti-air escorts) also
 * joins, whatever its squad does, a candidate that enemy aircraft threaten, while they do; it counts against their
 * aircraft's threat only, up to it (an attack group's quota.escort.no_aa_power), as anti-air turrets do. Aircraft play
 * no other part: ours are never members, theirs neither make units near nor are targets. Not included: artillery,
 * anti-heavy, aircraft, builders, retreating units, a set piece released onto its target, a commander attack's units.
 */
class CClusterPlanner {
public:
	using Verdict = CCluster::Verdict;
	// flee_check: what makes a cluster attack fall back. RATIO: the ratio below its line, threatened or hit (Decide,
	// DecideFlee); RAID: the raid group's escape check alone (IsRaidFleeDanger), the ratio deciding only fight or hold;
	// EITHER: either. A new contact (no task yet) always goes by the ratio
	enum class FleeCheck: char {RATIO = 0, RAID, EITHER};
	// fall_back: how it falls back (once neither cornered nor clear). GROUP: together to its fall back point
	// (CClusterAttackTask::FallBack); RELEASE: back to its squads at once, holding those enemies as fled from; RAID: a
	// cluster of raiders and scouts only (IsRaidOnly) as a raid group (CClusterRaidTask), whose escape and re-engage
	// rules take over until the planner releases it or another kind of unit joins; any other cluster as a GROUP
	enum class FallBack: char {GROUP = 0, RELEASE, RAID};
	static const char* FleeCheckName(FleeCheck v);
	static const char* FallBackName(FallBack v);
	struct SConfig {
		bool isEnabled = false;
		float joinSec = 3.f;  // time to meet to join a cluster
		float keepSec = 3.5f;  // ... to stay in one
		float engage = 1.1f;  // ratio to start fighting, away from raid defence's ground
		float keep = 0.8f;  // ratio to keep fighting, away from raid defence's ground
		float horizonSec = 10.f;
		float releaseSec = 1.f;  // no member near an enemy, or no target while fighting, this long: release
		bool isDraw = true;  // the debug view (with debug_log)
		bool isOneSquad = false;  // one_squad: a contact within one squad forms a cluster too (else it fights as itself)
		bool isScoutHome = false;  // scouts_home: a scout joins only on home ground (CRaidTask::IsHomeGround)
		float maxRadius = 800.f;  // max_radius: its units within this of its contact (members: KEEP_RADIUS x)
		float nearRange = 600.f;  // near_range: our weapon range counts toward being near an enemy up to this
		FleeCheck fleeCheck = FleeCheck::RAID;  // flee_check: "ratio", "raid" or "either"
		FallBack fallBack = FallBack::RAID;  // fall_back: "group", "release" or "raid"
	};

	CClusterPlanner(CCircuitAI* circuit, const SConfig& cfg);
	~CClusterPlanner();

	const SConfig& GetConfig() const { return cfg; }
	bool IsEnabled() const { return cfg.isEnabled; }

	void Update();  // every frame: the pass every PASS_FRAMES, first orders of new clusters in between
	void Log();  // CLUSTER minute line

	// Events (CMilitaryManager; a hit from CCircuitAI::UnitDamaged, before the modules, never friendly fire)
	void OnUnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker);
	// A member of a cluster falling back went idle (the engine's UnitIdle): released at the next pass (IsIdleInFallBack)
	void OnFallBackIdle(CCircuitUnit* unit);
	void OnUnitDestroyed(CCircuitUnit* unit);
	void OnTaskEnd(IFighterTask* task);  // DequeueTask: no pointer outlives its task
	// A unit left a cluster attack: its loan ends, unless the planner moved it (a release, or another cluster)
	void OnClusterLeave(CCluster* cluster, CCircuitUnit* unit);

	// The task gets no update of its own: dormant (all its units lent), its units walk in to a cluster, or a cluster's
	// task left empty (a death, a retreat: the planner ends it)
	bool IsPaused(const IUnitTask* task) const;
	// The unit is on loan from a task of this type (counted as still on it: scout quotas)
	bool IsLentFrom(const CCircuitUnit* unit, IFighterTask::FightType type) const;
	// Each unit on loan from a squad of this type: still that squad's in the owners' counts (raid defence's reserve,
	// defenders and site guards), or they would recruit more while a cluster fights
	template<typename F> void ForEachLent(IFighterTask::FightType type, F&& fn) const {
		for (const auto& kv : loans) {
			if (kv.second.type == type) {
				fn(kv.first);
			}
		}
	}
	// ... with the squad it goes back to (nullptr: that squad ended)
	template<typename F> void ForEachLoan(IFighterTask::FightType type, F&& fn) const {
		for (const auto& kv : loans) {
			if (kv.second.type == type) {
				fn(kv.first, kv.second.prior);
			}
		}
	}

	// Its units, not to count as help for a cluster on the arrival map next to its own strength; and the squads that map
	// has with them (lent since it was made, or not yet): what is left of a squad helps from the next map on
	void FillOwn(const std::set<CCircuitUnit*>& units, const CArrivalMap& map, CArrivalMap::SOwn& outOwn) const;

	static constexpr int PASS_FRAMES = 6;  // the pass and every verdict: 0.2 s

private:
	// An enemy this pass
	struct SFoe {
		CEnemyInfo* info;  // this pass only
		ICoreUnit::Id id;
		springai::AIFloat3 pos;
		float speed;  // elmos per second
		float range;  // its longest weapon range against ground or water units (ours are: anti-air range doesn't count)
		float threat;  // what it counts for (CEnemyInfo::GetThreat; a fast blip as blip_as)
		int rangeType;  // CCircuitDef::RangeType our units need to hit it
		bool isMobile;
		bool isFlier;  // an aircraft: neither near nor in reach (clusters are ground fights), its threat still counts
		bool isAirThreat;  // an armed flier in radar or LOS: anti-air joins a candidate it threatens (AddEscorts)
		bool isNearSource;  // mobile, armed, not a flier, in radar or LOS: can make a unit of ours near
		bool isRaider;  // a raider or scout (the raid factor)
		bool isTurret;  // an armed static
	};
	// One of our included units this pass
	struct SMate {
		CCircuitUnit* unit;
		IFighterTask* task;  // its task now (nullptr: a commander on its jobs)
		CCluster* cluster;  // its cluster now, or nullptr
		springai::AIFloat3 pos;
		float speed;  // elmos per second
		float range;  // its longest weapon range
		float ranges[3];  // by CCircuitDef::RangeType
		float power;  // power x sqrt(health)
		float raidMod;  // its raid_thr_mod
		bool isNear;
		bool isComm;  // our commander (joins through its gates)
		bool isEscort;  // unarmed support or anti-air only: follows its squad
		bool isAA;  // armed, anti-air only: counts against their aircraft (GetOursAt), joins where they threaten
		bool isStuck;  // a member walking a path and getting nowhere (IsStuck): back to its squad, out for a while
		bool isSetPiece;  // its squad is committed to the set piece, not yet released: the target is the set piece's
		bool isAway;  // away from its home (IsAwayFromHome): no cluster takes it, a member goes back
		int comp;  // its candidate this pass, -1: none
	};
	// Ours that only count (turrets; allies: commander attacks, set pieces released onto their targets)
	struct SOwn {
		springai::AIFloat3 pos;
		float speed;
		float range;
		float power;
		float raidMod;
	};
	// A connected group this pass
	struct SComp {
		std::vector<size_t> mates;  // indices into mates
		CCluster* cluster = nullptr;  // matched, or made for it
		bool hasSeed = false;
		bool isKept = false;  // holds members of a cluster within its release time, or falling back
		float strength = 0.f;
	};
	// The judgement of a group of our units
	struct SJudge {
		springai::AIFloat3 fightPoint = -RgtVector;
		springai::AIFloat3 centre = -RgtVector;
		float radius = 0.f;
		float ours = 0.f;
		float theirs = 0.f;
		float theirsAir = 0.f;  // their aircraft's part of theirs: our anti-air counts up to it
		float arriving = 0.f;
		float ratio = 0.f;
		bool isRaidHeavy = false;
		bool isHit = false;  // a member was hit lately
		bool isThreatened = false;  // an enemy that can catch us could be in range of a member within 2 s
		std::vector<ICoreUnit::Id> reach;
		std::vector<ICoreUnit::Id> excluded;  // flee_reach left these out of theirs
		float reachSec = 2.f;  // reach and threat: NEAR_IN_SEC for a contact, NEAR_OUT_SEC for a cluster
	};
	struct SLoan {
		IFighterTask* prior;  // the squad it goes back to; nullptr: that squad ended
		IFighterTask::FightType type;  // the prior's; SCOUT for a scout on a raid stint (prior: its raid group)
		int frame;
	};
	struct SFled {
		std::vector<ICoreUnit::Id> enemies;
		int frame;
	};
	struct SHealth {
		float share = 1.f;
		int frame = -FRAMES_PER_SEC * 10;
	};

	void Pass();
	int GetHorizonFrames() const;
	float GetWeight(float sec) const;  // 1 within FULL_SEC, falling linearly to 0 at the horizon
	bool IsFleeOn() const;  // quota.flee_reach on for clusters
	void GatherFoes(int frame);
	void GatherMates(int frame);
	float GetHealth(CCircuitUnit* unit, int frame);
	bool IsIncludedTask(const IFighterTask* task) const;
	bool IsNearAny(const SMate& m, int frame) const;
	void BuildComps(int frame);
	const IFighterTask* GetSquadOf(const SMate& m) const;  // where it comes from (compared only)
	// All its units from one squad (escorts aside), none a commander or in a cluster: that squad already fights as one
	bool IsOneSquad(const std::vector<size_t>& members) const;
	void AddEscorts();
	void MatchComps();
	// Our side, theirs, the fight point and the danger tests for these units (task: the cluster they're in, for its
	// walking-in squads; may be nullptr)
	void Judge(const std::vector<size_t>& members, CCluster* cluster, int frame, SJudge& out);
	// isAllArmy: every included unit of ours, not only the members (a fallback point's score)
	// airCap: their aircraft's part of theirs; our anti-air (members', anti-air turrets') counts up to it, as an attack
	// group's (quota.escort.no_aa_power, GetAirShare)
	float GetOursAt(const springai::AIFloat3& point, const std::vector<size_t>& members, CCluster* cluster,
			bool isRaidHeavy, bool isAllArmy, float airCap, float* outArriving = nullptr) const;
	float GetTheirsAt(const springai::AIFloat3& point, const std::vector<ICoreUnit::Id>& excluded,
			float* outRaidShare = nullptr, float* outAir = nullptr) const;
	bool IsThreatened(const std::vector<size_t>& members, const std::vector<ICoreUnit::Id>& excluded, float sec) const;
	// Falling back, still in immediate threat: hit lately, or an enemy that can fight is within its range + CLEAR_SEC
	// of its walk of a member. Clear: the fall back ends (released, or none formed)
	bool IsUnderFire(const std::vector<size_t>& members, const SJudge& j) const;
	void ChooseLines(CCluster::SView& view, const SJudge& j, const std::vector<size_t>& members, int frame);
	bool IsCautious(const std::vector<size_t>& members, int frame, std::set<ICoreUnit::Id>* outFled) const;
	Verdict Decide(const CCluster::SView& view, const SJudge& j, Verdict prev) const;
	Verdict DecideFlee(const CCluster::SView& view, SJudge& j, const std::vector<size_t>& members,
			CCluster* cluster, Verdict prev, int frame);
	// quota.flee_reach on these units (escorts aside) toward the fight point, with its haven; once a pass. false: none
	bool EvaluateFlee(SFleeState& fs, const std::vector<size_t>& members, const SJudge& j, int frame);
	// flee_check: the raid group's escape check (CRaidTask::IsFleeDanger) on a cluster attack's units. outIsChecked:
	// false with no units yet, or a commander in it (its allowance has no limit): the ratio decides
	bool IsRaidFleeDanger(CCluster* cluster, const std::vector<size_t>& members, const SJudge& j, int frame,
			bool& outIsChecked);
	void ApplyJudge(CCluster* cluster, const SJudge& j, Verdict verdict, const std::vector<size_t>& members,
			int frame);
	// FALL BACK: its point (a new one for a new fall back), and whether it is cornered (the point can't be reached
	// before faster enemies catch us; outCatchers: those enemies). task: nullptr for a new contact (its probe view)
	bool PickFallBack(CCluster::SView& view, CCluster* cluster, const std::vector<size_t>& members,
			const SJudge& j, Verdict prev, int frame, std::vector<ICoreUnit::Id>& outCatchers);
	void PickFallbackPos(CCluster::SView& view, CCluster* cluster, const std::vector<size_t>& members,
			const SJudge& j, int frame);
	// quota.arrival_map.retreat: could the cluster fight at pos sec seconds from now, or does an enemy that matches it
	// get there first? The units the map judges by are its members (own, ownPower)
	bool IsTheirs(const CArrivalMap& map, const springai::AIFloat3& pos, float sec, const CArrivalMap::SOwn& own,
			float ownPower, const std::vector<ICoreUnit::Id>& excluded) const;
	bool IsCornered(const CCluster::SView& view, const std::vector<size_t>& members, const SJudge& j,
			std::vector<ICoreUnit::Id>& outCatchers) const;
	// Its units ignore these enemies as near sources for NO_TARGET_FRAMES (SIgnore); isStrict: even within weapon range
	void IgnoreFor(CCluster* cluster, const std::vector<ICoreUnit::Id>& enemies, bool isStrict, int frame);
	void HoldTargets(const std::vector<size_t>& members, const std::vector<ICoreUnit::Id>& enemies, int frame);

	// isRaid: in raid mode from the start (its raid group, NewRaidGroup), else a cluster attack
	CCluster* NewCluster(const std::vector<size_t>& members, bool isRaid, int frame);
	// Raid mode (CClusterRaidTask): every member that fights a raider or scout (escorts aside), none our commander
	bool IsRaidOnly(const std::vector<size_t>& members) const;
	// ... and off our ground (CRaidTask::IsHomeGround): to start, its centre and its fight point (if any); to stay, either
	bool IsRaidModeGround(const SJudge& j, bool isRaidMode) const;
	// The cluster's raid group (CClusterRaidTask), now its task; members: its candidate's (power multiplier)
	CClusterRaidTask* NewRaidGroup(const std::shared_ptr<CCluster>& cluster, const std::vector<size_t>& members,
			int frame);
	// Its units from its cluster attack to a new raid group (escorts back to their squads), and back to a new cluster
	// attack; the old task ends (OnTaskEnd leaves the cluster on)
	void StartRaid(CCluster* cluster, const std::vector<size_t>& members, int frame);
	void StopRaid(CCluster* cluster, int frame);
	void SyncMate(SMate& m) const;  // its task and cluster now
	// The cluster a task is (a cluster attack) or runs for (its raid group); nullptr: none
	static CCluster* ClusterOf(IUnitTask* task);
	// Raid mode's pass: released after release_sec with nothing to hunt, escape or regroup for; else its members lent
	void UpdateRaid(CCluster* cluster, const SComp& comp, const SJudge& j, int frame);
	// A cluster released: its count and log line, the enemies its units ignore (SIgnore) and their squads hold
	// (HoldTargets; not for NO_TARGET, CORNERED), then ReleaseAll and EndCluster. A flee to record: the caller's
	enum class Ending: char {NO_TARGET, CORNERED, CLEAR, FELL_BACK, HOLD};
	void Disband(CCluster* cluster, Ending why, const std::vector<size_t>& members,
			const std::vector<ICoreUnit::Id>& enemies, int frame);
	void Lend(SMate& m, CCluster* cluster, int frame);
	void Release(CCircuitUnit* unit, CCluster* cluster, int frame);
	void ReleaseAll(CCluster* cluster, int frame);
	void EndCluster(CCluster* cluster);  // empty, or merged: ends releasing nobody
	void EndLoan(CCircuitUnit* unit);  // its loan ends (a retreat, a death): a dormant squad with nothing to wait for ends
	void UpdateWalkIns(int frame);
	void StopWalk(IFighterTask* squad, int frame);
	void RecordFlee(const std::vector<size_t>& members, const SJudge& j, int frame);
	void PassFledOn(CCircuitUnit* unit, IFighterTask* task, int frame);  // at release: its squad holds those targets
	void RunPending(int frame);

	void Draw(CCluster* cluster, int frame, bool isForced);
	void ClearDraw(CCluster* cluster);
	void LogVerdict(const CCluster* cluster, const char* what, int frame) const;
	void LogHold(const SComp& comp, const SJudge& j, int frame, const char* what);  // what: "hold", "cornered"

	CCircuitAI* circuit;
	SConfig cfg;
	int passFrame = -PASS_FRAMES;
	int nextId = 1;
	bool isPlannerOp = false;  // the planner moves units itself: OnClusterLeave keeps their loans

	std::vector<SFoe> foes;
	std::vector<SMate> mates;
	std::unordered_map<CCircuitUnit*, size_t> mateIdx;
	std::vector<SComp> comps;
	std::vector<SOwn> turrets;  // read every second
	std::vector<SOwn> aaTurrets;  // anti-air only, by their range against aircraft: count against theirs only
	std::vector<ICoreUnit::Id> commIds;  // our commanders, found every second (each pass looks them up)
	int turretFrame = -FRAMES_PER_SEC;
	std::vector<SOwn> allies;  // fighting beside us under their own orders, counted as ours
	std::unordered_map<ICoreUnit::Id, SHealth> healths;
	// Our unit's last enemy hits (friendly fire never counts): any, the last from an attacker the engine didn't name
	// (the fog), and the last attacker it did name. A named attacker that died since is no reason to fall back
	struct SHit {
		int frame = -1;
		int fogFrame = -1;
		ICoreUnit::Id by = -1;
		int byFrame = -1;
	};
	std::unordered_map<ICoreUnit::Id, SHit> hits;
	std::set<ICoreUnit::Id> wasNear;  // near at the last pass (NEAR_OUT_SEC to stop being near)
	// Units of a cluster released for want of a target: the enemies then in its reach make none of them near (nor do
	// their hits) until 'until', unless within its weapon range, so the same contact doesn't form the same idle cluster.
	// Released so again before 'until' (it re-formed on one in weapon range and still had nothing to pick): strict, the
	// enemies of both releases, not even within weapon range, nor hits from the fog
	struct SIgnore {
		int until;
		std::vector<ICoreUnit::Id> enemies;
		bool isStrict;
	};
	std::unordered_map<ICoreUnit::Id, SIgnore> ignores;  // by our unit
	const SIgnore* GetIgnore(const CCircuitUnit* unit, int frame) const;
	// The attack group's stuck release: a cluster member walking a path (its travel action active) that has moved under
	// STUCK_DIST in STUCK_FRAMES is stuck; it goes back to its squad and joins no cluster for STUCK_BAN_FRAMES. A member
	// idle while its cluster falls back (IsIdleInFallBack) goes back too, and joins none for IDLE_BAN_FRAMES
	bool IsStuck(const SMate& m, int frame);
	// Falling back and not firing (its weapon ready), the fall back on for IDLE_FRAMES: its path done and the engine says
	// idle (OnFallBackIdle), or it has stood (moved under IDLE_DIST) for IDLE_FRAMES, whatever its orders
	bool IsIdleInFallBack(const SMate& m, int frame);
	// Units with a home on our ground stay leashed to it in a cluster too: a raid defence group within FIGHT_RADIUS of
	// its order's goal (a post, the main body's or a detachment's goal), an anchored riot within (1 + riot_leash) x its
	// range of its spot (it hunts within riot_leash x its range of it), a guard within GUARD_LEASH of its builder. A
	// member KEEP_RADIUS x that. Beyond: true (its squad's own orders bring it back)
	// Also true for a scout off home ground (scouts_home)
	bool IsAwayFromHome(const SMate& m, int frame) const;
	struct SMoveCheck {
		springai::AIFloat3 pos;
		int frame;
	};
	std::unordered_map<ICoreUnit::Id, SMoveCheck> moveChecks;  // by our unit, while in a cluster
	std::unordered_map<ICoreUnit::Id, int> stuckUntil;  // by our unit
	std::unordered_map<ICoreUnit::Id, SMoveCheck> idleChecks;  // by our unit, while its cluster falls back
	std::unordered_set<ICoreUnit::Id> idleMarks;  // members gone idle in a fall back since the last pass
	static bool IsIgnored(const SIgnore* ign, ICoreUnit::Id enemyId);
	std::map<CCircuitUnit*, SLoan> loans;
	std::unordered_map<ICoreUnit::Id, SFled> fled;  // flee memory: our unit -> what it fled from
	std::set<CCluster*> clusters;  // alive
	SFleeState scratchFlee;  // a new contact's evaluation
	// A squad walking its units in: the cluster, where they were last sent, and when
	struct SWalk {
		CCluster* cluster;
		springai::AIFloat3 goal;
		int frame;
	};
	std::map<const IFighterTask*, SWalk> walkIns;
	std::deque<CCluster*> pending;  // updates due: new clusters' first orders, at most FIRST_ORDERS a frame
	std::unordered_map<ICoreUnit::Id, int> holdLogFrames;  // LogHold

	// Last 60 s (Log)
	int cntFormed = 0;
	int cntHolds = 0;
	int cntNoTarget = 0;
	int cntStuck = 0;
	int cntFights = 0;
	int cntRaid = 0;  // raid groups (raid mode): formed as one, or a cluster turned one
	int cntFallBacks = 0;
	int cntFallRelease = 0;  // fall_back release: released falling back (or none formed)
	int cntCornered = 0;
	int cntIdle = 0;  // members released idle in a fall back
	int cntClear = 0;  // fall backs ended out of immediate threat (released, or none formed)
	int cntLent = 0;
	int cntReturned = 0;
	int cntNewTask = 0;
	int cntMerges = 0;
	int cntSplits = 0;
	int cntComm = 0;
	int logFrame = 0;
};

} // namespace circuit

#endif // SRC_CIRCUIT_MODULE_CLUSTERPLANNER_H_
