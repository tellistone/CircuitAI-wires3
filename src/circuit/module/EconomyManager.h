/*
 * EconomyManager.h
 *
 *  Created on: Sep 5, 2014
 *      Author: rlcevg
 */

#ifndef SRC_CIRCUIT_MODULE_ECONOMYMANAGER_H_
#define SRC_CIRCUIT_MODULE_ECONOMYMANAGER_H_

#include "module/Module.h"
#include "task/UnitTask.h"
#include "unit/CoreUnit.h"
#include "util/AvailList.h"

#include "AIFloat3.h"

#include <set>
#include <map>
#include <memory>
#include <functional>
#include <vector>
#include <cstdint>

namespace springai {
	class Resource;
	class Economy;
}

namespace circuit {

#define INCOME_SAMPLES	5
#define HIDDEN_STORAGE	10000.0f

extern const char* RES_NAME_METAL;
extern const char* RES_NAME_ENERGY;

class IBuilderTask;
struct STerrainMapArea;
class CGameTask;
class CEnergyGrid;
struct SBuildChain;

class CEconomyManager: public IModule {
public:
	friend class CEconomyScript;

	CEconomyManager(CCircuitAI* circuit);
	virtual ~CEconomyManager();

private:
	void ReadConfig();
	void Init();

public:
	virtual int UnitCreated(CCircuitUnit* unit, CCircuitUnit* builder) override;
	virtual int UnitFinished(CCircuitUnit* unit) override;
	virtual int UnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker) override;
	virtual int UnitDestroyed(CCircuitUnit* unit, CEnemyInfo* attacker) override;

	springai::Resource* GetMetalRes() const { return metalRes; }
	springai::Resource* GetEnergyRes() const { return energyRes; }
	CEnergyGrid* GetEnergyGrid() const { return energyGrid; }
	CCircuitDef* GetMexDef() const { return mexDef; }
	// One of the energy producers the economy builds (economy.energy), whatever is available now
	bool IsEnergyDef(CCircuitDef* cdef) const { return energyDefs.GetAll().count(cdef) > 0; }
	// The cheapest energy that can stand at pos; isOrFill: else the cheapest fill def, which the fill places itself
	CCircuitDef* GetLowEnergy(const springai::AIFloat3& pos, float& outMake, bool isOrFill = false) const;
	CCircuitDef* GetPylonDef() const { return pylonDef; }
	float GetPylonRange() const { return pylonRange; }
	// economy.energy.pylon_inc: least metal income for the grid linker's dear pieces (over 100 metal: energypylon)
	// x economy.energy.pylon_inc_time at the current game second
	float GetPylonIncCenter() const { return pylonIncCenter * GetPylonIncMult(); }
	float GetPylonIncNode() const { return pylonIncNode * GetPylonIncMult(); }
	float GetPylonIncLink() const { return pylonIncLink * GetPylonIncMult(); }
	float GetPylonIncMult() const;
	// An energypylon from the grid linker or a build chain's "pylon" (not the grid link watchdog): avg metal income
	// x ecoFactor at least minMetalInc, and avg energy income x ecoFactor at least economy.energy.pylon_energy_inc
	bool CanAffordPylon(float minMetalInc) {
		return (GetAvgMetalIncome() * ecoFactor >= minMetalInc) && (GetAvgEnergyIncome() * ecoFactor >= pylonEnergyInc);
	}
	// The energy planner's limit for this def on this map type (economy.energy.land/water), 0 = not built
	int GetEnergyLimit(CCircuitDef* cdef) const {
		auto it = engyLimits.find(cdef);
		return (it != engyLimits.end()) ? it->second : 0;
	}
	void AddEnergyDefs(const std::set<CCircuitDef*>& buildDefs);  // add available energy defs
	void RemoveEnergyDefs(const std::set<CCircuitDef*>& buildDefs);
	CCircuitDef* GetDefaultDef() const { return defaultDef; }

