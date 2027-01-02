/*
 * TurretPicker.h
 *
 *  Created on: Nov 11, 2026
 *      Author: Claude
 */

#ifndef SRC_CIRCUIT_MODULE_TURRETPICKER_H_
#define SRC_CIRCUIT_MODULE_TURRETPICKER_H_

#include "module/SpotScorer.h"
#include "module/TurretValue.h"
#include "task/builder/BuilderTask.h"

#include "AIFloat3.h"

#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace circuit {

class CCircuitAI;
class CCircuitDef;
class CCircuitUnit;
class CBDefenceTask;
class CEnemyInfo;

// What a caller asks CTurretPicker for: who builds, where to look, what may be built
struct STurretOrder {
	CCircuitUnit* builder = nullptr;
	springai::AIFloat3 centre = -RgtVector;  // -RgtVector: where the builder stands
	float radius = -1.f;  // < 0: turret.radius
	std::vector<CCircuitDef*> defs;  // empty: the porcupine list's land or water towers, AA left out
	IBuilderTask::Priority priority = IBuilderTask::Priority::NORMAL;
	const char* caller = "test";  // "after flee", "near enemy" or "test", for the log
	// turret.creep (CCreepPlanner): the lane's line choke id; -1: not the creep's. Enemy statics' range + creep_margin
	// is the threat rule, mobiles under cover pass, and the job is left queued at priority for any builder looking for
	// work (builder: whom the spot is searched for)
	int creepLane = -1;
	bool isAlly = true;  // false: no A (near enemy, enemy line), so the turret goes for the enemy, not to cover ours
	// turret.heavy: the current line choke (its id) whose shortfall adds S (turret.heavy_short_value); -1: none
	int shortChoke = -1;
	// true: defs are tried in the given order and the first with a spot worth its cost wins (turret.heavy, in order of
	// preference); false: the heaviest tier first, and in it the best value per metal
	bool isListOrder = false;
	// true: searched and left in GetLast() (isFound, the best spot and its value), nothing queued (a sweep compares
	// the chokes of our line before it orders at the best)
	bool isDryRun = false;
	bool isCrowdCheck = true;  // false: never refused for turret.crowd_count (a person's test order, the creep's steps)
	bool IsCreep() const { return creepLane >= 0; }
};

/*
 * turret.*: the best turret spot within a radius of any centre, with no defence point, choke or cluster behind it
 * (CSpotScorer guards one asset; this weighs everything around the spot). Each term is in metal, so a spot's worth
 * compares with the turret's cost (see CTurretValue):
 *   T, traffic: the traffic field over the cells in range, per cell length of its range across (2 x range / cell),
 *      is the income whose enemy routes pass under it in metal/s; x turret.horizon s. None while spiders and jumpers
 *      are choke.gate_share of the enemy army (until they fall below half of that)
 *   A, our and allied unarmed buildings within turret.protect_range x its range, at cost; our economy there (ECON)
 *      only above what C carries of it
 *   E, known enemy buildings in range seen in the last 3 minutes, at cost; an enemy mex at its income x
 *      turret.horizon. Mobiles don't count: they move on, and their routes are in T already
 *   C, turret.choke when a choke of our current line or the enemy line has its middle in range; a current line
 *      choke adds turret.choke_econ x our economy (energy, pylons, factories on our held ground) split among the
 *      current line's chokes by the traffic through each, an enemy line choke turret.choke_enemy (one on both lines, both),
 *      at most turret.choke_cap, none for a choke not settled or with enemy artillery on it; an enemy line choke also
 *      turret.choke_shield x the C of the current line chokes behind it (CTurretPicker::Gather), capped on its own;
 *      x (1 - turret.choke_depth x its distance / range): worth the most on the choke, so a turret stands at it, not
 *      just reaching it with its outer range
 * each one the def hits, in a clear line of fire (high-arc: any), and halved for every tower of ours or an ally's,
 * queued too, that covers it already and hits it. F, the front, is the known enemy buildings' influence at the spot,
 * 2 x (1 - d / 2048) each (the enemy territory layer's), over the highest among the candidates. V, the view
 * (turret.view), is the share of its range circle's ground in a clear line of fire from it. A spot must be
 * within the radius, within defence.infl_rad of a building of ours or an ally's (constructors left out), buildable
 * and open on the blocking map, out of the builder's threat, in its reach (and IsCommJobSafe for a builder whose
 * flee is on), and not masked by a build the engine refused or a job dropped there. The def with the best value per
 * metal wins; it is built on that exact spot or not at all. A Claw mine, a missile or anything else with
 * customParams.mobilebuilding is no building or tower to any of these, nor is turret.not_defence a tower
 */
