/*
 * ArrivalMap.h
 *
 *  Created on: Dec 26, 2026
 *      Author: Claude
 */

#ifndef SRC_CIRCUIT_MODULE_ARRIVALMAP_H_
#define SRC_CIRCUIT_MODULE_ARRIVALMAP_H_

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
class CCircuitUnit;
class CInfluenceMap;
class IFighterTask;

/*
 * The enemies' side of quota.arrival_map: their armed ground mobiles, and the routes of the blobs they make. The same for
 * every AI of the ally team, so they share one (CAllyTeam::GetEnemyRoutes): the first to start a cycle fills it on the main
 * thread, those that start theirs soon after take it, and the first of their jobs works out the routes on the work thread.
 */
class CEnemyRoutes {
public:
	struct SEnemy {
		ICoreUnit::Id id;
		springai::AIFloat3 pos;
		float power;  // threat, faded out of sight
		float raidMod;  // x power: on the raid view (raid_thr_mod)
		float speed;
		CAttackBalance::SReach reach;
		const CStrategyGrid* grid = nullptr;  // its movement type's (AddEnemy)
		int blob = -1;  // whose route it takes
	};
	struct SBlob {
		springai::AIFloat3 pos;
		const CStrategyGrid* grid;
		std::vector<float> lengths;  // per node of its grid, NO_LENGTH: not reached
		float speed;  // its members' average
	};

	// reachSec: how far the routes go, seconds of an enemy's walk; halfLife: what the threat out of sight was faded by
	CEnemyRoutes(int frame, float reachSec, float halfLife) : frame(frame), reachSec(reachSec), halfLife(halfLife) {}

	// Do these do for a cycle at nowFrame, if they may be maxAge frames old?
	bool IsFor(int nowFrame, int maxAge, float reach, float life) const {
		return (nowFrame >= frame) && (nowFrame - frame <= maxAge) && (reach == reachSec) && (life == halfLife);
	}

	// Main thread, by the AI that makes it, before any job that builds it is queued
	void AddEnemy(const SEnemy& e, const std::shared_ptr<const CStrategyGrid>& grid, const CInfluenceMap* inflMap);
	// The price of an enemy's route: our side's static defence per node of the grid
	static std::vector<float> MakeDefend(const CInfluenceMap* inflMap, const CStrategyGrid& grid);
	const std::vector<float>* GetDefend(const CStrategyGrid* grid) const;  // nullptr: no enemy here walks on it

	void Build();  // work thread; only the first call does anything
	// Once built
	const std::vector<SEnemy>& GetEnemies() const { return enemies; }
	const std::vector<SBlob>& GetBlobs() const { return blobs; }

private:
	struct SGround {
		std::shared_ptr<const CStrategyGrid> grid;
		std::vector<float> defend;
	};
	int frame;  // of the snapshot
	float reachSec;
	float halfLife;
	bool isBuilt = false;  // work thread
	std::map<const CStrategyGrid*, SGround> grounds;
	std::vector<SEnemy> enemies;
	std::vector<SBlob> blobs;  // one grid's come one after the other
};

/*
 * quota.arrival_map: who can bring matching threat to a spot first, by real routes: every enemy blob's, and every ground
 * attack group's of ours, and the raid groups' and scouts' (runners). The strategic controller (CStrategy) makes one per
 * cycle: it adds the forces of its snapshot on the main thread, and Build works out the routes on the work thread. Those of
 * the runners wait until something reads them (main thread), as few are read before the next map. Read-only once published,
 * but for them and the enemies' positions (Refresh); each reader takes the detour of a route (its length
 * less the straight distance) and adds it to where the unit is now, so a map a few seconds old is still right about units
 * that walked on since.
 *
 * - GetWindow (quota.attack_window): how long a group could fight at a spot before the enemy there matches it. A cluster
 *   attack or a set piece's wave, which have no route map here, give their own arrival (GetWindowAt).
 * - The lead, per group and node: when a matching enemy gets there less when the group does. Positive: our side, it is
 *   there first; else theirs (GetSide). Target routes pay for walking theirs (GetRouteCost), escapes and waiting spots
 *   keep off it. A runner's is worked out in the same way, by the enemies' threat on the raid view; it helps no one else
 *   by its route (allies has it where it stands). Its mex picks and escapes read it (CMilitaryManager).
 * - Artillery and anti-heavy tasks are runners too, but on the plain view and with no power of their own: they can't hold a
 *   spot alone, so what counts is the army's there. Their firing spots and escapes read the lead (CArtilleryTask,
 *   IFighterTask::PreferFirstEscape).
 * - Our commanders are runners for themselves, whatever task they are in: their flee spots (CBuilderManager) and the
 *   protect's meeting point for them (CProtect) read the lead, and so does their job pick (CBuilderManager::MakeCommTask).
 */