	void UpdateResourceIncome();
	float GetAvgMetalIncome() const { return metalIncome; }
	// Metal income without reclaim: our share of the ally team's mex, overdrive and constructor metal, from ZK's
	// overdrive gadget (GetAvgMetalIncome when the gadget doesn't report it)
	float GetEcoMetalIncome() const;
	float GetTeamMetalIncome() const;  // the ally team's mex, overdrive and misc metal (ZK's overdrive gadget), else ours
	float GetAvgEnergyIncome() const { return energyIncome; }
	// Perceived income multiplier: (allies alive - 1) x eps_step + 1, every 10 s. Constructor counts and build_sec use
	// raw income
	float GetEcoFactor() const { return ecoFactor; }
	// Seconds of income a job may cost and still be repaired or assisted (MAX_BUILD_SEC x economy.build_sec curve)
	float GetMaxBuildSec() const;
	float GetPullMtoS() const { return pullMtoS; }
	// economy.chat: public chat lines for testing (ms_pull_chat, the threat floor's Defending / Attacking)
	bool IsChat() const { return isChat; }
	float GetPullMtoSArmyMult() const { return mspArmyMult; }
	float GetPullMtoSArmyRatio() const { return mspArmyRatio; }  // enemy/ours; < 0 = army factor off (before since, no enemy army)
	// ms_pull while metal stalls (IsMetalStall): a factory waits while the factories' pull, its own build power
	// included, x ms_pull is above the constructors' pull, unless no constructor spends at all. Pulls are the build
	// power on jobs (ITaskManager::GetMetalPull; mex and pylon jobs left out while mex_max >= 1). Constructors hold
	// all new spending in a stall (CBuilderManager stall rule), whatever ms_pull says
	bool IsFactoryOverShare(CCircuitUnit* unit);
	float GetMetalCur();
	float GetMetalStorage() { return GetStorage(metalRes); }  // usable metal storage
	float GetMetalPull();
	float GetEnergyCur();
	float GetEnergyPull();
	float GetEnergyUse();
	bool IsMetalEmpty();
	bool IsMetalFull();
	bool IsEnergyStalling();
	bool IsEnergyEmpty();
	// Stall latches (UpdateEconomy): on while a resource runs short, so build power added now only slows every job
	bool IsMetalStall();
	bool IsEnergyStall();
	bool IsStalling() { return IsMetalStall() || IsEnergyStall(); }
	// Short of energy: worse off than metal (IsEnergyStalling), or the energy stall latch is on
	bool IsEnergyShort() { return IsEnergyStalling() || IsEnergyStall(); }
	bool IsEnergyOverflow() const { return overflow.isOverflow; }  // economy.energy.overflow.waste
	// Job and ZK build priority for an energy job: HIGH while short of energy, else NORMAL. Geothermal gets
	// economy.energy.geo.priority instead when that is higher, except while metal stalls (mex jobs go first then)
	IUnitTask::Priority GetEnergyPriority(const CCircuitDef* cdef);
	bool IsExcessed() const { return metalProduced > metalUsed; }
	int GetBuildDelay() const { return buildDelay; }

	bool IsAllyOpenSpot(int spotId) const;
	// Metal spots an enemy mex we know of stands on (seen; a building keeps its last seen position out of sight)
	std::set<int> GetEnemyMexSpots() const;
	bool IsEnemyMexAt(const springai::AIFloat3& pos) const;  // on pos's spot
	// A friendly armed static of any ally (finished or a nanoframe) already reaches pos: no escort needed there
	bool IsEnemyMexCovered(const springai::AIFloat3& pos) const;
	bool IsOpenSpot(int spotId) const;
	void SetOpenSpot(int spotId, bool value);
	bool IsIgnorePull(const IBuilderTask* task) const;
	bool IsIgnoreStallingPull(const IBuilderTask* task) const;
	// A job the stall rule lets builders start or join: a building that ends the current stall (mex or pylon in a
	// metal stall, energy in an energy stall), or a NOW factory (the replacement, or the early factory)
	bool IsStallFix(const IBuilderTask* task) const;