class CTurretPicker {
public:
	struct SConfig {
		float radius = 600.f;
		float protectRange = 0.5f;  // share of a def's range within which it protects an allied building (A)
		float minValue = 1.f;
		float traffic = 1.f;
		float horizon = 120.f;  // seconds
		float ally = 1.f;
		float enemy = 1.f;
		float front = 1.f;
		float foremost = 0.f;  // metal: a spot nearer the enemy's base than any ground turret of ours or an ally's
		float view = 1.f;
		float height = 0.5f;
		float choke = 100.f;  // metal
		float chokeDepth = 1.f;  // C x (1 - this x the choke's distance / range)
		float chokeEcon = 1.f;  // x our economy, split among the current line chokes by traffic, added to C
		float chokeEnemy = 400.f;  // metal an enemy line choke adds to C
		float chokeCap = 1000.f;  // the most C one choke carries; 0 = no cap
		// An enemy line choke adds this x the C of the current line chokes behind it (onto the same stretch between
		// the lines), split among that stretch's enemy line chokes by traffic; capped by chokeCap on its own. 0 = off
		float chokeShield = 0.f;
		// Armed statics that defend nothing in the field: no tower covering a target, nor a defence to the callers
		std::vector<CCircuitDef*> notDefence;
		// Callers (CBuilderManager::UpdateTurrets)
		bool isAfterFlee = true;
		float afterFleeSince = 0.f;  // seconds of game time before the after-flee caller starts
		float defendedRadius = 600.f;  // a defence this near where a flee started (or our artillery) means no turret
		bool isNearEnemy = true;
		bool isShortChoke = true;  // near a short choke of our current line (CFrontline::SFront::IsShort)
		float shortChokeReach = 600.f;
		bool isEnemyLine = true;  // near a choke of the enemy line
		float enemyLineReach = 800.f;
		bool isEnemyLineFirst = false;  // its open chokes before the short ones
		float enemyLineBudget = 0.5f;  // x the balance the account must hold for a choke on the enemy line, and x the charge (0 to 1)
		bool isArtillery = true;  // near our artillery shooting a target in its range, no turret within defendedRadius
		float artilleryReach = 600.f;
		// turret.heavy (CBuilderManager::UpdateHeavyTurret): grid-powered heavy turrets at the shortest choke of our
		// current line. An empty list: off
		std::vector<CCircuitDef*> heavy;
		float heavySince = 600.f;  // seconds of game time before the first
		float heavyShort = 0.5f;  // the choke's shortfall must be at least this x the def's threat
		float heavyBudget = 0.25f;  // x the def's cost the account must hold; the full cost is charged
		float heavyInterval = 10.f;  // seconds between searches
		float heavyEnergy = 0.f;  // energy/s of average income needed first; 0 = none
		float heavyMinValue = -1.f;  // min_value for a heavy def, wherever it is searched or checked; < 0: min_value
		// A heavy def's spot needs this much allied cover (CAllyCover: allied armed statics, our attack groups and
		// commander, in threat power); 0 = none. Checked when the spot is searched, not on arrival
		float heavyCover = 0.f;
		// S: a heavy spot covering its order's choke adds min(the def's threat / its shortfall, 1) x the def's cost x this,
		// less the farther it is in range (turret.choke_depth, as C); 0 = none
		float heavyShortValue = 0.f;
		// Constructors kept on a heavy job besides its own builder (the nearest free mobile ground ones within
		// heavy_helper_reach elmos, topped up every heavy_interval s until it is finished); 0 = none
		int heavyHelpers = 0;
		float heavyHelperReach = 2000.f;  // turret.arty's and turret.silo's helpers too
		// turret.arty, turret.silo (CBuilderManager::UpdateSweep): long-range statics about the chokes of our current
		// line, each searched, the best spot winning. A spot is worth it by E alone
		struct SSweepKind {
			std::vector<CCircuitDef*> defs;  // an empty list: off
			float minValue;  // E (known enemy buildings in range) must reach this x its cost; < 0: min_value
			float since = 600.f;  // seconds of game time before the first
			float budget = 0.25f;  // x the def's cost the account must hold; the full cost is charged
			float interval = 20.f;  // seconds between searches
			float energy = 0.f;  // energy/s of average income needed first; 0 = none
			float cover = 0.f;  // allied cover its spot needs when searched, as heavy_cover; 0 = none
			int helpers = 0;  // as heavy_helpers
		};
		SSweepKind arty = {{}, 1.34f};  // grid-powered artillery (Cerberus)
		// Missile Silo: unarmed and off the grid, so its range is its missiles', in any line, and no grid rule holds it
		SSweepKind silo = {{}, 1.f};
		float siloRange = 3500.f;  // elmos: Eos, Inferno and Shockley (Quake and Zeno reach 6000)
		float siloMaxFront = 0.3f;  // no spot with F over this share of the highest about it; >= 1: no limit
		float siloTargetCost = 600.f;  // its E counts only enemy buildings that cost more than this,
		float siloTargetHealth = 400.f;  // or with less health than this
		// Heavy and arty turrets (turret.heavy, turret.arty; not a silo): the grid within this many pylons of the spot (the
		// economy's grid_link max_pylons at most; < 0: that), with big_grid_margin x its neededlink of capacity
		int bigGridPylons = -1;
		float bigGridMargin = -1.f;  // < 0: economy grid_link margin
		// No big turret spot within a known enemy mobile's range + 100 elmos, one seen in the last 60 s with at
		// least this range (artillery: Impaler, Lance, Merlin), a silo included; 0 = none
		float bigArtyRange = 0.f;
		std::vector<CCircuitDef*> light;
		// A light def that would stand within crowdRadius of crowdCount light turrets of the ally team (finished or
		// being built, and our jobs not started yet) isn't placed: by the picker (not the creep), as a preventive or
		// porc tower, a hub chain's, a base tower or a radar guard (not a cornered builder's or a mex escort); the turret
		// account (porcupine.budget) gets crowdCredit instead, up to its cap. crowdCount 0 = off
		float crowdRadius = 600.f;
		int crowdCount = 3;
		float crowdCredit = 90.f;  // metal
		// A defence isn't placed within sameRadius of one of its own type of the ally team (ForEachTurretNear): by
		// every caller but a mex escort (CMilitaryManager::RefuseSameTurret); the picker and the AA picker skip such
		// spots. 0 = off
		float sameRadius = 300.f;
		// Heavier defs, each tier unlocked once our ally team holds mexShare of the map's metal spots; by mexShare up
		struct STier {
			float mexShare;
			std::vector<CCircuitDef*> defs;
		};
		std::vector<STier> tiers;
		float enemyReach = 700.f;
		float allyRadius = 500.f;
		float cooldown = 30.f;  // seconds
		// The creep (CCreepPlanner): builders step turrets forward to just outside enemy static range
		bool isCreep = true;
		bool isCreepMex = false;  // our finished mexes anchor steps too, as the longest-ranged light turret
		int creepBuilders = 1;  // steps queued or under way at once, each a HIGH job for any builder
		float creepIncome = 30.f;  // metal/s of income per extra step at once; 0 = none
		float creepInterval = 10.f;  // seconds between orders on one lane
		float creepStep = 0.7f;  // x the forward turret's range
		float creepMargin = 64.f;  // elmos kept outside enemy static range
		float creepRadius = 250.f;  // the picker's radius about the step's end
		int creepLosses = 2;  // turrets lost near a step within 2 minutes stop it
		float creepBudget = 0.5f;  // x the balance the turret account must hold (0 to 1); the full cost is charged
	};
	enum class Reject: char {NONE, RADIUS, MASK, LANE, INFLUENCE, THREAT, REACH, SITE, SAME, UNSAFE, GRID, COVER, ARTY,
		_SIZE_};
	// The cheap hard rules over the candidate grid of one order: the same for every def
	struct SGrid {
		std::vector<CTurretValue::SCandidate> passed;
		std::vector<springai::AIFloat3> outside;  // rejected by the influence rule
		int counts[static_cast<int>(Reject::_SIZE_)] = {0};
	};
	// One def's search over the grid
	struct SDefResult {
		CCircuitDef* def = nullptr;
		CTurretValue::SResult search;
		int counts[static_cast<int>(Reject::_SIZE_)] = {0};  // the costly rules (SITE, UNSAFE)
		int targetCount = 0;  // the enemy targets searched against (for the log)
	};
	// The last order, for choke_overlay turrets: the def built, else the last tried
	struct SLast {
		int frame = -1;
		springai::AIFloat3 centre;
		float radius = 0.f;
		bool isFound = false;
		SGrid grid;
		SDefResult res;
		std::string line;  // the log line
	};

