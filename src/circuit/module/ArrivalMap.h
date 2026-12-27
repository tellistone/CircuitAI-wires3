/*
 * ArrivalMap.h
 *
 *  Created on: Dec 26, 2026
 *      Author: Claude
 */

#ifndef SRC_CIRCUIT_MODULE_ARRIVALMAP_H_
#define SRC_CIRCUIT_MODULE_ARRIVALMAP_H_

#include "module/ArrivalMath.h"
#include "module/AttackBalance.h"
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
 * quota.arrival_map: who can bring matching threat to a spot first, by real routes: every enemy blob's, and every ground
 * attack group's of ours, and the raid groups' and scouts' (runners). The strategic controller (CStrategy) makes one per
 * cycle: it adds the forces of its snapshot on the main thread, and Build works out the routes on the work thread.
 * Read-only once published, but for the enemies' positions (Refresh); each reader takes the detour of a route (its length
 * less the straight distance) and adds it to where the unit is now, so a map a few seconds old is still right about units
 * that walked on since.
 *
 * - GetWindow (quota.attack_window): how long a group could fight at a spot before the enemy there matches it. A cluster
 *   attack or a set piece's wave, which have no route map here, give their own arrival (GetWindowAt).
 * - GetComing (attack_escape): the enemies that could soon fire at a group where it stands.
 * - The lead, per group and node: when a matching enemy gets there less when the group does. Positive: our side, it is
 *   there first; else theirs (GetSide). Target routes pay for walking theirs (GetRouteCost), escapes and waiting spots
 *   keep off it. A runner's is worked out in the same way, by the enemies' threat on the raid view; it helps no one else
 *   by its route (allies has it where it stands). Its mex picks and escapes read it (CMilitaryManager).
 * - Artillery and anti-heavy tasks are runners too, but on the plain view and with no power of their own: they can't hold a
 *   spot alone, so what counts is the army's there. Their firing spots and escapes read the lead (CArtilleryTask,
 *   IFighterTask::PreferFirstEscape).
 */
class CArrivalMap {
public:
	struct SConfig {
		bool isOn = false;
		float look = 10.f;  // seconds after our arrival at a spot: enemies that come later aren't looked for
		float routeCost = 1.f;  // a target route's extra per square of their side, in squares of walk; 0: off
		bool isRaidEscape = false;  // raid groups flee to a friend a matching enemy gets to first only if there is no other
		float attackEscape = 0.f;  // attack groups count enemies this many seconds of their walk before they can fire; 0: off
		bool isRearEscape = false;  // artillery and anti-heavies flee to one they get to before a matching enemy, if there is one
		bool isRaiders = false;  // raid groups are on the map (their escapes or their spots read it)
		bool isScouts = false;  // scouts are
		bool isArty = false;  // artillery is, and anti-heavies with its behaviour
	};
	using SReach = CAttackBalance::SReach;
	using SForce = CAttackBalance::SForce;

	struct SGround {  // a movement type's grid, and per node
		std::shared_ptr<const CStrategyGrid> grid;
		std::vector<float> defend;  // our side's static defence, the price of an enemy's route
		std::vector<float> cover;  // allied turrets' threat there, as the force balance counts it
		std::vector<char> isWater;
	};
	struct SEnemy {
		ICoreUnit::Id id;
		springai::AIFloat3 pos;
		float power;  // threat, faded out of sight
		float raidMod;  // x power: on the raid view (raid_thr_mod)
		float speed;
		SReach reach;
		const SGround* ground;
		int blob = -1;  // whose route it takes
	};
	// Those of ours whose arrival and power a caller of GetWindowAt gives itself: not counted again as help
	struct SOwn {
		std::set<const IFighterTask*> tasks;
		std::set<ICoreUnit::Id> units;
		bool isAmph = false;  // as SGroup's
		bool isNoArty = false;  // nor any of our artillery's (SAlly::isArty): it covers no other artillery
	};
	struct SGroup {
		const IFighterTask* task;  // only compared: it may be gone
		springai::AIFloat3 pos;
		const SGround* ground;
		float speed;
		float power;
		float range;
		bool isAmph;  // it walks under water: weapons against land don't reach it there
		bool isCounted;  // for the other groups (not one that is fleeing or outnumbered)
		std::shared_ptr<const std::vector<float>> threat;  // per node, the price of its route
		float wall;  // threat it doesn't walk through; < 0: none
		bool isRunner = false;  // a raid group, a scout, artillery or an anti-heavy
		bool isRaidView = false;  // the enemies' threat to it is the raid view's
		SOwn own;  // a runner's units, which are among the allies too
		std::set<ICoreUnit::Id> leftOut;  // enemies not counted: an anti-heavy's quarries
		std::vector<float> lengths;  // per node: its route's, NO_LENGTH not reached
		std::vector<float> lead;  // per node, seconds; NO_LEAD: it doesn't get there
		std::shared_ptr<const std::vector<float>> cost;  // per path square; nullptr: none
	};
	struct SAlly {  // armed mobiles of no attack group: they count where they stand
		ICoreUnit::Id id;
		springai::AIFloat3 pos;
		float power;
		SReach reach;
		bool isArty;  // artillery, or an anti-heavy with its behaviour
	};