	IBuilderTask* MakeEconomyTasks(const springai::AIFloat3& position, CCircuitUnit* unit = nullptr);
	// isEnergy: energy jobs too (else a geothermal), MakeEconomyTasks' choice
	IBuilderTask* UpdateMetalTasks(const springai::AIFloat3& position, CCircuitUnit* unit, bool isEnergy);
	// A visible reclaimable feature with at least 1 metal left
	struct SReclaimFeature {
		springai::AIFloat3 pos;  // corrected onto the map (impulsed flying wrecks)
		float metal;      // of the whole feature
		float metalLeft;
	};
	// Of the given feature ids (COOAICallback::GetFeatureIds/GetFeatureIdsIn)
	std::vector<SReclaimFeature> GetReclaimFeatures(const std::vector<int>& featureIds);
	// Metal left in visible reclaimable features that builderDef from position can reach with no threat on them.
	// Cached per terrain area for 10s.
	float GetReclaimMetal(CCircuitDef* builderDef, const springai::AIFloat3& position);
	IBuilderTask* UpdateReclaimTasks(const springai::AIFloat3& position, CCircuitUnit* unit, bool isNear = true);
	// Reclaim target rank: lower is better. Distance over (metal left)^reclaimValueExp
	float GetReclaimRank(float sqDist, float metalLeft) const;
	// Best-ranked feature from position that isAccepted takes, or nullptr. Ordered lazily (heap), so a search
	// that stops early doesn't sort the whole list.
	const SReclaimFeature* FindReclaimFeature(const springai::AIFloat3& position, const std::vector<SReclaimFeature>& features,
			const std::function<bool (const SReclaimFeature&)>& isAccepted) const;
	// Reachable, and not under enemy threat that beats unit in enemy-held area. Sets unit's threat type.
	bool IsReclaimSafe(CCircuitUnit* unit, const springai::AIFloat3& pos) const;
	struct SReclaimTravel {
		float minSec;  // at 1 metal left
		float maxSec;  // at reclaimTravelMetal and above
	};
	// Seconds of travel allowed to a feature with metalLeft on the near reclaim search
	float GetReclaimTravelSec(const SReclaimTravel& travel, float metalLeft) const;
	// Reclaim job takes another constructor while its metal is above reclaimHelperSec of the build power on it
	float GetReclaimHelperSec() const { return reclaimHelperSec; }
	// Before this frame a non-combat constructor needs an escort (or a defended cluster) to build a mex
	int GetMexEscortFrame() const { return mexEscortFrame; }
	// economy.opening: the opening's rules are on until our ally team's finished mexes are over fair_share of its fair
	// share of spots (the map's over the ally teams), or no open spot has passed the mex spot test (and the mex board
	// holds none) for OPENING_NO_SPOT seconds, or its time (when set) passes. Off from the start on a map with no spots
	bool IsOpening() const { return isOpening; }
	int GetOpeningLogEnd() const { return openingLogEnd; }  // economy.opening.log: OPENING lines until this frame, -1 = off
	// Open spots in GetTestedSpots, and those of them on safe ground (CMilitaryManager::IsSafeGround); counted once a
	// second in the opening
	unsigned GetOpenSpotCount() const { return openSpotCount; }
	unsigned GetSafeSpotCount() const { return safeSpotCount; }
	// The mex job search's spot test: open, not ours yet, no threat, reachable (by unit, or by any builder) and free
	// to build on, or held by an enemy mex we can clear. isHeldOpen: a spot the mex board holds counts as open.
	// isSafe false: threat aside (a mex board walker's test, CMexBoard::RateBuilders)
	std::function<bool (int spot)> GetMexSpotTest(CCircuitUnit* unit, bool isHeldOpen = false, bool isSafe = true) const;
	// The spots that pass it for any builder, the mex board's held ones too, and in team games not nearer an ally's
	// base or factory than ours (the ally takes it); worked out at most once a second (the opening's spot count and the
	// board share it), so a spot may have closed since: check IsAllyOpenSpot
	const std::vector<int>& GetTestedSpots();
	// mex_front cluster score of a commander's search (comm_bias) or another builder's; empty = plain nearest spot.
	// It ranks only the mex_front.clusters nearest clusters (CMetalManager::FindNearSpots)
	std::function<float (int cluster, float dist)> GetMexScore(bool isComm) const {
		return GetMexFrontScore(isComm ? mexFrontCommBias : mexFrontBias);
	}
	unsigned GetMexFrontClusters() const { return mexFrontClusters; }
	IBuilderTask* EnqueueMex(int index);  // a HIGH mex job on spot index
	// The energy a build chain queues beside its building at pos (IBuilderTask::ExecuteChain): the low energy there
	// while our income is under the chain's energy, beside a spot worth it on a "mex" chain; nullptr = none
	CCircuitDef* GetChainEnergy(const SBuildChain* chain, const springai::AIFloat3& pos) const;
	IBuilderTask* UpdateEnergyTasks(const springai::AIFloat3& position, CCircuitUnit* unit = nullptr);
	// Escalation mode: a NOW job for cdef at its rear site (economy.energy.rear), else near the base; nullptr = no site
	IBuilderTask* EnqueueEscalationEnergy(CCircuitDef* cdef);
	// Queue a geo on the nearest free, safe vent when none is queued and income allows
	IBuilderTask* UpdateGeoTasks(const springai::AIFloat3& position, CCircuitUnit* unit = nullptr);
	// Mex job at the best open spot for a builder at position (unit = nullptr: any builder that can reach it)
	IBuilderTask* UpdateMexTasks(const springai::AIFloat3& position, CCircuitUnit* unit);
	IBuilderTask* UpdateFactoryTasks(const springai::AIFloat3& position, CCircuitUnit* unit = nullptr);
	IBuilderTask* UpdateFactoryTasks();
	IBuilderTask* UpdateStorageTasks();
	IBuilderTask* UpdatePylonTasks();
	// economy.energy.fill: cheap energy placed to overdrive every mex and link up the grid
	bool IsFillDef(CCircuitDef* cdef) const { return fillDefs.find(cdef) != fillDefs.end(); }
	// A job for fill def cdef near pos (the builder's, or a new mex's), within fill_dist (a third of it while short of
	// energy), on a site that links (CEnergyGrid::FindFillSite): beside the nearest mex of ours on no grid with energy;
	// else in the nearest open gap of the grid plan; else beside a mex of the grid with the least energy per mex.
	// Reachable by unit (nullptr: by some builder). nullptr = not a fill def, or none of these
	IBuilderTask* EnqueueFillEnergy(CCircuitDef* cdef, const springai::AIFloat3& pos, CCircuitUnit* unit,
			IUnitTask::Priority priority);
	// Whether EnqueueFillEnergy would find a site
	bool HasFillSite(CCircuitDef* cdef, const springai::AIFloat3& pos, CCircuitUnit* unit);
	float GetFillDist(CCircuitDef* cdef);  // how far a fill site may be; 0 = not a fill def, or fill is off
	// A fill site for cdef: off allied buildings, safe, allowed (IsAllowedAt) and in reach of unit (nullptr: of some
	// builder in its area)
	std::function<bool (const springai::AIFloat3& p)> GetFillPredicate(CCircuitDef* cdef, CCircuitUnit* unit);
	// EnqueueFillEnergy; else a job at pos (shake), if cdef can stand there and isn't a base_only piece on land
	// (IsBaseOnlyAt: it would clump there). nullptr = none
	IBuilderTask* EnqueueCheapEnergy(CCircuitDef* cdef, const springai::AIFloat3& pos, CCircuitUnit* unit,
			IUnitTask::Priority priority, float shake);
	// economy.energy.base_only: cdef is such a def and the game wouldn't build it as tidal at pos (ground above the
	// game's tidalHeight). Such a piece goes only beside a bare mex or into a gap of the grid plan, never by a fallback
	bool IsBaseOnlyAt(CCircuitDef* cdef, const springai::AIFloat3& pos) const;
	// False when IsBaseOnlyAt and pos is outside the base: base_only.radius around the base position, at most the
	// base defence radius (0.3 of the map diagonal, clamped to defence.base_rad). Checked on sites only, never on where
	// the builder stands
	bool IsAllowedAt(CCircuitDef* cdef, const springai::AIFloat3& pos) const;
	// An infolog line for a solar or wind job (economy.energy.fill defs) or grid linker piece just queued, naming the
	// path that placed it: ENERGY_JOB <m:ss> <def> <path> at (x, z) [from (x, z) to (x, z): the gap's ends]
	void LogEnergyJob(const CCircuitDef* cdef, const char* path, const springai::AIFloat3& pos,
			const springai::AIFloat3* from = nullptr, const springai::AIFloat3* to = nullptr) const;