class CArrivalMap {
public:
	struct SConfig {
		bool isOn = false;
		float look = 10.f;  // seconds after our arrival at a spot: enemies that come later aren't looked for
		float routeCost = 1.f;  // a target route's extra per square of their side, in squares of walk; 0: off
		bool isRaidEscape = false;  // raid groups flee to a friend a matching enemy gets to first only if there is no other
		bool isRearEscape = false;  // artillery and anti-heavies flee to one they get to before a matching enemy, if there is one
		bool isCommEscape = false;  // so do our commanders, and the protect meets them at one
		float commJobs = 0.f;  // a commander's job counts up to this share of its walk farther, by GetLateness; 0: off
		bool isRaiders = false;  // raid groups are on the map (their escapes or their spots read it)
		bool isScouts = false;  // scouts are
		bool isArty = false;  // artillery is, and anti-heavies with its behaviour
		bool isComms = false;  // our commanders are
	};
	using SReach = CAttackBalance::SReach;
	using SForce = CAttackBalance::SForce;

	struct SGround {  // a movement type's grid, and per node
		std::shared_ptr<const CStrategyGrid> grid;
		std::vector<float> cover;  // allied turrets' threat there, as the force balance counts it
		std::vector<char> isWater;
	};
	using SEnemy = CEnemyRoutes::SEnemy;
	// Those of ours whose arrival and power a caller of GetWindowAt gives itself: not counted again as help
	struct SOwn {
		std::set<const IFighterTask*> tasks;
		std::set<ICoreUnit::Id> units;
		bool isAmph = false;  // as SGroup's
		bool isNoArty = false;  // nor any of our artillery's (SAlly::isArty): it covers no other artillery
	};
	struct SWho {  // whose place on the map: a task's, or a commander's own (its tasks come and go)
		const IFighterTask* task = nullptr;
		CCircuitUnit* comm = nullptr;
		SWho(const IFighterTask* task) : task(task) {}
		SWho(CCircuitUnit* comm) : comm(comm) {}
	};
	struct SRival {  // what an enemy blob brings to a fight with a group: its members that hit there, their average range
		int blob;
		float power;
		float range;
	};
	struct SGroup {
		const IFighterTask* task;  // only compared: it may be gone; nullptr: a commander
		springai::AIFloat3 pos;
		const SGround* ground;
		float speed;
		float power;
		float range;
		bool isAmph;  // it walks under water: weapons against land don't reach it there
		bool isCounted;  // for the other groups (not one that is fleeing or outnumbered)
		std::shared_ptr<const std::vector<float>> threat;  // per node, the price of its route
		float wall;  // threat it doesn't walk through; < 0: none
		bool isRunner = false;  // a raid group, a scout, artillery, an anti-heavy or a commander
		ICoreUnit::Id commId = -1;  // the commander's
		bool isRaidView = false;  // the enemies' threat to it is the raid view's
		SOwn own;  // a runner's units, which are among the allies too
		std::set<ICoreUnit::Id> leftOut;  // enemies not counted: an anti-heavy's quarries
		std::vector<SRival> rivals[2];  // on land and on water, at the snapshot
		std::vector<int> helpers;  // the other groups that counted then
		mutable std::vector<float> lengths;  // per node: its route's, NO_LENGTH not reached; a runner's: GetLengths
		std::vector<float> lead;  // per node, seconds; NO_LEAD: it doesn't get there; a runner's: GetNodeLead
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
	std::vector<SGroup> groups;
	std::vector<SAlly> allies;
	float ms = 0.f;  // Build's time

	CArrivalMap(CCircuitAI* circuit, const SConfig& cfg, float delay, int frame, const std::shared_ptr<CEnemyRoutes>& routes);
	~CArrivalMap();

	const SGround* AddGround(const std::shared_ptr<const CStrategyGrid>& grid);  // main thread; each grid's once
	// Work thread: the enemies' routes, if no ally's job has made them, and the attack groups', with their leads and route
	// costs. groupSec: how far the attack groups' go, seconds of their walk. A runner's routes and leads are worked out when
	// they are read: most never are
	void Build(float groupSec);
	// Main thread, once published: a runner that came since the snapshot (a new task's first pick)
	void AddLate(SGroup&& g);

	// The enemies' places now, once a frame; those gone or no longer known are left out
	void Refresh(int nowFrame);

