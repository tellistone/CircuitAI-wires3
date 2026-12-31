/*
 * Strategy.h
 *
 *  Created on: Dec 21, 2026
 *      Author: Claude
 */

#ifndef SRC_CIRCUIT_MODULE_STRATEGY_H_
#define SRC_CIRCUIT_MODULE_STRATEGY_H_

#include "module/ArrivalMap.h"
#include "util/Defines.h"

#include "AIFloat3.h"

#include <map>
#include <memory>
#include <utility>
#include <vector>

namespace circuit {

class CCircuitAI;
class CAttackTask;
class IFighterTask;

/*
 * Strategic controller (quota.strategy): where each ground attack group goes when no enemy is within quota.strategy.cap
 * of it. Every interval_sec it races travel times on a coarse grid (CStrategyGrid) to find where our groups cover our
 * assets or catch the enemy's, then recruits just enough groups to each objective to win there. The attack task takes
 * over as soon as its own target search finds something within the cap.
 *
 * Inputs (the main thread's snapshot): every ground attack group, our value (everything no controller on our team
 * moves, ours and allies', and the free mex spots on our held ground at a mex's cost), the enemy's value (every unit
 * and building), a mex of either side with a minute of its income, and the enemy's armed ground mobiles. Out of sight,
 * enemy mobiles fade by quota.enemy_half_life (buildings stay, as the balance counts them). Jobs on the work queue:
 * first the clustering (CEnemyManager::MakeBlobs: our value, their value, their blobs per movement type; a value
 * cluster stands at its member nearest its metal-weighted centre) and the blob maps; then one job for the maps of each
 * movement class of our groups: each group's map on its own threat layer (the one its own checks read: amphibious or
 * surface, squad or plain) out to twice the horizon, target maps (from each value cluster) and the race map with its
 * peaks, on the class's strongest group's layer. Recruitment runs on the main thread when that job returns.
 *
 * One force model, CAttackBalance's: unit power, a weight by arrival max(0, 1 - t / horizon) with t an enemy's time to
 * come within range (GetMobileWeight, at the controller's horizon), allies and turrets at ALLY_SHARE, and the balance's
 * lines: an objective is new at its pick line (attack_balance.ratio), and held at its keep line.
 *
 * - Hold test (arrival sweep): enemy turrets covering the spot and aircraft already over it count from the start, our
 *   turrets and allied armed units already in range at ALLY_SHARE from the start, each enemy blob from its arrival +
 *   the reaction delay at seen x fade(arrival) x strength, each recruit in full from its arrival. The objective holds
 *   if the enemy stays under line x ours at every event from the first recruit's arrival on.
 * - Race map (per movement class, at its groups' average speed): for each node, the value of our clusters it covers
 *   (each by the share of the threat to it that a group from the node beats there, x the cover weight, x the choke
 *   bonus from the traffic field's approach) plus the value of enemy clusters it reaches (faded by time, by the share
 *   of their blobs' threat it beats there). Nodes over the class's strongest group's allowance are left out. Its local
 *   peaks are position objectives; every enemy cluster is a strike objective worth its metal x strike_weight.
 * - Recruitment (greedy maximum coverage): for every open objective, the nearest free groups that pass the spot check
 *   (our ground while the group's targets must be, pick allowance there, no avoid zone on the way) until they hold it,
 *   leaving out those that would lose there before any other could come to help (an objective none hold is closed for
 *   the cycle); commit the one with the best value / sum of (travel + travel_add_sec), x switch_margin for the one a
 *   group already holds; the clusters it answers are taken (ours a position covers, a strike's own; an enemy cluster a
 *   position reaches counts for no other position, but may still be struck); repeat.
 * - Staying put: a held objective keeps at the keep line; a commitment lasts at least min_commit_sec unless the keep
 *   line fails; a peak within peak_radius of last cycle's position, or a strike within a cluster's radius of last
 *   cycle's, is the same one; a position with no such peak stays where it was.
 *
 * A group holding an objective (CAttackTask::SetObjective; never in log_only) searches targets only within the cap (the
 * current target to 1.25x, contact exempt), walks to its objective when it has none (FallbackFrontPos) and stands
 * there, and joins only a group holding the same one or the attack rally's host (groups with none may join it). Every
 * other group keeps today's behaviour: one under the quota.attack floor reinforces an army. Protect, set piece, the
 * attack rally, cluster loans and the group's own balance flag take precedence. Allied CircuitAIs share their
 * commitments (CAllyTeam::GetStrategyBoards): every ally's units are no one's value; an ally with a lower AI id leads,
 * its groups counting at their objective from their arrival and its clusters taken (the lowest plans as if alone, so no
 * two AIs keep reacting to each other).
 */
class CStrategy {
public:
	struct SConfig {
		bool isEnabled = false;  // the controller runs; off: every group keeps today's behaviour
		bool isLogOnly = true;  // it decides and logs, and gives no objective
		bool isAllyShare = true;  // live commitments are posted to allied CircuitAIs, and theirs count here
		bool isLabel = true;  // peaks and objectives labelled on the map (debug_log only)
		int intervalFrames = FRAMES_PER_SEC * 2;
		float cap = 1000.f;  // FindTarget's range for a group holding an objective; 0: uncapped
		float horizon = 30.f;  // seconds: weights fade to 0 here, target and blob maps stop here
		float delay = 5.f;  // seconds: the enemy's reaction delay, added to every blob's arrival
		float peakRadius = 400.f;  // a peak is the highest node within this; an ally's objective this near is the same
		float chokeBonus = 0.5f;
		std::vector<std::pair<float, float>> coverCurve = {{0.5f, 0.3f}, {1.f, 0.5f}, {2.f, 0.8f}};
		// On a strike's metal (its walk is long next to a position's, and the gain is per second), by our army / the
		// enemy's per team: the other way up from coverCurve
		std::vector<std::pair<float, float>> strikeCurve = {{0.75f, 6.f}, {3.f, 12.f}};
		float switchMargin = 1.25f;
		int minCommitFrames = FRAMES_PER_SEC * 10;
		float travelAdd = 10.f;  // seconds added to each recruit's travel in the gain
		int maxPeaks = 24;  // per movement class, the highest
		CArrivalMap::SConfig arrival;  // quota.arrival_map: the route maps shared after each cycle
		float arrivalDelay = 2.f;  // quota.attack_window.delay_sec
	};