	// Grid consumers (customParams.neededlink: Big Bertha, Cerberus, superweapons, ...) work only on a grid with
	// that much energy. False before Init
	bool IsGridConsumer(CCircuitDef* cdef) const;
	// Is a grid with margin x cdef's need within reach of pos, counting the pylons the watchdog may build
	// (true for non-consumers)
	// maxPylons, margin: < 0 the grid_link config's (turret.big_grid_pylons, big_grid_margin for big turrets)
	bool IsGridReachable(CCircuitDef* cdef, const springai::AIFloat3& pos, int maxPylons = -1, float margin = -1.f);

	// Needs a geothermal vent (energygeo, energyheavygeo); read once per def, no engine call.
	// By def id: allied units' defs can belong to another AI instance on our ally team (CAllyTeam::UpdateFriendlyUnits)
	bool IsGeoDef(const CCircuitDef* cdef) const {
		return (cdef != nullptr) && (geoDefIds.find(cdef->GetId()) != geoDefIds.end());
	}
	// Nearest free geothermal vent for cdef (a geo def) that is safe and,
	// with a unit, reachable by it; -RgtVector if none
	springai::AIFloat3 FindGeoSpot(CCircuitDef* cdef, const springai::AIFloat3& position, CCircuitUnit* unit = nullptr);
	bool IsRearDef(CCircuitDef* cdef) const { return rearInfos.find(cdef) != rearInfos.end(); }
	// Cached rear spot of a rear def (economy.energy.rear), if safe and, with a unit, reachable by it; -RgtVector if none
	springai::AIFloat3 GetRearPos(CCircuitDef* cdef, CCircuitUnit* unit);
	// Known geothermal vents (refreshed at most once a minute; vents are added as they are seen, never removed)
	const std::vector<springai::AIFloat3>& GetGeoSpots();