	CTurretPicker(CCircuitAI* circuit);
	virtual ~CTurretPicker();

	// Picks the def and spot and queues the DEFENCE job there for the builder; nullptr if nothing is worth its cost
	IBuilderTask* Order(const STurretOrder& order);
	// On arrival of builder: the job's spot is still out of its threat, and worth KEEP_SHARE of the order's threshold
	bool IsStillWorth(const CBDefenceTask* task, CCircuitUnit* builder);

	// A static that defends the ground around it: armed, not a Claw mine or a missile (customParams.mobilebuilding), not
	// in turret.not_defence
	bool IsDefence(const CCircuitDef* cdef) const;
	bool IsGroundGun(const CCircuitDef* cdef) const;  // IsDefence and hits ground: what the creep steps and fears
	// C of a choke of our current line or the enemy line, before the cap: turret.choke, + choke_econ x our economy split
	// by traffic (econ: that part), + choke_enemy on the enemy line; shield: turret.choke_shield's part of an enemy line
	// choke (the C of the current line chokes behind it, its traffic share; shieldEcon: their economy in it). Live chokes
	// only; worked out once a frame
	struct SChokeWorth {
		float metal = 0.f;
		float econ = 0.f;
		float shield = 0.f;
		float shieldEcon = 0.f;
	};
	const std::map<int, SChokeWorth>& GetChokeWorths() const;
	float GetChokeShield(int choke) const;  // its shield, capped by turret.choke_cap; 0 off the enemy line
	// Its shield over turret.choke_cap (1000 with no cap), at most 1: what the callers and the creep weigh by
	float GetShieldShare(int choke) const;
	float CapChoke(float metal) const;  // turret.choke_cap
	// The creep's threat rule at pos for builder (as its orders and their arrival use it): the creep waits on it
	bool IsCreepThreatened(CCircuitUnit* builder, const springai::AIFloat3& pos) const;
	// A known enemy building: not a fake, a Claw mine or a missile. isFresh: and in radar or sight in the last 3
	// minutes, so the ghost of one that died out of sight drops out
	bool IsEnemyBuilding(const CEnemyInfo* enemy, bool isFresh) const;