	CStrategy(CCircuitAI* circuit, const SConfig& cfg);
	~CStrategy();

	bool IsEnabled() const { return cfg.isEnabled; }
	bool IsLive() const { return cfg.isEnabled && !cfg.isLogOnly; }  // groups get objectives
	// FindTarget's range for a group holding an objective (0: uncapped); groups with none are never capped
	float GetCap() const { return cfg.cap; }
	int GetInterval() const { return cfg.intervalFrames; }

	void Update();  // every interval: snapshot and the jobs; recruitment when the last one returns
	// CMilitaryManager (dequeued or dormant): no pointer outlives its task, and its objective is cleared
	void OnTaskEnd(IFighterTask* task);
	// quota.arrival_map: the last cycle's, its enemies where they are now; nullptr: off, or none young enough
	const CArrivalMap* GetArrivalMap();
	// The same with a raid group, scout, artillery or anti-heavy task or a commander of ours on it: added if it is newer
	// than the map. nullptr also if it can't be on it (it flies) or what reads it is off for its kind
	// (quota.*_spot.arrival, artillery.arrival, arrival_map.raid_escape, rear_escape, comm_escape, comm_jobs)
	const CArrivalMap* GetRunnerMap(const CArrivalMap::SWho& who);
	void Log();  // the STRATEGY minute log
	void ClearLabels();  // also on the AI's release

	struct SCycle;  // one cycle's snapshot, maps and results (Strategy.cpp)

private:
	// false: no group to move and no commitment, and no arrival map to make (the rest is left out)
	bool Snapshot(SCycle& c);
	// The raid group, scout, artillery, anti-heavy or commander as the arrival map's group, but for its ground and
	// threat. Its movement type; -1: none, not on the map (GetRunnerMap)
	int MakeRunner(const CArrivalMap::SWho& who, CArrivalMap::SGroup& outGroup) const;
	static void RunClusters(SCycle& c);  // work thread
	void OnClusters(const std::shared_ptr<SCycle>& c);  // main thread: approach weights, then the class job
	static void RunClass(SCycle& c, int classIdx);  // work thread: group maps, target maps, race map, peaks
	void Recruit(SCycle& c);  // main thread, once the class job is back

	// A commitment, kept across cycles
	struct SCommit {
		springai::AIFloat3 pos;  // the objective
		bool isStrike;
		int sinceFrame;  // committed to this objective since
		int arriveFrame;  // when it was due there
		float strength;
		float ratio;  // the worst enemy / ours of its hold test when committed
		bool isFlagNoted = false;  // its balance flagged it since (logged once)
	};

	CCircuitAI* circuit;
	SConfig cfg;
	std::map<const IFighterTask*, SCommit> commits;  // only compared until checked against the group list
	std::shared_ptr<SCycle> pending;  // the cycle in flight
	std::shared_ptr<CArrivalMap> arrivalMap;  // GetArrivalMap
	int serial;
	int cycleCount;
	std::vector<springai::AIFloat3> labels;
	// The traffic field's approach to a cell (CTrafficField::GetApproach), by (cell, walk band): (cell, weight / the
	// field's heaviest cell), by cell. Kept until the traffic field reblends (CChokeMap::GetBlendFrame)
	std::map<std::pair<int, int>, std::shared_ptr<const std::vector<std::pair<int, float>>>> approachCache;
	int approachFrame = -1;
	float trafficMax = 0.f;

	struct SStats {
		int cycles = 0;
		int busySkips = 0;  // a cycle still in flight at the next interval
		int commits = 0;
		int keeps = 0;  // held through a cycle
		int switches = 0;
		int drops = 0;
		int flags = 0;  // committed groups their balance flagged later
		int defends = 0;  // group-cycles on positions mostly for our value (SObjective::isDefence)
		int attacks = 0;  // group-cycles on strikes, and on positions mostly for the enemy's
		float clusterMs = 0.f;
		float classMs = 0.f;
		float recruitMs = 0.f;
		float snapshotMs = 0.f;
		float latencyMs = 0.f;  // from the snapshot to the recruitment
		int arrivals = 0;  // arrival maps made
		int routes = 0;  // for how many of them it made the enemies' routes itself; else an ally had
		float arrivalMs = 0.f;
		int lates = 0;  // runners (GetRunnerMap) added to one after it was made
	} stats;
};

} // namespace circuit

#endif // SRC_CIRCUIT_MODULE_STRATEGY_H_