	void AddMorphee(CCircuitUnit* unit);
	void RemoveMorphee(CCircuitUnit* unit) { morphees.erase(unit); }
	void UpdateMorph();

	void OpenStrategy(const CCircuitDef* facDef, const springai::AIFloat3& pos);

private:
	float GetStorage(springai::Resource* res);
	// mex_front cluster score for CMetalManager::GetMexToBuild; empty = plain nearest-spot search
	std::function<float (int cluster, float dist)> GetMexFrontScore(float bias) const;
	std::vector<springai::AIFloat3> GetAllyAnchors() const;  // team games: allied AI bases and allied factories
	// choke.expand: per cluster, the score's factor for being behind a pocket's cut (lower is better); empty when off
	std::vector<float> GetExpandMods() const;
	// Metal of a whole feature of this def, 0 = none or not reclaimable; read once per def
	float GetFeatureDefMetal(int featureDefId);
	void UpdateEconomy();
	void UpdateGeoSpots();
	bool IsGeoFeatureDef(int featureDefId);  // cached per def, like GetFeatureDefMetal
	bool IsGeoSpotTaken(const springai::AIFloat3& spot) const;  // one of our geo jobs already went for it
	void UpdateGeoMorph();

	Handlers2 createdHandler;
	Handlers1 finishedHandler;
	EHandlers destroyedHandler;

	springai::Resource* metalRes;
	springai::Resource* energyRes;
	springai::Economy* economy;
	CEnergyGrid* energyGrid;

