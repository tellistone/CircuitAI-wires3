/*
 * FleeReach.h
 *
 *  quota.flee_reach: raid and raid defence groups don't flee from an enemy that can't reach firing range of
 *  them before they could turn and leave (time to fire), counting the terrain and structures it must go round and the
 *  turn it must make first, as long as they keep a way out (the escape cone)
 *
 *  Created on: Dec 13, 2026
 *      Author: Claude
 */

#ifndef SRC_CIRCUIT_TASK_FIGHTER_FLEEREACH_H_
#define SRC_CIRCUIT_TASK_FIGHTER_FLEEREACH_H_

#include "task/fighter/FighterTask.h"
#include "unit/CoreUnit.h"

#include "AIFloat3.h"

#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace circuit {

class CCircuitAI;
class CCircuitDef;
class CCircuitUnit;
class CEnemyInfo;
class CFootprintGrid;
struct STerrainMapMobileType;

/*
 * The enemies around a runner at pos that can fire at ground units and are a threat on the raid view (raid_thr_mod 0:
 * none): the mobile ones in sight, each heading for wherever it runs, and the turrets we know of. Aircraft can't be
 * outrun, so they count only against a far goal (GetLead): the threat map has them where they are. headStart (seconds):
 * the chasers move this long before we do (our turn round); with one, those lost from sight and radar in the last
 * MEMORY_SEC count too, as far on as they can be by now
 */
class CFleeChasers {
public:
	CFleeChasers(CCircuitAI* circuit, const springai::AIFloat3& pos, float speed, float headStart = 0.f);

	static constexpr float MIN_RUN = 500.f;  // elmos: a run is at least this long, so it never stops short
	// How far short of p the nearest weapon range is when we get there in sec seconds (elmos; below 0: they get us). Below 0
	// too in a turret's range, or nearer to a turret that has us in range already
	// maxSpeed (elmos per second): faster chasers count at this
	float GetLeadAt(const springai::AIFloat3& p, float sec, float maxSpeed = std::numeric_limits<float>::max()) const;
	// Being there then costs: 1 for each enemy that gets us, and 1 more for each RUN_LEAD it is ahead. Added up, so that
	// one we can't get away from (artillery) doesn't hide the others
	float GetFireAt(const springai::AIFloat3& p, float sec, float maxSpeed) const;
	// The least on the straight run to p: MIN_RUN into it (so never past a chaser on the way to a far p) and at its end,
	// and where it comes nearest to a turret
	float GetLead(const springai::AIFloat3& p) const;

	struct SChaser {
		CEnemyInfo* enemy;
		springai::AIFloat3 pos;
		float range;
		float speed;  // elmos per second
	};
	const std::vector<SChaser>& GetMobile() const { return chasers; }  // on the ground
	const std::vector<SChaser>& GetTurrets() const { return turrets; }

private:
	static constexpr float SIGHT = 1500.f;  // elmos: farther ones don't matter yet
	static constexpr float MEMORY_SEC = 3.f;
	std::vector<SChaser> chasers;
	std::vector<SChaser> aircraft;
	std::vector<SChaser> turrets;
	springai::AIFloat3 pos;
	float speed;
	float headStart;
};

/*
 * One group's discount (its raid, raid defence or cluster task owns it): the enemies whose threat its danger check leaves out
 */
struct SFleeState {
	struct SExcl {
		ICoreUnit::Id id;
		springai::AIFloat3 pos;  // where it was at the evaluation
		float speed;  // elmos per second
		float reach;  // its firing range at us, the height bonus and a ready jump included
		float margin;  // elmos, a radar contact's error included
	};
	std::vector<SExcl> excluded;  // by id
	std::map<ICoreUnit::Id, int> banned;  // hit us while left out: no discount until the frame
	springai::AIFloat3 escapeDir;  // the middle of the most exposed cluster's widest run of open rays (2D, unit)
	float tau = 0.f;  // our reaction time, seconds: a check's gap and our turn round
	float speed = 0.f;  // the group's lowest speed, elmos per second
	int evalFrame = -1;
	int pollFrame = -1;  // the poll's last check
	bool isForce = false;  // a hit from a left-out enemy: evaluate again on the next frame
	bool isConeOpen = false;  // the last cone passed (keep threshold applies)
	bool wasHolding = false;  // the evaluation before this one left an enemy out
	bool isLapsed = false;  // the discount lapsed into danger at the last check: the flee may move at once
	bool lastDanger = false;  // the last check's danger, discount applied (the poll runs Update when it turns on)
	int checkFrame = -1;  // the last OnDangerCheck (a poll and the Update it runs check twice in a frame: counted once)
	springai::AIFloat3 haven = -RgtVector;  // flee refuge, cached
	int havenFrame = -1;
	// soft_flee: re-engagements of a target after a lapse
	std::map<ICoreUnit::Id, std::pair<int, int>> reengaged;  // count, first frame
	// The log's episodes: danger left out, until the flee or the danger is gone
	bool isEpisode = false;
	int episodeFrame = -1;
	float dealt = 0.f;  // metal value of the damage we dealt
	std::vector<std::pair<ICoreUnit::Id, float>> startValues;  // our units at the start, health x cost
	int lostToExcl = 0;

