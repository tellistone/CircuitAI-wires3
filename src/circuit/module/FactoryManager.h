/*
 * FactoryManager.h
 *
 *  Created on: Dec 1, 2014
 *      Author: rlcevg
 */

#ifndef SRC_CIRCUIT_MODULE_FACTORYMANAGER_H_
#define SRC_CIRCUIT_MODULE_FACTORYMANAGER_H_

#include "module/UnitModule.h"
#include "task/static/RecruitTask.h"
#include "task/builder/BuilderTask.h"
#include "unit/CircuitUnit.h"

#include <map>

namespace circuit {

class CEconomyManager;
class CFactoryData;

class CFactoryManager: public IUnitModule {
public:
	friend class CFactoryScript;

	CFactoryManager(CCircuitAI* circuit);
	virtual ~CFactoryManager();

private:
	void ReadConfig();
	void Init();
public:
	void Release();

	virtual int UnitCreated(CCircuitUnit* unit, CCircuitUnit* builder) override;
	virtual int UnitFinished(CCircuitUnit* unit) override;
	virtual int UnitIdle(CCircuitUnit* unit) override;
	virtual int UnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker) override;
	virtual int UnitDestroyed(CCircuitUnit* unit, CEnemyInfo* attacker) override;

	CRecruitTask* EnqueueTask(CRecruitTask::Priority priority,
							  CCircuitDef* buildDef,
							  const springai::AIFloat3& position,
							  CRecruitTask::RecruitType type,
							  float radius);
	IUnitTask* EnqueueWait(bool stop, int timeout);
	IBuilderTask* EnqueueReclaim(IBuilderTask::Priority priority,
								 const springai::AIFloat3& position,
								 float radius,
								 int timeout = 0);
	IBuilderTask* EnqueueRepair(IBuilderTask::Priority priority,
								CAllyUnit* target);
private:
	void DequeueTask(IUnitTask* task, bool done = false);

public:
	virtual IUnitTask* MakeTask(CCircuitUnit* unit) override;
	virtual void AbortTask(IUnitTask* task) override;
	virtual void DoneTask(IUnitTask* task) override;
	virtual void FallbackTask(CCircuitUnit* unit) override;

	int GetFactoryCount() const { return factories.size(); }
	std::vector<CCircuitUnit*> GetFactoryUnits() const;  // our factories
	// A finished factory of ours can make constructors now
	bool HasBuilderFactory(int frame) const;
	float GetFactoryPower() const { return factoryPower; }
	bool CanEnqueueTask() const { return factoryTasks.size() < factories.size() * 2; }
	const std::vector<CRecruitTask*>& GetTasks() const { return factoryTasks; }
	CCircuitUnit* NeedUpgrade();
	CCircuitUnit* GetClosestFactory(springai::AIFloat3 position);
//	CCircuitDef* GetClosestDef(springai::AIFloat3& position, CCircuitDef::RoleT role);

	CCircuitDef* GetAirpadDef() const { return airpadDef; }
	CCircuitDef* GetAssistDef() const { return assistDef; }
	springai::AIFloat3 GetClosestHaven(CCircuitUnit* unit) const;
	springai::AIFloat3 GetClosestHaven(const springai::AIFloat3& position) const;