	// Our ally team's share of the map's metal spots, finished mexes only
	float GetMexShare() const;
	// Traffic of the field summed over a range's cells, in metal: x turret.horizon x weight, once per route
	float TrafficMetal(float amount, float range, float weight) const;
	// E before its weight: known enemy buildings within reach of centre seen in the last 3 minutes, at cost, an enemy mex
	// at its income x turret.horizon. Shared with CSpotScorer::FindSpot
	// KNOWN (turret.arty): every known one, ghosts out of radar and LOS too, each at its cost; SILO (turret.silo): of
	// those, the ones over silo_target_cost or under silo_target_health
	enum class EnemySet: char {FRESH, KNOWN, SILO};
	std::vector<CTurretValue::STarget> GetEnemyTargets(const springai::AIFloat3& centre, float reach,
			EnemySet set = EnemySet::FRESH) const;
	// A and C for CSpotScorer::FindSpot, as an order counts them for def at a spot within radius of centre (weighed,
	// line-tested for what def hits, halved for covering towers), and the known enemy buildings F reads there
	struct SSpotShare {
		std::vector<CTurretValue::STarget> targets;  // A and C
		std::vector<springai::AIFloat3> enemyBuildings;  // within radius + defence.infl_rad
	};
	SSpotShare GetSpotShare(CCircuitDef* def, const springai::AIFloat3& centre, float radius) const;
	// F before it is normalised (CTurretValue::SCandidate::enemyInfl): 2 x (1 - d / defence.infl_rad) per building
	float GetEnemyInfl(const std::vector<springai::AIFloat3>& enemyBuildings, const springai::AIFloat3& pos) const;
	// The turret.tiers entry def is in, from 1; 0 if none (turret.light)
	int GetTier(const CCircuitDef* def) const;
	bool IsLight(const CCircuitDef* def) const;
	// turret.crowd_count: true when def is light and pos has that many other light turrets within turret.crowd_radius:
	// the caller doesn't place it. Logs the refusal and credits the turret account turret.crowd_credit
	bool RefuseCrowdedLight(const CCircuitDef* def, const springai::AIFloat3& pos, const char* caller);
	// turret.crowd_count: pos has that many light turrets (or queued light towers) within turret.crowd_radius.
	// The same test as RefuseCrowdedLight, without its log or credit; false with crowd_count off
	bool IsLightCrowded(const springai::AIFloat3& pos) const;
	// A defence of our ally team near a spot (ForEachTurretNear)
	struct STurretNear {
		const CCircuitDef* def;  // this AI's own
		springai::AIFloat3 pos;
		const char* whose;  // "one of ours", "an ally's", "a job of ours"
		IBuilderTask* job;  // ours: the job on it (a nanoframe's, or one not started), nullptr when finished or an ally's
	};
	// The defences (IsDefence) of our ally team within radius of pos (2D): finished or being built, ours only while a
	// job of ours is on the frame (ZK frames don't decay, so an abandoned one would block for good) and an ally's
	// always, then our jobs not started yet, skip left out. By the engine's area query: current to the frame, local,
	// and in this AI's own defs (the ally team's unit list carries the first Wires AI's)
	void ForEachTurretNear(const springai::AIFloat3& pos, float radius, const IBuilderTask* skip,
			const std::function<void (const STurretNear&)>& fn) const;
	// turret.same_radius: the nearest defence of def's type within it of pos (ForEachTurretNear, skip left out: a
	// job's own tower). None for a def that isn't a defence, or with same_radius off
	std::optional<STurretNear> FindSameTurret(const CCircuitDef* def, const springai::AIFloat3& pos,
			const IBuilderTask* skip = nullptr) const;