	bool IsHolding() const { return !excluded.empty(); }
	const SExcl* FindExcl(ICoreUnit::Id id) const;
};

class CFleeReach {
public:
	enum class Mode: char {OFF, LOG, ON};
	struct SConfig {
		Mode mode = Mode::OFF;
		bool isRaid = true;
		bool isRaidDefend = true;
		bool isCluster = true;  // cluster attacks (CClusterAttackTask): their ratio and fall-back test (quota.cluster)
		float catchRatio = 0.95f;  // only enemies slower than this x our speed are left out
		int pollFrames = 6;  // a scout or a group it covers checks its danger this often
		float grantSec = 0.2f;  // a new enemy is left out only with this much time to spare
		float coneSec = 3.f;  // the cone's rays run this long at our speed
		float coneMinDeg = 90.f;  // a cone at least this wide grants; half of it keeps
		bool isTerrainSearch = true;
		bool isTurnCredit = true;
		std::set<std::string> never = {"jumpsumo"};
		bool isSoftFlee = false;
		bool isPathAhead = false;
		float scoutWarnSec = 1.5f;  // scouts flee from the enemies that can fire at them this soon (CanFireSoon)
	};

	CFleeReach(CCircuitAI* circuit, const SConfig& cfg);
	~CFleeReach();

	const SConfig& GetConfig() const { return cfg; }
	bool IsOn() const { return cfg.mode == Mode::ON; }
	bool IsActive(IFighterTask::FightType type) const;

	/*
	 * Which enemies whose threat reaches the group's units it may leave out of its danger check now. Each enemy is
	 * judged against its nearest unit of ours: the seconds before it can fire there (straight, round terrain and
	 * structures, after its turn) against our reaction time (+ grant_sec for an enemy not left out before). Then the
	 * escape cone, from each cluster of units toward the haven: if any cluster has no wide enough run of rays that the
	 * remaining enemies can't cut off, nothing is left out. moveGoal: where the group heads (-RgtVector: unknown);
	 * gapFrames: frames between the group's danger checks while it holds a discount
	 */
	void Evaluate(SFleeState& state, const std::set<CCircuitUnit*>& units, const springai::AIFloat3& moveGoal,
			const springai::AIFloat3& haven, int gapFrames, int frame);
	// The left-out enemies' threat at pos as drawn on the unit's layer (CThreatMap::GetDrawnThreatAt), but for those
	// already left out for the unit by raid defence (riot_ignore_raiders; isTargetPick: also siege_zero_dist)
	float GetExclThreatAt(const SFleeState& state, CCircuitUnit* unit, const springai::AIFloat3& pos,
			bool isTargetPick) const;
	// The same, of those that can't fire on spot within sec (straight line): a path point we reach later, or a firing
	// spot we hold until the target dies
	float GetExclThreatAtSpot(const SFleeState& state, CCircuitUnit* unit, const springai::AIFloat3& cellPos,
			const springai::AIFloat3& spot, float sec, bool isTargetPick) const;

	// A danger check of the group: raw (everything counts) and with the discount. Counts and the log's episodes
	void OnDangerCheck(SFleeState& state, const std::set<CCircuitUnit*>& units, bool isRawDanger, bool isDanger,
			int frame);
	// One of the group's units was hit: a left-out attacker is banned for BAN_FRAMES, the group checks again next frame
	void OnUnitDamaged(SFleeState& state, CEnemyInfo* attacker, int frame);
	void OnUnitDestroyed(SFleeState& state, CEnemyInfo* attacker);
	// One of our units damaged an enemy (metal value dealt, for the log's episodes)
	void OnEnemyDamaged(SFleeState& state, CEnemyInfo* enemy, float damage);
	// soft_flee: may the group come back for this target after a lapse (at most 2 times in 30 s)?
	bool IsReengageAllowed(SFleeState& state, ICoreUnit::Id targetId, int frame) const;
	// Where an escape from a lapsed discount moves at once: along escapeDir, coneSec at our speed (on the map)
	springai::AIFloat3 GetEscapePos(const SFleeState& state, const springai::AIFloat3& pos) const;