	struct SClusterInfo {
		CCircuitUnit* factory;
		int metalFrame;
	};
	std::vector<SClusterInfo> clusterInfos;
	int commMetalFrame = -FRAMES_PER_SEC;  // MakeEconomyTasks' slot for a commander that skips energy
	float pylonRange;
	float pylonLinkInc;
	int linkStuckFrames;  // economy.energy.link_stuck_sec, 0 = off
	// economy.energy.overflow: energy the game can't use (made on grids without enough mexes, storage full)
	struct SOverflow {
		float waste;  // E/s of our share of the ally team's waste (averaged) above which energy overflows
		float highInc;  // linker pieces at HIGH while overflowing and avg energy income x ecoFactor >= this, < 0 = never
		std::set<CCircuitDef*> hold;  // not planned while overflowing, unless energy is short
		float avgWaste = 0.f;  // OD_team_energyWaste / OD_allies, moving average over about 10 s
		bool isOverflow = false;
	} overflow;
	void UpdateLinkerPieces();  // stuck pieces stop blocking the tree; HIGH while overflowing or stuck
	float pylonIncCenter;  // economy.energy.pylon_inc.center
	float pylonIncNode;  // economy.energy.pylon_inc.node
	float pylonIncLink;  // economy.energy.pylon_inc.link
	float pylonEnergyInc;  // economy.energy.pylon_energy_inc
	std::vector<std::pair<float, float>> pylonIncCurve;  // economy.energy.pylon_inc_time: x = game seconds
	std::set<CCircuitDef*> fillDefs;  // economy.energy.fill.unit
	std::set<CCircuitDef*> baseOnlyDefs;  // economy.energy.base_only.unit
	float baseOnlyRadius;  // economy.energy.base_only.radius, capped by the base defence radius; <= 0: that radius
	float fillDist;  // economy.energy.fill.max_dist
	float tidalHeight;  // the game's: wind on ground at or below it is tidal
	CCircuitDef* pylonDef;  // TODO: Move into CEnergyGrid?

	CCircuitDef* mexDef;
	CCircuitDef* storeDef;
	CCircuitDef* defaultDef;

	// NOTE: MetalManager::SetOpenSpot used by whole allyTeam. Therefore
	//       local spot's state descriptor needed for better expansion
	std::vector<bool> openSpots;  // AI-local metal info
	int mexCount;

	struct SEnergyExt {
		float make;
		int limit;
	};
	CAvailList<SEnergyExt> energyDefs;
	std::unordered_map<CCircuitDef*, int> engyLimits;

	std::vector<std::pair<float, float>> ecoStepCurve;  // economy.eps_step: x = game seconds
	float ecoFactor;
	void UpdateEcoFactor();
	int switchTime;
	int lastFacFrame;
	float factoryIncome;  // factory_income: at least 1 + floor(metal income without reclaim / this) factories, 0 = off
	int factoryTryFrame;  // the next frame a due factory (switch timer or factory_income) may be tried

	struct SEnergyFactorInfo {
		float startFactor;
		float endFactor;
		int startFrame;
		int endFrame;
		float fraction;
	} efInfo;
	float energyFactor;

	struct SBuildDelayInfo {
		int startDelay;
		int endDelay;
		int startFrame;
		int endFrame;
		float fraction;
	} bdInfo;
	int buildDelay;  // frames