	CRecruitTask* UpdateBuildPower(CCircuitUnit* unit);
	// economy.buildpower_spots: in the opening, a constructor next (a queued one first, the opener's too) while open
	// spots on safe ground outnumber per_builder x our builders (the commander one of them), up to max builders, once
	// our first combat unit is finished, and while the army doesn't fall behind (IsArmyBehind)
	CRecruitTask* UpdateSpotsBuilder(CCircuitUnit* unit);
	// The known enemy army per enemy team (CMilitaryManager::GetEnemyArmyRatio: no commanders or constructors, unseen
	// enemies fade) is over 1.5x ours, or two constructors died within a minute
	bool IsArmyBehind() const;
	// Why a constructor was queued, for the once-a-minute BUILDERS log line
	enum class BuilderWhy: int {INCOME = 0, ARMY, RECLAIM, ROLL, OPENER, SPOTS, _SIZE_};
	void CountBuilder(BuilderWhy why) { ++builderCounts[static_cast<int>(why)]; }
	// Any of the economy.json constructor rules asks for one more (buildDef from its factory at pos); outWhy: the
	// first rule that asked
	bool IsBuilderNeeded(CCircuitDef* buildDef, const springai::AIFloat3& pos, BuilderWhy* outWhy = nullptr) const;
	// isRaiderOnly: quota.raid_defence outnumbered (CRaidDefence::SSiege): only a raider, at high priority; nullptr: none
	CRecruitTask* UpdateFirePower(CCircuitUnit* unit, bool isRaiderOnly = false);
	// quota.raid_defence outnumbered: the factories that make raiders drop every other order, a unit in progress too
	void AbortNonRaiders();
	bool MakesRaiders(CCircuitUnit* unit) const;  // a factory of ours with a raider (IsRaider) unlocked; nullptr: false
	// While paused for escalation (CBuilderManager::IsEscalationBusy): anti-air the response wants (RoleProbability),
	// one at a time, queued as RecruitType::AA, which the pause lets through
	CRecruitTask* UpdateEscalationAA(CCircuitUnit* unit);
	bool IsHighPriority(CAllyUnit* unit) const;
	// nano.hand_off: there may be work for nanos at unit (a new frame, a hit, a retreat arriving): the free ones in reach
	// look for a job now, not when their 3 s wait or the idle pass ends
	void AssistNear(CCircuitUnit* unit);

	// Rebuild beside orphan nanos: our finished nanos (caretakers) in reach of no living factory, as a lost factory
	// leaves them. The factory centre that reaches the most of them (the most central among ties) where the threat map
	// shows no threat now; -RgtVector if none. outCount: the nanos it reaches. Cached for 1 s
	springai::AIFloat3 GetOrphanNanoSite(unsigned* outCount = nullptr);
	unsigned CountOrphanNanosAt(const springai::AIFloat3& pos);  // orphan nanos a factory centred at pos reaches
	// A factory lost with nanos about it and not replaced yet: one goes up beside them as soon as it's safe there,
	// ahead of the switch timer and the factory floor. unit: the constructor asking (nullptr: any). nullptr if none due
	IBuilderTask* UpdateRebuild(CCircuitUnit* unit);
	// A factory job at site (GetOrphanNanoSite): its constructor places it in reach of as many orphan nanos as it can
	// (CBFactoryTask::FindBuildSite). Counts as the replacement for a lost factory
	IBuilderTask* EnqueueOrphanFactory(IBuilderTask::Priority priority, CCircuitDef* facDef,
									   const springai::AIFloat3& site);
	// The lost factory's type if it can be made now, else the usual pick for site
	CCircuitDef* GetRebuildDef(const springai::AIFloat3& site, bool isStart);

	CCircuitDef* GetFactoryToBuild(springai::AIFloat3 position = -RgtVector,
								   bool isStart = false, bool isReset = false);
	void AddFactory(const CCircuitDef* cdef);
	void DelFactory(const CCircuitDef* cdef);
	CCircuitDef* GetRoleDef(const CCircuitDef* facDef, CCircuitDef::RoleT role) const;
	CCircuitDef* GetLandDef(const CCircuitDef* facDef) const;
	CCircuitDef* GetWaterDef(const CCircuitDef* facDef) const;

private:
	void EnableFactory(CCircuitUnit* unit);
	void DisableFactory(CCircuitUnit* unit);
	IUnitTask* DefaultMakeTask(CCircuitUnit* unit);
	IUnitTask* CreateFactoryTask(CCircuitUnit* unit);
	IUnitTask* CreateAssistTask(CCircuitUnit* unit);

	void Watchdog();
	void UpdateIdle();
	void UpdateFactory();

	Handlers2 createdHandler;
	Handlers1 finishedHandler;
	Handlers1 idleHandler;
	EHandlers destroyedHandler;

