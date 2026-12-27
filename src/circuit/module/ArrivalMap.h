/*
 * ArrivalMap.h
 *
 *  Created on: Dec 26, 2026
 *      Author: Claude
 */

#ifndef SRC_CIRCUIT_MODULE_ARRIVALMAP_H_
#define SRC_CIRCUIT_MODULE_ARRIVALMAP_H_

#include "module/ArrivalMath.h"
#include "module/StrategyGrid.h"
#include "unit/CoreUnit.h"
#include "util/Defines.h"

#include "AIFloat3.h"

#include <map>
#include <memory>
#include <set>
#include <vector>

namespace circuit {

class CCircuitAI;
class IFighterTask;

/*
 * quota.arrival_map: who can bring matching threat to a spot first, by real routes. Made by the strategic controller
 * (CStrategy) once per cycle, from the route maps it works out anyway: every enemy blob's, and every ground attack
 * group's of ours. Read-only once published, but for the enemies' positions (Refresh); each reader takes the detour of
 * a route (its length less the straight distance) and adds it to where the unit is now, so a map a few seconds old is
 * still right about units that walked on since. Main thread only, but for Build.
 *
 * - GetWindow (quota.attack_window): how long a group could fight at a spot before the enemy there matches it. A cluster
 *   attack or a set piece's wave, which have no route map here, give their own arrival (GetWindowAt).
 * - The lead, per group and node: when a matching enemy gets there less when the group does. Positive: our side, it is
 *   there first; negative: theirs. Target routes pay for walking theirs (GetRouteCost), escapes and waiting spots keep
 *   off it (IsTheirs).
 */
class CArrivalMap {
public:
	struct SConfig {
		bool isOn = false;
		float look = 10.f;  // seconds after our arrival at a spot: enemies that come later aren't looked for
		float routeCost = 1.f;  // a target route's extra per square of their side, in squares of walk; 0: off
		bool isRetreat = true;  // escapes and holding spots keep to our side
		bool isWait = true;  // a group with nothing to attack waits on our side
	};
	struct SWindowConfig {
		bool isOn = false;
		bool isLogOnly = false;  // work it out and log it, rank as before
		float delay = 2.f;  // seconds an enemy takes to react, on top of its walk
		float fullSec = 8.f;  // a window this long is as good as any
		float weight = 0.8f;  // a target with no window ranks this share of its distance farther
	};

	struct SReach {  // weapon ranges, 0: can't hit there
		float land;
		float water;  // against what is under water, or afloat
		// At a spot, against units like the group's (CAttackBalance::GetRangeAt): a submarine doesn't reach the shore
		float At(bool isWater, bool isAmph) const;
	};
	struct SEnemy {
		ICoreUnit::Id id;
		springai::AIFloat3 pos;
		float power;  // threat, faded out of sight
		float speed;
		SReach reach;
		int blob;  // whose route it takes
	};
	struct SBlob {
		springai::AIFloat3 pos;
		std::shared_ptr<const CStrategyGrid> grid;
		CStrategyGrid::SSparse map;
		float power;
		float speed;
		SReach reach;  // its members' averages
	};
	struct SGroup {
		const IFighterTask* task;  // only compared: it may be gone
		springai::AIFloat3 pos;
		std::shared_ptr<const CStrategyGrid> grid;
		std::vector<float> lengths;  // per node: its route's, NO_LENGTH not reached
		float speed;
		float power;
		float range;
		bool isAmph;  // it walks under water: weapons against land don't reach it there
		bool isCounted;  // for the other groups (not one that is fleeing or outnumbered)
		std::vector<float> lead;  // per node, seconds; NO_LEAD: it doesn't get there
		std::shared_ptr<const std::vector<float>> cost;  // per path square; nullptr: none
	};
	struct SAlly {  // armed mobiles of no attack group: they count where they stand
		ICoreUnit::Id id;
		springai::AIFloat3 pos;
		float power;
		SReach reach;
	};
	// Those of ours whose arrival and power a caller of GetWindowAt gives itself: not counted again as help
	struct SOwn {
		std::set<const IFighterTask*> tasks;
		std::set<ICoreUnit::Id> units;
		bool isAmph = false;  // as SGroup's
	};
	static constexpr float NO_LEAD = -std::numeric_limits<float>::max();