	SConfig& GetConfig() { return config; }
	const SConfig& GetConfig() const { return config; }
	const SLast& GetLast() const { return last; }
	bool IsAnyCaller() const {
		return config.isAfterFlee || config.isNearEnemy || config.isShortChoke || config.isEnemyLine || config.isArtillery
			|| !config.heavy.empty() || !config.arty.defs.empty() || !config.silo.defs.empty();
	}
	bool IsHeavy(const CCircuitDef* def) const;  // one of turret.heavy
	bool IsArty(const CCircuitDef* def) const;  // one of turret.arty
	bool IsSilo(const CCircuitDef* def) const;  // one of turret.silo
	// turret.arty, turret.silo, before a search about centre (within turret.radius): the known enemy buildings within reach of any
	// candidate, at their full weight (no halving, no line of fire), reach the least minBase of defs. False: no spot
	// can be worth it, so the search is skipped. outRatio: that metal over the least minBase
	bool CanSweepBeWorth(const springai::AIFloat3& centre, const std::vector<CCircuitDef*>& defs, float& outRatio) const;
	bool IsBig(const CCircuitDef* def) const { return IsHeavy(def) || IsArty(def) || IsSilo(def); }

private:
	// Light turrets within turret.crowd_radius of pos (ForEachTurretNear)
	int CountLight(const springai::AIFloat3& pos) const;
	// The nearest of turrets of def's type within turret.same_radius of pos, or nullptr
	const STurretNear* FindSame(const std::vector<STurretNear>& turrets, const CCircuitDef* def,
			const springai::AIFloat3& pos) const;

	// Gathered once per order
	struct SGun {  // an armed static for the creep's threat rule
		springai::AIFloat3 pos;
		float sqReach;
		float power;
	};
	struct SGather {
		springai::AIFloat3 centre;
		float radius;
		bool isCreep = false;
		bool isAlly = true;  // STurretOrder::isAlly
		std::vector<SGun> enemyGuns;  // known enemy statics that hit ground, reach = range + creep_margin
		std::vector<SGun> ourGuns;  // finished ones of ours and allies' that hit ground, reach = range
		// Within radius + the longest range, before they are weighed for a def (metal: traffic in metal/s, the rest in
		// metal), halved per covering tower
		std::vector<CTurretValue::STarget> raws;
		std::vector<CTurretValue::STarget> artyEnemies;  // turret.arty's E (EnemySet::KNOWN), halved as raws
		// turret.silo's (EnemySet::SILO), halved as raws and for each silo of our ally team that reaches them
		std::vector<CTurretValue::STarget> siloEnemies;
		// turret.big_arty_range: known enemy artillery, its position and squared reach (range + 100)
		std::vector<std::pair<springai::AIFloat3, float>> enemyArty;
		std::vector<springai::AIFloat3> ourBuildings;  // within radius + defence.infl_rad
		std::vector<springai::AIFloat3> enemyBuildings;  // within radius + ENEMY_INFL_RADIUS
		// turret.foremost: the enemy's bases (CChokeMap::GetEnemyBases), and our ground turrets' nearest squared
		// distance to one (finished or being built, ours and allies', and our queued jobs; on a job's arrival check
		// its own tower and the queued jobs left out)
		std::vector<springai::AIFloat3> enemyBases;
		float foremostSq = std::numeric_limits<float>::max();
		std::vector<STurretNear> sames;  // turret.same_radius: within radius + it
		// turret.heavy_short_value: the order's short choke (its gap) and its shortfall now; none: -RgtVector, 0
		springai::AIFloat3 shortPos = -RgtVector;
		float shortfall = 0.f;
	};

