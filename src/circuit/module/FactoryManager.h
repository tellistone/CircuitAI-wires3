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
	CRecruitTask* UpdateFirePower(CCircuitUnit* unit);
	// While paused for escalation (CBuilderManager::IsEscalationBusy): anti-air the response wants (RoleProbability),
	// one at a time, queued as RecruitType::AA, which the pause lets through
	CRecruitTask* UpdateEscalationAA(CCircuitUnit* unit);
	bool IsHighPriority(CAllyUnit* unit) const;
	// nano.hand_off: there may be work for nanos at unit (a new frame, a hit, a retreat arriving): the free ones in reach
	// look for a job now, not when their 3 s wait or the idle pass ends. isHit: a waiting nano looks at most every 1/4 s
	void AssistNear(CCircuitUnit* unit, bool isHit = false);
	// factory.json nano_guard: the factory a nano guards for a job on targetId, a frame of that factory in the nano's
	// reach; nullptr = a plain repair (nano_guard off, not a frame of ours, or the factory out of reach)
	CCircuitUnit* GetGuardFactory(CCircuitUnit* nano, ICoreUnit::Id targetId);
	// nano_guard: whether the nano's orders hold a guard on fac (nullptr = on any factory in its reach)
	bool IsGuarding(CCircuitUnit* nano, CCircuitUnit* fac = nullptr) const;
	// nano_guard: the nano guards fac (nullptr = the nearest factory in its reach). No new order if it already does: a new
	// order stops the engine's build at once, and the guard only takes up the next unit on a later slow update.
	// false = it doesn't guard (nano_guard off, or no factory in reach)
	bool GuardFactory(CCircuitUnit* nano, CCircuitUnit* fac = nullptr);

	// nano.repair_first: a nano's job, the one order for CreateAssistTask and the static repair/reclaim tasks' re-look.
	// By value per build-power second in Zero-K: a repair gives 1.5 (repairspeed = workertime / 0.666, no metal), a frame
	// 1, a repair of a unit hit in the last 10 s 0.375 (unit_repair_speed.lua: 4x slower). So: repair, frame, repair
	// under fire, but metal empty (a frame stalls) only a high-priority frame goes before a repair, and reclaim before
	// the other frames, as ever
	struct SAssistJob {
		enum class Kind: char {NONE, REPAIR, FRAME, RECLAIM} kind = Kind::NONE;
		CAllyUnit* target = nullptr;  // REPAIR, FRAME
		bool isSlow = false;  // REPAIR: under fire (IsRepairSlow)
	};
	SAssistJob PickAssistJob(CCircuitUnit* nano);
	// An idle nano's next job now, not after the idle pass's 20-frame guard. None: it stays idle for that pass, not on
	// a 3 s wait (a new frame ends that one too: AssistNear)
	bool AssistNext(CCircuitUnit* nano);
	IBuilderTask* EnqueueAssist(const SAssistJob& job, CCircuitUnit* nano);  // nullptr for NONE
	// Zero-K repairs a unit hit in the last 10 s at 1/4 speed. Only our own units' hits are seen: an ally's never is
	bool IsRepairSlow(CAllyUnit* unit) const;

	// Rebuild a lost factory: a factory of ours destroyed with caretakers in its reach and no other factory's leaves
	// them idle (orphans). Its spot is kept as a lost site while any of them stands idle in reach of it
	struct SLostSite {
		springai::AIFloat3 pos;
		int facing;
		CCircuitDef* def;
		int lostFrame;  // the last loss here
		int dueFrame;  // a replacement is owed here until this frame (HIGH, once safe); -1: none (paid, or given up)
		int banFrame;  // the rebuild here lost too within REBUILD_BACKOFF_SEC: no rebuild here before this frame
		int safeFrame;  // safe (no threat at pos) at each check since this frame; -1: not at the last check
		int rebuildFrame;  // the last rebuild queued here; -1: none
	};
	// Margin inside a caretaker's build distance for a site other than the lost spot: the factory's centre that close
	// gets the caretaker in EnableFactory (unit centres within its build distance, plus its radius)
	static constexpr float ORPHAN_MARGIN = SQUARE_SIZE * 2;
	// Idle caretakers (orphans) whose centre is within their build distance less margin of pos
	unsigned CountOrphanNanosAt(const springai::AIFloat3& pos, float margin = ORPHAN_MARGIN);
	// The lost site with the most orphans in reach, not banned; isReady: safe for REBUILD_SAFE_SEC; isOwed: a
	// replacement is owed there; facDef: can be built there (nullptr: any); unit: reaches it (nullptr: any)
	SLostSite* GetRebuildSite(bool isReady, bool isOwed, CCircuitDef* facDef = nullptr, CCircuitUnit* unit = nullptr);
	// A lost site owes a replacement: the economy's switch and floor wait for it
	bool IsRebuildOwed() const;
	// A factory job on site (CBFactoryTask::SetRebuild), which pays what the site owes. fallbackPos: where it goes if
	// the spot is unsafe when a constructor takes the job (invalid: the constructor's position)
	IBuilderTask* EnqueueRebuild(IBuilderTask::Priority priority, CCircuitDef* facDef, SLostSite& site,
								 const springai::AIFloat3& fallbackPos);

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

	// Rebuild a lost factory (SLostSite)
	void RecordLoss(CCircuitUnit* unit);  // a factory destroyed: its orphans, its spot
	void UpdateRebuild();  // each second: lost sites' safety, what's owed, the HIGH rebuild
	const std::vector<CCircuitUnit*>& GetOrphanNanos();  // per frame
	std::set<CCircuitUnit*> lostNanos;  // caretakers a factory's loss left idle (orphans while no factory adopts them)
	std::vector<CCircuitUnit*> orphanNanos;
	int orphanFrame = -1;
	bool isNanoGuard = false;  // factory.json nano_guard
	std::vector<SLostSite> lostSites;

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
	float bpSpotsPer;  // economy.buildpower_spots.per_builder at our map player density, 0 = off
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