	int frame = 0;  // of the snapshot
	std::vector<SEnemy> enemies;
	std::vector<SBlob> blobs;
	std::vector<SGroup> groups;
	std::vector<SAlly> allies;
	struct SGround {  // per node
		std::vector<float> cover;  // allied turrets' there
		std::vector<char> isWater;
	};
	std::map<const CStrategyGrid*, SGround> grounds;  // the groups' grids
	float ms = 0.f;  // the work thread's time: the blobs' and groups' route maps, and Build

	CArrivalMap(const SConfig& cfg, float delay, float line);
	~CArrivalMap();

	void Build(int squareCount);  // work thread: every group's lead and route cost, from the parts above

	// The enemies' places now, once a frame; those gone or no longer known are left out
	void Refresh(CCircuitAI* circuit, int nowFrame);

	void OnTaskEnd(const IFighterTask* task);  // no pointer outlives its task

	struct SWindow {
		float arrive = arrival::NEVER;  // ours, seconds from now; NEVER: no route known
		float window = 0.f;  // from then until they match us; NEVER: they don't within look seconds
		float enemy = 0.f;  // the forces there when we arrive
		float ours = 0.f;
		bool IsKnown() const { return arrive != arrival::NEVER; }
	};
	// task's window at F, standing at pos now with power; enemy0 and cover0: the enemy turrets and aircraft and the allied
	// turrets that reach F (CAttackBalance::SForce, raw); isWater: F is (CThreatMap::IsWaterAt); line: the enemy matches
	// us at this x ours
	SWindow GetWindow(const IFighterTask* task, const springai::AIFloat3& pos, const springai::AIFloat3& F, bool isWater,
			float power, float enemy0, float cover0, float line) const;

	// The same for a force that isn't on the map as a group (a cluster attack, a set piece's wave): there arrive seconds
	// from now with power, own aside
	SWindow GetWindowAt(const springai::AIFloat3& F, bool isWater, float arrive, float power, float enemy0, float cover0, float line,
			const SOwn& own, const std::vector<ICoreUnit::Id>* leftOut = nullptr) const;  // leftOut: enemies not counted

	// The lead at pos for task; NO_LEAD: it doesn't get there, or isn't on the map
	float GetLead(const IFighterTask* task, const springai::AIFloat3& pos) const;
	// Does the group's route map get to pos: within its reach, and not only across threat it takes for a wall? A group
	// that isn't on the map knows no better: true
	bool IsReached(const IFighterTask* task, const springai::AIFloat3& pos) const;
	// The group gets there, and before a matching enemy. Of a group that isn't on the map: any spot
	bool IsOurs(const IFighterTask* task, const springai::AIFloat3& pos, float slack = 0.f) const {
		return !IsTheirs(task, pos, slack) && IsReached(task, pos);
	}
	// The enemy matches the group there before it arrives, by more than slack seconds if that is above 0 (false where the group doesn't get to: IsReached)
	bool IsTheirs(const IFighterTask* task, const springai::AIFloat3& pos, float slack = 0.f) const {
		const float lead = GetLead(task, pos);
		return (lead != NO_LEAD) && (lead <= -slack);
	}
	std::shared_ptr<const std::vector<float>> GetRouteCost(const IFighterTask* task) const;

private:
	const SGroup* FindGroup(const IFighterTask* task) const;
	// The route length from the group's spot at the snapshot to pos: its node's, or the nearest reached one's beside it
	static float GetLengthAt(const SGroup& g, const springai::AIFloat3& pos);

	SConfig cfg;
	float delay;
	float line;  // the leads': attack_balance's pick line
	int refreshFrame = -1;
};

} // namespace circuit

#endif // SRC_CIRCUIT_MODULE_ARRIVALMAP_H_