	int frame;  // of the snapshot
	std::vector<SEnemy> enemies;
	std::vector<SGroup> groups;
	std::vector<SAlly> allies;
	float ms = 0.f;  // Build's time

	CArrivalMap(CCircuitAI* circuit, const SConfig& cfg, float delay, int frame);
	~CArrivalMap();

	const SGround* AddGround(const std::shared_ptr<const CStrategyGrid>& grid);  // main thread; each grid's once
	// Work thread: the blobs' and the groups' routes, every group's lead and route cost. groupSec: how far the attack
	// groups' go, seconds of their walk
	void Build(float groupSec);
	// Main thread, once published: a runner that came since the snapshot (a new task's first pick)
	void AddLate(SGroup&& g);

	// The enemies' places now, once a frame; those gone or no longer known are left out
	void Refresh(int nowFrame);

	void OnTaskEnd(const IFighterTask* task);  // no pointer outlives its task

	const SConfig& GetConfig() const { return cfg; }
	bool Has(const IFighterTask* task) const { return FindGroup(task) != nullptr; }

	// From arrival on (seconds from now), how long until the enemy matches us; NEVER: not within look seconds. 0: at once,
	// or no route of ours known
	float GetWindow(const IFighterTask* task, const springai::AIFloat3& pos, const springai::AIFloat3& F,
			const SForce& force, bool isHeld) const;  // task, standing at pos now
	// The same for a force that isn't on the map as a group (a cluster attack, a set piece's wave), there arrive seconds
	// from now. force: own, the enemy turrets and aircraft and the allied turrets that reach F; isHeld: a target it holds, at
	// the balance's keep line; leftOut: enemies not counted
	float GetWindowAt(const springai::AIFloat3& F, float arrive, const SForce& force, bool isHeld, const SOwn& own,
			const std::vector<ICoreUnit::Id>* leftOut = nullptr) const;

	// The threat of the mobile enemies that can fire at F now (outNow), and of the others that could within sec if they went
	// for it now. Enemies in radar or LOS that came since the snapshot are counted too
	float GetComing(const springai::AIFloat3& F, float sec, bool isAmph, float& outNow) const;

	// Who is first at pos, the group or an enemy that matches it (by more than slack seconds, if above 0)? UNKNOWN: the
	// group's routes don't get there (too far, or only across threat it takes for a wall). OURS too for a group that isn't
	// on the map: it knows no better
	enum class Side: char {OURS = 0, UNKNOWN, THEIRS};
	Side GetSide(const IFighterTask* task, const springai::AIFloat3& pos, float slack = 0.f) const;
	bool IsOurs(const IFighterTask* task, const springai::AIFloat3& pos) const { return GetSide(task, pos) == Side::OURS; }
	// The lead at pos for task; NO_LEAD: it doesn't get there, or isn't on the map
	static constexpr float NO_LEAD = -std::numeric_limits<float>::max();
	float GetLead(const IFighterTask* task, const springai::AIFloat3& pos) const;
	// How late task is at pos, for ranking spots: 0 when it is there look seconds before a matching enemy, 1 when that long
	// after, in between by the lead. Half: level, or NO_LEAD
	float GetLateness(const IFighterTask* task, const springai::AIFloat3& pos) const;
	// Its walk from where it stands now (from) to pos: the straight distance and its route's detour, if one is known
	float GetWalk(const IFighterTask* task, const springai::AIFloat3& from, const springai::AIFloat3& pos) const;
	std::shared_ptr<const std::vector<float>> GetRouteCost(const IFighterTask* task) const;

private:
	struct SBlob {
		springai::AIFloat3 pos;
		const SGround* ground;
		CStrategyGrid::SSparse map;
		float speed;  // its members' average
	};
	void MakeBlobs(float reachSec, CStrategyGrid::SScratch& scratch);
	static void RunRoutes(SGroup& g, float groupSec, CStrategyGrid::SScratch& scratch);
	void FillLeads(size_t first);  // the leads and route costs of the groups from this one on
	// The enemies that can fire at F by until, seconds from now: those not in range yet after wait more seconds to react.
	void AddEnemies(const springai::AIFloat3& F, float until, float wait, const SOwn& own,
			const std::vector<ICoreUnit::Id>* leftOut, std::vector<arrival::SEvent>& outEvents) const;
	// Our other groups that count, when they can fire at F
	void AddHelpers(const springai::AIFloat3& F, const SOwn& own, std::vector<arrival::SEvent>& outEvents) const;
	// The allies that reach pos from where they stand, but for own
	float GetAlliesAt(const springai::AIFloat3& pos, bool isWater, bool isAmph, const SOwn* own = nullptr) const;
	const SGroup* FindGroup(const IFighterTask* task) const;
	// The route length from the group's spot at the snapshot to pos: its node's, or the nearest reached one's beside it
	static float GetLengthAt(const SGroup& g, const springai::AIFloat3& pos);

	CCircuitAI* circuit;  // main thread
	SConfig cfg;
	float delay;
	float line;  // the leads': attack_balance's pick line
	std::map<const CStrategyGrid*, SGround> grounds;
	std::vector<SBlob> blobs;
	int refreshFrame = -1;
};

} // namespace circuit

#endif // SRC_CIRCUIT_MODULE_ARRIVALMAP_H_