	// Its firing range at a unit of ours at height y (the height bonus, a ready jump, a commander's fitted weapons);
	// < 0: unknown (no discount)
	float GetReach(CEnemyInfo* enemy, float y) const;

	// scout_warn_sec: can a mobile enemy of at least minThreat (x its raid_thr_mod: more than the scout can take, as
	// everywhere scouts judge threat) fire at it that soon (CanFireSoon)? Further out than the threat map draws it when
	// they close on each other. Or are such enemies closing its ways out (IsCutOff)?
	// No enemy aircraft; a scout that flies or is a mobile bomb: never
	bool IsScoutDanger(CCircuitUnit* unit, const springai::AIFloat3& pos, float minThreat);
	// The threat at pos, where the scout is, of the mobile enemies in sight that can't fire at it that soon.
	// 0 for aircraft
	float GetLateThreatAt(CCircuitUnit* unit, const springai::AIFloat3& pos);
	// The scout's run from its chasers: the way itself is searched, so every step of it is judged by where they can be by
	// the time it is there, slow climbs counted (GetLeadAt), and by the danger there now. It ends at least RUN_MIN away
	// (when there is such a way), with the most lead (RUN_LEAD is enough) and rather toward aim. oldEnd: the end of the
	// run it is on (kept unless another is clearly better), or invalid. False: no way out
	bool FindRun(CCircuitUnit* unit, const CFleeChasers& chasers, const springai::AIFloat3& aim,
			const springai::AIFloat3& oldEnd, const std::function<bool (const springai::AIFloat3&)>& isDanger, F3Vec& outWay);
	// Every now and then: drops what is no longer used
	void Prune(int frame);

	void AddPoll() { ++cntPolls; }
	void AddAvoided() { ++cntAvoided; }
	void Log();  // FLEE_REACH, every 60 s beside RAID

	static constexpr int BAN_FRAMES = FRAMES_PER_SEC * 5;
	static constexpr float MARGIN = 32.f;  // elmos: a buffer on every reach
	static constexpr float RADAR_MARGIN = 64.f;  // more for a radar-only contact (the engine's radar error)
	static constexpr float STALE_SEC = 0.2f;  // enemy positions are this old at most (staggered updates)
	static constexpr float SEARCH_VALID_SEC = 0.5f;  // a terrain search's answer holds this long
	static constexpr int SEARCH_CAP = 8;  // terrain searches a frame
	static constexpr int SEARCH_MAX_CELLS = 64;  // the window: 1024 elmos each way
	static constexpr float CLUSTER_DIST = 128.f;  // our units this close share a cone
	static constexpr int CONE_RAYS = 9;  // 22.5 degrees apart, +-90 around the haven
	static constexpr float CONE_STEP = 16.f;
	static constexpr float BLIP_RANGE = 250.f;  // a radar blip of unknown type blocks the cone as if it had this range
	static constexpr float COMM_RANGE = 350.f;  // a commander with unread weapons blocks it as if it had this range
	static constexpr int RUN_SQUARES = 16;  // FindRun: threat map squares (64 elmos) each way
	static constexpr float RUN_MIN = 800.f;  // elmos: shorter, an enemy that cuts it off further on isn't seen in time
	static constexpr float RUN_HEAD_START = 1.f;  // seconds: our turn round and pick-up (CFleeChasers)
	static constexpr float RUN_LEAD = 300.f;  // elmos
	static constexpr float RUN_CAUGHT_COST = 4.f;  // times the length
	static constexpr float RUN_AIM_SHARE = 0.4f;  // of the way toward aim, in lead: it keeps runs off the map edge
	static constexpr int REENGAGE_MAX = 2;  // soft_flee: a target taken again after a lapse at most this often ...
	static constexpr int REENGAGE_FRAMES = FRAMES_PER_SEC * 30;  // ... in this long

private:
	struct SEnemyCache {
		CCircuitDef* cdef = nullptr;
		float speedMult = 1.f;  // rules params, read in LOS
		int speedFrame = -FRAMES_PER_SEC;
		springai::AIFloat3 dir[2];  // heading samples (2D, unit), newest first
		int dirFrame[2] = {-1, -1};
		int seenFrame = -1;
	};
	struct SSearch {
		float sec;
		int frame;
		float radius;
	};
	struct SBlocker {
		springai::AIFloat3 pos;
		float speed;
		float reach;
	};