	std::map<CAllyUnit*, IBuilderTask*> unfinishedUnits;
	std::vector<CRecruitTask*> factoryTasks;  // order matters
	std::vector<IUnitTask*> updateTasks;  // owner
	unsigned int updateIterator;
	float factoryPower;

	CCircuitDef* airpadDef;
	CCircuitDef* assistDef;
	std::map<CCircuitUnit*, std::set<CCircuitUnit*>> assists;  // nano 1:n factory
	std::vector<springai::AIFloat3> havens;  // position behind factory
	std::map<ICoreUnit::Id, IBuilderTask*> repairedUnits;

	// Rebuild beside orphan nanos (GetOrphanNanoSite)
	const std::vector<CCircuitUnit*>& GetOrphanNanos();
	std::vector<CCircuitUnit*> orphanNanos;
	int orphanFrame = -1;
	springai::AIFloat3 orphanSite = -RgtVector;
	unsigned orphanCount = 0;
	int orphanSiteFrame = -1;
	CCircuitDef* rebuildDef = nullptr;  // the last factory type lost with nanos about it
	int rebuildCount = 0;  // factories lost with nanos about them, not yet replaced
	int rebuildTryFrame = 0;

	CFactoryData* factoryData;
	struct SFactory {
		SFactory(CCircuitUnit* u, const std::set<CCircuitUnit*>& n, unsigned int w, CCircuitDef* b)
			: unit(u)
			, nanos(n)
			, weight(w)
			, builder(b)
		{}
		CCircuitUnit* unit;
		std::set<CCircuitUnit*> nanos;
		unsigned int weight;
		CCircuitDef* builder;
		// batch_curve: orders of batchDef still to queue, each the moment this factory is free again
		CCircuitDef* batchDef = nullptr;
		int batchLeft = 0;
		CRecruitTask::Priority batchPriority = CRecruitTask::Priority::NORMAL;
	};
	std::vector<SFactory> factories;  // facory 1:n nano
	// behaviour.json "batch_curve": [[income, batch size], ...] per unit type; a type missing here is ordered one at a time
	std::unordered_map<CCircuitDef::Id, std::vector<std::pair<float, float>>> batchCurves;
	std::set<CCircuitUnit*> validAir;

	struct SFactoryDef {
		using Tiers = std::map<unsigned, std::vector<float>>;

		SFactoryDef()
			: landDef(nullptr)
			, waterDef(nullptr)
			, isRequireEnergy(false)
			, nanoCount(0)
		{}
		CCircuitDef* GetRoleDef(CCircuitDef::RoleT role) const {
			return roleDefs[role];
		}

		std::vector<CCircuitDef*> roleDefs;  // cheapest role def
		std::vector<CCircuitDef*> buildDefs;
		Tiers airTiers;
		Tiers landTiers;
		Tiers waterTiers;
		CCircuitDef* landDef;
		CCircuitDef* waterDef;
		std::vector<float> incomes;
		bool isRequireEnergy;
		unsigned int nanoCount;
	};
	std::unordered_map<CCircuitDef::Id, SFactoryDef> factoryDefs;
	float bpRatio;  // mobile buildpower to metal income
	// Constructors' metal value (commanders excluded) to some other metal value, from a game frame on
	struct SBuilderRatio {
		float ratio = 0.f;  // 0 = off
		int frame = 0;
	};
	SBuilderRatio bpArmy;  // to the mobile army's metal value
	SBuilderRatio bpReclaim;  // to the reclaim a factory's constructor can safely reach
	unsigned int bpSpotsPer;  // economy.buildpower_spots.per_builder, 0 = off
	unsigned int bpSpotsMax;
	float reWeight;
	// BUILDERS log: constructors queued since the last line, by BuilderWhy; the last reclaim the rule saw
	int builderCounts[static_cast<int>(BuilderWhy::_SIZE_)] = {};
	int builderLogFrame = -1;
	mutable float lastReclaim = -1.f;
	void LogBuilders();
};

} // namespace circuit

#endif // SRC_CIRCUIT_MODULE_FACTORYMANAGER_H_