	std::vector<float> metalIncomes;
	std::vector<float> energyIncomes;
	int indexRes;
	float metalIncome;
	float energyIncome;
	float metalProduced;
	float metalUsed;
	float metalMod;
	int mexMax;
	bool isAllyMexMax;
	int mexEscortFrame;
	void UpdateOpening();
	// The commander's plop (and its forced morph), once its facplop rules param is set or retries frames have passed
	void StartCommander(ICoreUnit::Id unitId, int retries);
	bool isOpening = false;
	int openingEnd = 0;  // frame, 0 = no time limit
	float openingFairShare = 0.f;  // opening.fair_share, 0 = off
	int openingLogEnd = -1;
	int noSpotFrame = -1;  // since then no open spot passed the test, -1 = some did
	unsigned openSpotCount = 0;
	unsigned safeSpotCount = 0;
	std::vector<int> testedSpots;  // GetTestedSpots
	int testedFrame = -1;
	float mexJobMod;
	float mexFrontBias;  // mex_front.bias: a number or a density curve, fixed at the start
	float mexFrontCommBias;  // mex_front.comm_bias: bias when a commander starts the search (number or density curve)
	unsigned mexFrontClusters;
	float mexFrontStarted;
	float reclaimValueExp;
	float reclaimHelperSec;
	float reclaimUntakenSec;  // a wreck job nobody takes expires after this (the task timeout runs only while untaken)
	float reclaimStoreAt;
	float reclaimTravelMetal;
	float reclaimTravelFloor;
	SReclaimTravel reclaimTravel;
	SReclaimTravel reclaimTravelStarved;

	struct SPullMtoS {
		float pull;
		int mex;
		float fraction;
		inline bool operator< (const SPullMtoS& rhs) const { return mex < rhs.mex; }
		inline bool operator() (const SPullMtoS& lhs, const int rhs) { return lhs.mex < rhs; }
	};
	std::vector<SPullMtoS> mspInfos;
	float pullMtoS;  // mobile to static metal pull ratio
	// ms_pull multipliers: ms_pull_income [[<metal income>, <mult>], ...] from the start, ms_pull_army
	// {"since": <seconds>, "curve": [[<enemy/ours army metal>, <mult>], ...]} from that game time; empty curve = 1
	std::vector<std::pair<float, float>> mspIncomeCurve;
	std::vector<std::pair<float, float>> mspArmyCurve;
	// ms_pull_mex [[<ally mex share 0..1>, <mult>], ...]: ally-team finished mexes / all metal spots, read every 10 s
	// (as build_chain.json porcupine.budget.mex); ms_pull_map [[<map player density>, <mult>], ...]: shortest edge x
	// half the longest in 512-elmo squares / our allied team size (CMilitaryManager::GetMapDensity), fixed at the start
	std::vector<std::pair<float, float>> mspMexCurve;
	int mspArmyFrame;
	int mspMexFrame;  // next ms_pull_mex read
	std::vector<std::pair<float, float>> buildSecCurve;  // economy.build_sec.curve: x = game seconds
	int buildSecFrame;  // economy.build_sec.since, in frames
	float mspIncomeMult;
	float mspArmyMult;
	float mspMexMult;
	float mspMexX;  // last ally mex share read
	float mspMapMult;
	float mspMapX;  // map player density
	int mspLogFrame;  // next periodic MS_PULL log line
	float mspArmyRatio;  // last army ratio read, < 0 = off
	bool isChat;  // economy.chat
	float mspChatChange;  // ms_pull_chat: relative change that posts an ms_pull chat line, 0 = off
	float mspChatPull;  // ms_pull at the last chat line
	int mspChatFrame;  // no ms_pull chat line before this frame
	float GetOwnPull(CCircuitUnit* unit) const;  // unit's build power unless a job of its already counts it

	int ecoFrame;
	bool isMetalEmpty;
	bool isMetalFull;
	bool isEnergyStalling;
	bool isEnergyEmpty;
	bool isMetalStall;
	bool isEnergyStall;

	int metalCurFrame;
	int metalPullFrame;
	int energyCurFrame;
	int energyPullFrame;
	int energyUseFrame;
	float metalCur;
	float metalPull;
	float energyCur;
	float energyPull;
	float energyUse;

	std::shared_ptr<CGameTask> morph;
	std::set<CCircuitUnit*> morphees;