	SEnemyCache& GetCache(CEnemyInfo* enemy, int frame);
	float GetEnemySpeed(CEnemyInfo* enemy, SEnemyCache& cache, int frame);
	float GetTurnOmega(CCircuitDef* cdef);
	const STerrainMapMobileType* GetMobileType(CCircuitDef* cdef) const;
	// Seconds from the turn it must make: it heads off the line to us, steadily, at speed (TurnCredit)
	float GetTurnCredit(CEnemyInfo* enemy, SEnemyCache& cache, const springai::AIFloat3& to, float speed, float gap,
			int frame);
	// Seconds before it can fire within radius of to, round the solid cells; < 0: not searched (straight blocked
	// nowhere, the cap, or no grid)
	float GetTerrainSec(CEnemyInfo* enemy, CCircuitUnit* nearest, float radius, float speed, int frame);
	void RecordHeading(CEnemyInfo* enemy, SEnemyCache& cache, int frame);  // for GetTurnCredit
	// Can it fire at the scout at pos within scout_warn_sec, coming at it at full speed after the turn it must make
	// (GetTurnCredit), round terrain and structures (GetTerrainSec), while the scout moves on at vel (elmos per second)?
	bool CanFireSoon(const CFleeChasers::SChaser& c, CCircuitUnit* unit, const springai::AIFloat3& pos,
			const springai::AIFloat3& vel);
	// The widest run of open rays from pos (CONE_RAYS around dir to haven): rays, and the middle's direction
	int CastCone(const springai::AIFloat3& pos, const springai::AIFloat3& havenDir, const STerrainMapMobileType* mt,
			const std::vector<SBlocker>& blockers, float speed, float tau, springai::AIFloat3& outDir);
	// As the groups' cone: of the ways out on the far side from the nearest enemy of at least minThreat, is less than
	// cone_min_deg still open for cone_sec, and more without those enemies? Faster ones don't count (nothing outruns them)
	bool IsCutOff(CCircuitUnit* unit, const CFleeChasers& chasers, const springai::AIFloat3& pos, float minThreat);
	void EndEpisode(SFleeState& state, bool isFlee, int frame);

	CCircuitAI* circuit;
	SConfig cfg;
	std::set<int> neverIds;  // CCircuitDef::Id
	std::unique_ptr<CFootprintGrid> grid;
	std::unordered_map<ICoreUnit::Id, SEnemyCache> enemyCache;
	std::map<std::pair<ICoreUnit::Id, ICoreUnit::Id>, SSearch> searches;  // enemy, our unit
	std::unordered_map<int, float> omegas;  // def id: turn rate, radians per second
	std::vector<float> scratch;
	int searchFrame = -1;
	int searchCount = 0;  // this frame
	int pruneFrame = 0;

	// Last 60 s (Log)
	int cntChecks = 0;  // danger checks with an enemy to leave out
	int cntAvoided = 0;  // flees the discount avoided
	int cntStraight = 0;  // enemies left out: on the straight time
	int cntTerrain = 0;  // ... only round terrain or structures
	int cntTurn = 0;  // ... only after its turn
	int cntCone = 0;  // evaluations cancelled by the cone
	int cntFast = 0;  // enemies too fast to leave out
	int cntPolls = 0;
	int cntCutOff = 0;  // scouts' checks that found their ways out closing (IsCutOff)
	int cntLate = 0;  // enemies whose threat a scout stood in that can't fire at it in time (GetLateThreatAt)
	int cntSearches = 0;
	int cntSearchCapped = 0;
	double searchMs = 0.0;
	double searchMaxMs = 0.0;
	int cntEpisodes = 0;
	int cntEpisodeFlee = 0;
	float epDealt = 0.f;
	float epTaken = 0.f;
	int epLost = 0;
	int epLostToExcl = 0;
};

} // namespace circuit

#endif // SRC_CIRCUIT_TASK_FIGHTER_FLEEREACH_H_