	void OnTaskEnd(const IFighterTask* task);  // no pointer outlives its task

	const SConfig& GetConfig() const { return cfg; }
	int GetEnemyCount() const { return enemies.size(); }
	bool Has(const SWho& who) const { return FindGroup(who) != nullptr; }

	// From arrival on (seconds from now), how long until the enemy matches us; NEVER: not within look seconds. 0: at once,
	// or no route of ours known
	float GetWindow(const IFighterTask* task, const springai::AIFloat3& pos, const springai::AIFloat3& F,
			const SForce& force, bool isHeld) const;  // task, standing at pos now
	// The same for a force that isn't on the map as a group (a cluster attack, a set piece's wave), there arrive seconds
	// from now. force: own, the enemy turrets and aircraft and the allied turrets that reach F; isHeld: a target it holds, at
	// the balance's keep line; leftOut: enemies not counted
	float GetWindowAt(const springai::AIFloat3& F, float arrive, const SForce& force, bool isHeld, const SOwn& own,
			const std::vector<ICoreUnit::Id>* leftOut = nullptr) const;

	// Who is first at pos, the group or an enemy that matches it (by more than slack seconds, if above 0)? UNKNOWN: the
	// group's routes don't get there (too far, or only across threat it takes for a wall). OURS too for a group that isn't
	// on the map: it knows no better
	enum class Side: char {OURS = 0, UNKNOWN, THEIRS};
	Side GetSide(const SWho& who, const springai::AIFloat3& pos, float slack = 0.f) const;
	bool IsOurs(const SWho& who, const springai::AIFloat3& pos) const { return GetSide(who, pos) == Side::OURS; }
	// Where a runner at pos flees to: goal, or if it isn't first there, the nearest of friends further from the danger and
	// nearer than home that it is first at; goal if there is none. isHome: home itself too, if it is among friends.
	// run: where it runs to now, if it does: kept till the enemy is 2 s ahead there
	springai::AIFloat3 PreferFirst(const SWho& who, const springai::AIFloat3& pos, const springai::AIFloat3& dangerPos,
			const springai::AIFloat3& home, const springai::AIFloat3& goal, const std::vector<springai::AIFloat3>& friends,
			bool isHome, const springai::AIFloat3& run = -RgtVector) const;
	// The lead at pos; NO_LEAD: it doesn't get there, or isn't on the map
	static constexpr float NO_LEAD = -std::numeric_limits<float>::max();
	float GetLead(const SWho& who, const springai::AIFloat3& pos) const;
	// How late it is at pos, for ranking spots: 0 when it is there look seconds before a matching enemy, 1 when that long
	// after, in between by the lead. Half: level, or NO_LEAD
	float GetLateness(const SWho& who, const springai::AIFloat3& pos) const;
	// Its walk from where it stands now (from) to pos: the straight distance and its route's detour, if one is known
	float GetWalk(const IFighterTask* task, const springai::AIFloat3& from, const springai::AIFloat3& pos) const;
	std::shared_ptr<const std::vector<float>> GetRouteCost(const IFighterTask* task) const;

private:
	void FillRivals(SGroup& g) const;
	static void RunRoutes(const SGroup& g, float maxLength, CStrategyGrid::SScratch& scratch);
	void FillLeads();  // the leads and route costs of the attack groups
	// The lead at a node it gets to at length; allied: GetAlliesAt there; findNode: the same spot's node on another grid;
	// events: scratch
	template<typename F>
	float CalcLead(const SGroup& g, int node, float length, float allied, F&& findNode,
			std::vector<arrival::SEvent>& events) const;
	static const std::vector<float>& GetLengths(const SGroup& g);
	float GetNodeLead(const SGroup& g, int node) const;
	// The allies that reach pos from where they stand, but for own
	float GetAlliesAt(const springai::AIFloat3& pos, bool isWater, bool isAmph, const SOwn* own = nullptr) const;
	const SGroup* FindGroup(const SWho& who) const;
	// The route length from the group's spot at the snapshot to pos: its node's, or the nearest reached one's beside it
	static float GetLengthAt(const SGroup& g, const springai::AIFloat3& pos);

	CCircuitAI* circuit;  // main thread
	SConfig cfg;
	float delay;
	float line;  // the leads': attack_balance's pick line
	std::map<const CStrategyGrid*, SGround> grounds;
	std::shared_ptr<CEnemyRoutes> routes;
	std::vector<SEnemy> enemies;  // the routes' (from Build on), where they are now and those still known
	int refreshFrame = -1;
};

} // namespace circuit

#endif // SRC_CIRCUIT_MODULE_ARRIVALMAP_H_