	// Geothermal
	std::set<CCircuitDef::Id> geoDefIds;  // see IsGeoDef
	std::vector<springai::AIFloat3> geoSpots;  // known geothermal vents
	std::vector<int> geoBlockedFrame;  // per geoSpots: the engine said "can't build" there, don't ask again until this frame
	std::vector<int8_t> featureDefIsGeo;  // by FeatureDef id: 1 = vent, 0 = not, -1 = not read yet
	int geoSpotsFrame;  // next refresh of geoSpots
	std::map<STerrainMapArea*, std::pair<float, int>> reclaimMetal;  // area: <metal, next refresh frame>
	std::vector<float> featureDefMetal;  // by FeatureDef id, see GetFeatureDefMetal; < 0 = not read yet
	float geoThreat;  // max enemy threat at a vent to build there
	IUnitTask::Priority geoPriority;  // economy.energy.geo.priority: job priority for geothermal when energy isn't short
	float geoMorphIncome;  // min avg metal income to morph a geothermal into its upgrade, <0 = never
	int geoMorphFrame;  // earliest frame for geothermal morph
	std::set<CCircuitUnit*> geoMorphees;  // finished geothermals that can morph
	CCircuitUnit* geoMorphing;  // geothermal being morphed (one at a time)
	struct SRearInfo {
		float minDist;  // min distance from the base position
		float maxDist;  // max distance from the base position
		bool isLink;  // prefer spots whose pylon range touches our (or an ally's) grid
		// relax: when no site, up to <relaxSteps> more searches, each with max distance x (1 + grow x step) and the
		// "behind" cone widened by turn degrees a step (90 deg off straight back at first)
		int relaxSteps;
		float relaxGrow;
		float relaxTurn;  // degrees
		bool isAnywhere;  // relax.anywhere: last, the open site nearest the base, any direction and distance
		springai::AIFloat3 pos;  // cached site, -RgtVector = none
		int facing;  // towards the front, for pos
		int nextFrame;  // when to search again
	};
	std::map<CCircuitDef*, SRearInfo> rearInfos;  // economy.energy.rear: energy built behind the base

	// Grid link watchdog (economy.energy.grid_link): our grid consumers (nanoframes too) that the game reports as unpowered
	// get pylons, one at a time, towards the nearest other grid with enough energy
	struct SGridLink {
		int darkReads;  // unpowered reads in a row
		int nextFrame;  // next read
		int backoff;  // frames to wait after a failed attempt (60 s, doubled up to 5 min)
		int pylons;  // pylons queued for it since it was last powered
		springai::AIFloat3 pylonPos;  // our queued pylon's position, -RgtVector = none
		int grid;  // the game's gridNumber the queued pylon grows
		bool isProducer;  // grid_link.producers: linked while its grid has no mex (not by lowpower)
	};
	std::map<ICoreUnit::Id, SGridLink> gridLinks;
	void WatchGridLink(CCircuitUnit* unit);  // a grid consumer of ours, from its nanoframe on
	void AbortGridPylon(const SGridLink& info);  // its queued pylon, unless started
	int gridLinkMaxPylons;  // most pylons per consumer, 0 = watchdog off
	float gridLinkMargin;  // capacity needed = margin x neededlink
	std::set<CCircuitDef*> gridLinkProducers;  // economy.energy.grid_link.producers
	void UpdateGridLinks();
	bool LinkToGrid(CCircuitUnit* unit, SGridLink& info);  // queues a pylon or finds it already in reach; false = can't
	IBuilderTask* FindGridPylonTask(const springai::AIFloat3& pos) const;
	// Open site behind the base (away from start->lane), min..max from the base, safe and, with a unit, reachable
	// by it: linked to the grid if possible, else nearest straight back at max distance; -RgtVector if none.
	// Sets info.facing
	springai::AIFloat3 FindRearPos(CCircuitDef* cdef, SRearInfo& info, CCircuitUnit* unit);
	// One search of FindRearPos: within maxDist of the base, at most 90 + turnDeg degrees off straight back
	springai::AIFloat3 FindRearPosIn(CCircuitDef* cdef, SRearInfo& info, CCircuitUnit* unit, const springai::AIFloat3& basePos,
									 const springai::AIFloat3& frontDir, float maxDist, float turnDeg);
};

} // namespace circuit

#endif // SRC_CIRCUIT_MODULE_ECONOMYMANAGER_H_