	void ReadConfig();
	std::vector<CCircuitDef*> GetDefs(const STurretOrder& order, const springai::AIFloat3& centre) const;
	// defs: those searched for, which decide what else is gathered: turret.arty's E (artyEnemies), turret.silo's
	// (siloEnemies), known enemy artillery for a big one (enemyArty). With none of them, these stay empty
	SGather Gather(const springai::AIFloat3& centre, float radius, float maxRange, const springai::AIFloat3& skipTower,
			bool isTraffic, const std::vector<CCircuitDef*>& defs) const;
	// Its weapon's, a silo's turret.silo_range
	float GetRange(const CCircuitDef* def) const;
	// A clear line of fire for def (CSpotScorer::MakeClearFn): any for a silo, whose missiles go up first
	CTurretValue::ClearFn MakeClearFn(const CCircuitDef* def) const;
	std::vector<CTurretValue::STarget> MakeTargets(CCircuitDef* def, const SGather& gather) const;
	SGrid MakeGrid(CCircuitUnit* builder, const SGather& gather) const;
	// The cheap hard rules at (x, z): NONE and out filled, or the first rule it fails
	Reject MakeCandidate(CCircuitUnit* builder, const SGather& gather, float x, float z,
			CTurretValue::SCandidate& out) const;
	// The costly ones, for a candidate about to be scored: buildable and open there (c moves to the build grid), and
	// safe for the builder
	Reject FinishCandidate(CCircuitDef* def, CCircuitUnit* builder, const SGather& gather,
			CTurretValue::SCandidate& c) const;
	void FillCandidate(CCircuitUnit* builder, const SGather& gather, const springai::AIFloat3& pos,
			CTurretValue::SCandidate& out) const;
	SDefResult SearchDef(CCircuitDef* def, CCircuitUnit* builder, const SGather& gather,
			const std::vector<CTurretValue::SCandidate>& candidates) const;
	CTurretValue::SParams MakeParams(CCircuitDef* def) const;
	float GetNearestOurs(const SGather& gather, const springai::AIFloat3& pos) const;
	// turret.heavy_short_value: gather's short choke, from the frontline's current shortfall at chokeId (< 0: none)
	void GatherShort(SGather& gather, int chokeId) const;
	// turret.heavy_cover: allied cover at pos (CAllyCover, no group left out); 0 while cover is off
	float GetCoverAt(const springai::AIFloat3& pos) const;
	// turret.big_arty_range: pos within the reach of known enemy artillery gathered about the search
	bool IsInEnemyArty(const SGather& gather, const springai::AIFloat3& pos) const;
	static float SqDistToBase(const SGather& gather, const springai::AIFloat3& pos);  // to the nearest enemy base
	float GetForemostBonus(const SGather& gather, const springai::AIFloat3& pos) const;  // turret.foremost, or 0
	void GatherGuns(SGather& gather) const;  // the creep's: enemyGuns and ourGuns about the radius
	// Threat at pos for builder: above THREAT_MIN; for the creep (gather.isCreep), its own rule
	bool IsThreatened(const SGather& gather, CCircuitUnit* builder, const springai::AIFloat3& pos) const;

	CCircuitAI* circuit;
	SConfig config;
	float inflRadius;  // defence.infl_rad in elmos
	SLast last;
	mutable std::map<int, SChokeWorth> chokeWorths;  // GetChokeWorths, this frame's
	mutable int chokeWorthFrame = -1;
	mutable int chokeWorthVersion = -1;
	mutable int shieldLogFrame = 0;
};

} // namespace circuit

#endif // SRC_CIRCUIT_MODULE_TURRETPICKER_H_
