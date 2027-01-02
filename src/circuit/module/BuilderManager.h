/*
 * BuilderManager.h
 *
 *  Created on: Dec 1, 2014
 *      Author: rlcevg
 */

#ifndef SRC_CIRCUIT_MODULE_BUILDERMANAGER_H_
#define SRC_CIRCUIT_MODULE_BUILDERMANAGER_H_

#include "module/UnitModule.h"
#include "setup/SetupManager.h"
#include "task/builder/BuilderTask.h"
#include "terrain/TerrainData.h"
#include "unit/CircuitUnit.h"
#include "unit/ally/AllyTeam.h"

#include <array>
#include <functional>
#include <map>
#include <unordered_map>
#include <set>
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>

namespace springai {
	class AIFloat3;
}

namespace circuit {

class IGridLink;
class CArrivalMap;
class CMexBoard;
class CQueryCostMap;
class CRetreatTask;
class CBRepairTask;
class CBReclaimTask;
class CBRestoreTask;
class CCombatTask;
class CAttackTask;
class CEnemyInfo;
enum class CommEnd: char;  // task/fighter/AttackTask.h

struct SBuildChain;

class CBuilderManager: public IUnitModule {
public:
	friend class CBuilderScript;
	friend class CMexBoard;  // the cost maps and GetMexJobTest

	CBuilderManager(CCircuitAI* circuit);
	virtual ~CBuilderManager();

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

	CCircuitDef* GetTerraDef() const { return terraDef; }

	unsigned int GetWorkerCount() const { return workers.size(); }
	const std::set<CCircuitUnit*>& GetWorkers() const { return workers; }
	CMexBoard* GetMexBoard() const { return mexBoard; }
	// IBuilderTask::Reevaluate: the job a walking builder switches to, nullptr = it walks on. In the opening with the
	// mex board on, only for danger, a NOW job or a stall fix (MakeUrgentTask). Else by direction (IsJobForward), on
	// the walk left by its cost map (economy.builder_jobs): forward, a job of the same kind nearer than switch_forward x
	// the current one, or of another kind that rates under switch_other x it; back, the same kind nearer than switch x
	// and not within commit_sec of arrival, another kind only if NOW or a stall fix. Any job if the current one is cut
	// off. Never from a big frame (big_assist) to another job of its def
	IUnitTask* MakeSwitchTask(CCircuitUnit* unit, IBuilderTask* current);
	// economy.builder_jobs.big_assist: a static costing that much metal or more is never started twice at once, builders
	// help the one under way. For such a def: our job of this type, queued or under way; an allied AI's escalation
	// claim on the singu; or a frame of it, ours or an ally's within big_assist_ally of our base (any range with our
	// builders on it, or for a type with the big_assist_any attribute). Not one lost to the enemy (IsBigLost)
	bool IsBigUnderWay(CCircuitDef* cdef, IBuilderTask::BuildType type);
	// Not a Zero-K mobilebuilding: the terraunit is a terraform's placeholder at a nominal 100000 metal
	bool IsBigDef(const CCircuitDef* cdef) const {
		return (bigAssistCost > 0.f) && !cdef->IsMobile() && !cdef->IsMobileBuilding()
			&& (cdef->GetCostM() >= bigAssistCost);
	}
	// At work on a big static (big_assist): its job's frame or site within build range. The turret picker and escorts
	// leave it there
	bool IsAtBigWork(CCircuitUnit* unit) const;
	// A job at jobPos is no nearer our base than unit is now, give or take its build range
	bool IsJobForward(CCircuitUnit* unit, const springai::AIFloat3& jobPos) const;
	// economy.builder_jobs.chain: a builder whose job ends takes its next job in the same frame (AssignNext), not on
	// the idle pass, from a cost map started where it built (StartCostMap)
	bool IsJobChain() const { return isJobChain; }
	void StartCostMap(CCircuitUnit* unit);
	bool AssignNext(CCircuitUnit* unit);
	// A builder reached task's site: its update comes on the next frame (UpdateBuild), so the build starts then
	void OnArrival(IBuilderTask* task);
	// commander.json jobs of a commander def (looked up once), nullptr for other builders
	const CSetupManager::SCommInfo::SJobs* GetCommJobs(const CCircuitDef* cdef) const;
	// Constructors (commanders aside) lost within the last frames
	unsigned int GetBuilderLosses(int frames) const;
	// economy.opening.log: a builder's counts for its OPENING lines; nullptr when the log is off or over
	struct SOpeningStats {
		int idle = 0, walk = 0, build = 0, flee = 0;  // seconds
		int forward = 0, back = 0;  // switches to another job while walking: away from our base, or back toward it
		int moves = 0;  // walks the mex board ended (the spot failed its test for 3 s, or a commander left mex jobs)
		int mexes = 0, jumps = 0, escorts = 0;
		float escortWait = 0.f;  // seconds from the guard's pull to its arrival, summed over escorts
	};
	SOpeningStats* GetOpeningStats(const CCircuitUnit* unit);
	// economy.builder_jobs.travel of priority, in seconds: a job farther than this walk is taken only with nothing
	// nearer (max: no cap)
	float GetJobTravel(IBuilderTask::Priority priority) const {
		return jobRanks[std::min(static_cast<int>(priority), 3)].travelSec;
	}
	void AddBuildPower(CCircuitUnit* unit);
	void DelBuildPower(CCircuitUnit* unit);
	float GetBuildPower() const { return buildPower; }
	float GetWorkerCost() const { return workerCost; }  // metal value of mobile constructors, commanders excluded
	bool CanEnqueueTask(const unsigned mod = 8) const { return buildTasksCount < workers.size() * mod; }
	const std::set<IBuilderTask*>& GetTasks(IBuilderTask::BuildType type) const;
	// Every tower job not started yet (a static attacker): each queue's jobs and the chains waiting behind them, whatever
	// heads them (a porc chain's towers wait behind a tower, a big gun hub's behind its radar)
	void ForEachQueuedTower(const std::function<void (IBuilderTask*)>& fn) const;
	// The job of ours on our nanoframe unit: its build job, or a repair job of the frame; nullptr if none (abandoned)
	IBuilderTask* GetFrameJob(CCircuitUnit* unit) const;
	// In buildTasks: active, not a chained job waiting for its turn (IBuilderTask::GetNextTask)
	bool IsInQueue(const IBuilderTask* task) const;
	void ActivateTask(IBuilderTask* task);

	IBuilderTask* EnqueueTask(IBuilderTask::Priority priority,
							  CCircuitDef* buildDef,
							  const springai::AIFloat3& position,
							  IBuilderTask::BuildType type,
							  float cost,
							  float shake = SQUARE_SIZE * 32,  // Alter/randomize position by offset
							  bool isActive = true,  // Should task go to general queue or remain detached?
							  int timeout = ASSIGN_TIMEOUT);
	IBuilderTask* EnqueueTask(IBuilderTask::Priority priority,
							  CCircuitDef* buildDef,
							  const springai::AIFloat3& position,
							  IBuilderTask::BuildType type,
							  float shake = SQUARE_SIZE * 32,
							  bool isActive = true,
							  int timeout = ASSIGN_TIMEOUT);
	IBuilderTask* EnqueueFactory(IBuilderTask::Priority priority,
								 CCircuitDef* buildDef,
								 const springai::AIFloat3& position,
								 float shake = SQUARE_SIZE * 32,
								 bool isPlop = false,
								 bool isActive = true,
								 int timeout = ASSIGN_TIMEOUT);
	// A superweapon at site; a cannon (Big Bertha, the Disco Rave Party) on its best spot around it if one passes
	// (CSpotScorer::FindGunSpot), held on the blocking map from now and built right there
	IBuilderTask* EnqueueBigGun(IBuilderTask::Priority priority, CCircuitDef* buildDef, const springai::AIFloat3& site);
	IBuilderTask* EnqueuePylon(IBuilderTask::Priority priority,
							   CCircuitDef* buildDef,
							   const springai::AIFloat3& position,
							   IGridLink* link,
							   float cost,
							   bool isActive = true,
							   int timeout = ASSIGN_TIMEOUT);
	IBuilderTask* EnqueueRepair(IBuilderTask::Priority priority,
								CCircuitUnit* target,
								int timeout = ASSIGN_TIMEOUT);
	bool IsUnsafePrioRepair(const IBuilderTask* task, CCircuitUnit* unit, const springai::AIFloat3& pos) const;
	bool IsRepairAssigned(ICoreUnit::Id unitId) const;
	float GetPrioRepairLeash() const { return prioRepairLeash; }
	void OnPrioRepairLeash(ICoreUnit::Id unitId, int cooldown = -1);  // -1 = repair_leash cooldown
	bool IsRepairHitBuilder() const { return isRepairHitBuilder; }
	int GetRepairHitCooldown() const { return repairHitCooldown; }  // target drove off mid-repair: hold off new priority jobs
	// Mobile, not retreating repair target out of builder's reach (builder at pos) and moving away from it
	// faster than repair_flee share of its own max speed
	bool IsRepairTargetFleeing(const IBuilderTask* task, CCircuitUnit* builder, const springai::AIFloat3& pos,
							   const springai::AIFloat3* targetVel = nullptr) const;  // targetVel: already read by caller
	// Builder closing in on a moving repair target: checkpoint of its gap beyond build range
	struct SChaseCheck {
		ICoreUnit::Id targetId = -1;
		float gap = 0.f;
		int frame = -1;
		void Reset() { targetId = -1; frame = -1; }
	};
	// gap <= 0 = in reach. True once the gap has not shrunk by repair_chase[1] for repair_chase[0] sec
	bool IsChaseStalled(SChaseCheck& chase, ICoreUnit::Id targetId, float gap, int frame) const;
	// Engine's own repair (picked while patrolling) of a mobile unit that the builder doesn't close in on
	bool IsEngineChaseStalled(CCircuitUnit* unit, SChaseCheck& chase) const;
	int GetPrioRepairCooldown() const { return prioRepairCooldown; }
	void OnRetreatEnd(CCircuitUnit* unit);  // unit left retreat: drop its leftover retreat (HIGH) repair job

	struct SEscort {
		float minPower;  // min attack power of a group to get escort builder, 0 = disabled
		float share;  // max share of workers on escort duty
		float behind;  // distance behind group leader (towards base)
		float follow;  // distance from escort point at which builder catches up along threat-aware path
		float range;  // max distance from a builder to the group when assigning
		bool isComm;  // allow commander to escort
		int maxPriority;  // highest priority of a job a builder can be taken off (NOW never)
	};
	const SEscort& GetEscortCfg() const { return escort; }

	// Restore terraformed ground (economy.json "restore"), every 2 s: a cell whose height is off the map's start by
	// <depth> or more on <share> of its samples gets a CBRestoreTask at <priority>, nearest builder first, while a
	// builder is within <range> and the cell is safe: no known enemy on it or next to it, and no threat on it unless
	// our army covers it (IsRestoreSafe). A job whose cell turns unsafe (an enemy staying near for <grace> s, or
	// uncovered threat), whose builder's path there crosses uncovered threat, or whose builder is hit, is dropped and
	// its builders stop. A started job keeps going at half the cover.
	// Any drop of a job a builder took (also a builder hit or killed) backs its cell off (cooldown, doubling).
	// Cells with an allied building are skipped (levelled pads); an ally's terraform gives its cell up.
	// Every <log> s while anything is dug, a line counts why dug cells have no job and how jobs ended
	struct SRestore {
		static constexpr int CELL = 16;  // cell side in heightmap squares (128 elmos): one terraform segment each
		static constexpr int INTERVAL = FRAMES_PER_SEC * 2;  // UpdateRestore
		// Why a dug cell has no job (the first rule that stopped it), and why a job a builder took was dropped
		enum Skip: int {SKIP_HELD, SKIP_TRIES, SKIP_BUILDING, SKIP_ENEMY, SKIP_THREAT, SKIP_STALL, SKIP_FAR, SKIP_CAP,
			SKIP_COUNT};
		enum Drop: int {DROP_ENEMY, DROP_THREAT, DROP_PATH, DROP_HIT, DROP_OTHER, DROP_COUNT};  // other: killed,
		// switched to a nearer job, unreachable
		struct SCell {
			CBRestoreTask* task = nullptr;
			int until = -1;  // frame the cell is held off until
			int tries = 0;  // jobs done while it stays dug; reset once it is back and not held
			int backoff = 0;  // last hold after a drop, frames (0 = none since the last finished job)
			int enemyFrame = -1;  // frame a known enemy was seen on or next to it
			int enemySince = -1;  // first frame of that run of sightings (one per update)
			int buildingFrame = -1;  // frame an allied building was seen on it
			bool isDug = false;
		};
		float range = 0.f;  // builder to cell, 0 = off
		float depth;
		float share;
		int maxTasks;
		int maxBuilders;  // per job
		int maxTries;
		int cooldown;  // frames
		IBuilderTask::Priority priority;  // of the jobs (and ZK's build priority they send)
		float cover;  // our armed power within coverRadius over the threat that makes it acceptable, 0 = any blocks
		float coverRadius;
		int grace;  // frames a known enemy may stay near a working job before it's dropped
		int logInterval;  // frames, 0 = no log
		int logFrame = 0;
		int done = 0;  // since the last log line
		int drops[DROP_COUNT] = {};
		int cellsX = 0;
		int cellsZ = 0;
		std::vector<SCell> grid;  // cellsX * cellsZ
		int dugCount = 0;  // dug cells at the last scan
		const SAreaData* scanned = nullptr;  // heightmap of the last scan (TerrainData swaps it on change)
		int nextTag = 1 << 20;  // ZK terraform tags: a float, below 2^24
		int CellOf(const springai::AIFloat3& pos) const;
		springai::AIFloat3 CellPos(int cell, float offset) const;  // offset 0 = min corner, 0.5 = centre, 1 = max
	};
	const SRestore& GetRestore() const { return restore; }
	int NextRestoreTag() { return restore.nextTag++; }
	void OnRestoreEnd(CBRestoreTask* task, bool done);
	// No threat at pos (the unit's own layer, or surface threat for nullptr), or our armed units and static defences
	// within restore.coverRadius have at least restore.cover x that threat (half that to keep a started job: isKeep)
	bool IsRestoreSafe(CCircuitUnit* unit, const springai::AIFloat3& pos, bool isKeep = false);

	// Mex rebuild (economy.json "mex_rebuild"), every second: a finished mex we lost gets its job again once its spot
	// has had no surface threat for <safe_sec> (x1, x2, x4 for its 1st to 3rd loss, then x1 again), and the nearest
	// constructor that walks there within <pull_sec> (the commander aside; idle or on a job below HIGH; not one pulled
	// there before) is taken off its job for it. The mex board leaves these spots to it
	bool IsRebuildSpot(int spot) const;
private:
	void UpdateRebuilds();
	// builder_jobs.stall_release_sec: while metal stalls (an energy stall too or not), build power isn't what holds jobs
	// back, so every stall_release_sec the spending job with the most builders gives one up until each has one, and a
	// builder joins a stall fix only with nobody on it (IsStallSpend's isOneEach). Not in an energy stall alone: metal
	// is there, so more builders on the energy that fixes it do finish it sooner
	bool IsStallOneEach();
	void UpdateStallRelease();
	int stallReleaseFrames = 0;  // 0 = off
	float stallMexStore = 0.f;  // builder_jobs.stall_mex_store: 0 = off (IsMexInEnergyStall)
	struct SRebuild {
		int spot;
		int safeFrame;  // no threat on it since this frame; -1: threat now
		int safeFrames;  // safe_sec, doubled for each earlier loss there (REBUILD_DOUBLINGS at most, then from x1)
		std::vector<ICoreUnit::Id> pulledIds;  // each is pulled to it once: another job may take it back
	};
	std::vector<SRebuild> rebuilds;
	std::unordered_map<int, int> rebuildLosses;  // spot -> our finished mexes lost there
	static constexpr int REBUILD_DOUBLINGS = 2;  // safe_sec x 4 at most, then the losses there are forgotten
	int rebuildSafeFrames = FRAMES_PER_SEC * 3;
	float rebuildPullSec = 0.f;  // 0 = off
	void UpdateRestore();
	void ScanRestore();
	SRestore restore;
public:

	// Escalation mode (MilitaryManager::IsEscalation), every escalation.interval: an allied superweapon
	// (escalation.super) or singu being built gets our builders at NOW (our own job on it raised, an ally's frame
	// assisted); with none of a kind being built, and no job of ours for one, we start one at NOW after a random
	// escalation.delay. Off: the jobs raised drop back to NORMAL
	void UpdateEscalation(bool isOn);
	// Escalation has live superweapon work: a frame that progressed in the last escalation.stale s or has our builders,
	// a job of ours not placed yet (with builders, or younger than escalation.stale), or an ally's claim. Factories pause
	// only then: not for a start timer, a stuck frame (ZK frames don't decay), nor for singus alone
	bool IsEscalationBusy() const { return isEscalationBusy; }
	bool IsEscalationTask(const IBuilderTask* task) const {
		return escalationTasks.find(const_cast<IBuilderTask*>(task)) != escalationTasks.end();
	}
private:
	void PromoteEscalation(IBuilderTask* task);
	IBuilderTask* AssistEscalationFrame(CAllyUnit* frame);
	// A frame's repair job (ours or an ally's frame), made at priority if there's none, raised to it if lower
	IBuilderTask* GetFrameRepair(CAllyUnit* frame, IBuilderTask::Priority priority);
	IBuilderTask* StartEscalation(int kind);
	// Our build power on escalation jobs (singu jobs only with isSingu) is at its share of all of it, unit's added:
	// escalation.builder_share (all of it while metal is near full), and singu_share of builder_share for singus
	bool IsEscalationFull(CCircuitUnit* unit, bool isSingu) const;
	bool IsEscalationSingu(const IBuilderTask* task) const;
	static constexpr int ESC_CLAIM_FRAMES = FRAMES_PER_SEC * 30;  // ally-team claim, refreshed every update
	static constexpr int ESC_STUCK_STALES = 3;  // a frame without progress this many escalation.stale stops blocking a start
	std::set<IBuilderTask*> escalationTasks;  // raised to NOW by escalation mode
	// Per kind (0 superweapon, 1 singu): when we start our own (-1 = no timer); kept through a short off spell
	struct SEscProject {
		int startFrame = -1;
		bool isLogged = false;  // "nothing to start" logged since the timer ran out
		bool isFrontStale = false;  // the last front job went stale: the next one is placed as the rest
		int staleCount = 0;  // jobs dropped stale in a row: the next start waits 2^count x as long (up to 2 min)
	};
	std::array<SEscProject, ESC_KINDS> escProjects;
	// Own unplaced escalation jobs without builders: since when. Until escalation.stale they are live (claim,
	// factory pause); past it one escalation started is dropped, one of the normal paths only blocks a new start
	std::map<IBuilderTask*, int> escIdleSince;
	// Escalation frames (unit id): build progress, and when it last went up. Kept through an off spell
	struct SEscFrame {
		float progress;
		int riseFrame;
	};
	std::map<int, SEscFrame> escFrames;
	// Jobs escalation started itself (the only ones a stale wait drops; kept through an off spell)
	std::set<IBuilderTask*> escStarted;
	bool isEscalationBusy = false;
public:
	// Free to pull to an urgent job: idle, or on a builder job that isn't urgent itself
	static bool IsPullable(const IUnitTask* task);
private:
	void PullRepairer(IBuilderTask* task, CCircuitUnit* target);
	bool IsPrioRepairFull(const CCircuitUnit* unit) const;
public:
	IBuilderTask* EnqueueReclaim(IBuilderTask::Priority priority,
								 const springai::AIFloat3& position,
								 float cost,
								 int timeout,
								 float radius = .0f,
								 bool isMetal = true);
	IBuilderTask* EnqueueReclaim(IBuilderTask::Priority priority,
								 CCircuitUnit* target,
								 int timeout = ASSIGN_TIMEOUT);
	IBuilderTask* EnqueuePatrol(IBuilderTask::Priority priority,
								const springai::AIFloat3& position,
								float cost,
								int timeout);
	IBuilderTask* EnqueueTerraform(IBuilderTask::Priority priority,
								   CCircuitUnit* target,
								   const springai::AIFloat3& position = -RgtVector,
								   float cost = 1.0f,
								   bool isActive = true,
								   int timeout = ASSIGN_TIMEOUT);
	IBuilderTask* EnqueueStand(IBuilderTask::Priority priority,
							   const springai::AIFloat3& spot,
							   int timeout = ASSIGN_TIMEOUT);
	IUnitTask* EnqueueWait(int timeout);
	CRetreatTask* EnqueueRetreat();
	CCombatTask* EnqueueCombat(float powerMod);

private:
	IBuilderTask* AddTask(IBuilderTask::Priority priority,
						  CCircuitDef* buildDef,
						  const springai::AIFloat3& position,
						  IBuilderTask::BuildType type,
						  float cost,
						  float shake,
						  bool isActive,
						  int timeout);
	void DequeueTask(IUnitTask* task, bool done = false);

public:
	bool IsBuilderInArea(CCircuitDef* buildDef, const springai::AIFloat3& position) const;  // Check if build-area has proper builder

	virtual IUnitTask* MakeTask(CCircuitUnit* unit) override;
	virtual void AbortTask(IUnitTask* task) override;
	// CCircuitAI::UnregisterTeamUnit: abort every queued job still aimed at a unit that is going away
	void DropTargetJobs(CCircuitUnit* unit);
	virtual void DoneTask(IUnitTask* task) override;
	virtual void FallbackTask(CCircuitUnit* unit) override;

	SBuildChain* GetBuildChain(IBuilderTask::BuildType buildType, CCircuitDef* cdef);
	void NoteRadarJob(const IBuilderTask* task, bool isStart);  // choke.radar: the radar planner's pending jobs

	bool IsReclaimed(CAllyUnit* unit) const { return reclaimedUnits.find(unit) != reclaimedUnits.end(); }

	/*
	 * turret.after_flee, turret.near_enemy: a light turret for a constructor in the field (CTurretPicker)
	 */
	// A turret job at pos for unit: IsCommJobSafe by its flee state (always, with its flee off); task: the job, so an
	// armed one is measured as a fight-back job (as the pick does)
	bool IsTurretJobSafe(CCircuitUnit* unit, const springai::AIFloat3& pos, const IBuilderTask* task = nullptr);
	// It has a flee state (a ground builder with its flee on: commander.json hide, retreat.builder_flee)
	bool IsFleeOn(CCircuitUnit* unit) const { return comms.find(unit) != comms.end(); }
	// choke_overlay turret: our nearest constructor that is free (UpdateTurrets' tests) orders one at pos, def or the
	// picker's choice (nullptr); what happened, for the chat
	std::string OrderTurretAt(const springai::AIFloat3& pos, CCircuitDef* def);
	// turret.creep (CCreepPlanner): lane's step, a turret within radius of centre queued at HIGH for any builder
	// looking for work (MakeBuilderTask); the spot is searched for unit. Metal not stalling, a def unit can build
	// there, the account holding GetCreepCost. The turret.light defs, and each turret.tiers entry whose dearest def
	// the account's spare covers (past a waiting ask; whatever our mex share); isAtLine (on the target, or pulled back
	// by enemy range): the tiers our mex share unlocked too, waited for. The picker tries the heaviest first.
	// 1: queued, 0: wait (stall or budget), -1: no spot (the step failed), -2: no def
	int OrderCreepTurret(CCircuitUnit* unit, const springai::AIFloat3& centre, float radius, bool isAtLine, int lane);
	// Our ground-hitting defence job nearest centre within radius, queued or being built, raised to priority if
	// lower (a nanoframe of ours with no job gets a repair job); false if none
	bool PromoteTurretJob(const springai::AIFloat3& centre, float radius, IBuilderTask::Priority priority);
	// What the turret account must hold for a creep order from defs: turret.creep_budget x the dearest; < 0 if none
	float GetCreepCost(const std::vector<CCircuitDef*>& defs) const;
	// Not player-led, retreating, morphing, on a defence job, on a HIGH or NOW one, or at work on a big static
	bool IsTurretFree(CCircuitUnit* unit) const;
	// A static defence of ours or an ally's (a nanoframe or a queued job of ours too) within radius of centre, of a
	// kind canHit accepts; outPos its position
	bool HasTurretDefence(const springai::AIFloat3& centre, float radius,
			const std::function<bool (const CCircuitDef*)>& canHit, springai::AIFloat3& outPos) const {
		return FindTurretDefence(centre, radius, canHit, outPos) != DefenceFound::NONE;
	}
	// The same, telling what it found, the best of: a finished one, ours being built or queued, an ally's nanoframe
	enum class DefenceFound: char {NONE, ALLY_PENDING, OURS_PENDING, FINISHED};
	DefenceFound FindTurretDefence(const springai::AIFloat3& centre, float radius,
			const std::function<bool (const CCircuitDef*)>& canHit, springai::AIFloat3& outPos) const;
	bool IsCommHiding() const { return isCommHide || isCommHideAir; }  // hide mode: the creep leaves the commander be
	// commander.json jobs: a commander past jobs.time, with more than 2 builders (hide mode's guard), takes no new job
	// of a jobs.skip kind. false for any other builder
	bool IsCommKindOff(const CCircuitUnit* unit, IBuilderTask::BuildType type) const;
	// IsCommKindOff for the job's kind, except a stall fix (CEconomyManager::IsStallFix, latched) and a geothermal
	bool IsCommJobOff(const CCircuitUnit* unit, const IBuilderTask* task) const;
private:
	// Once a second: a constructor whose flee ended clear or covered (centred where the flee started), then each
	// mobile ground constructor by the first field trigger that holds for it: near enemy, short choke, enemy line,
	// artillery (doc/chokepoints.md, G). Gates in order: the caller's switch (after a flee: and
	// turret.after_flee_since passed); the constructor is free; its cooldown (turret.cooldown); metal not stalling;
	// the trigger; then TryTurret
	void UpdateTurrets();
	// turret.heavy, from UpdateTurrets: every heavy_interval s from heavy_since on, with heavy_energy of average energy
	// income, while no heavy job of the ally team is queued or being built (a claim, a live heavy frame), the live
	// defensible choke of our current line with the biggest shortfall (CFrontline) gets a heavy def once that shortfall
	// covers heavy_short x the weakest one's threat, in grid reach: the picker's best spot about its gap, given to our
	// nearest free mobile ground constructor that reaches it, at HIGH. Each def needs heavy_budget x its own cost in the
	// account; the full cost is charged
	void UpdateHeavyTurret(bool& isOrdered);
	// turret.arty or turret.silo (kind; its keys: silo_ for arty_), from UpdateTurrets: every arty_interval s from
	// arty_since on, with arty_energy of average energy income, while no job of the kind of the ally team is queued or
	// being built (a claim, a live frame), a sweep
	// searches every choke of our current line about its gap, one a tick (dry runs), for its nearest free mobile ground
	// constructor that reaches it; the spot whose E alone reaches arty_min_value x the cost, of the most preferred def
	// and then the best value, gets the job at HIGH the tick after. Only then is the account asked: each def needs
	// arty_budget x its own cost; the full cost is charged
	void UpdateSweep(CAllyTeam::BigKind kind, bool& isOrdered);
	static const char* GetBigName(CAllyTeam::BigKind kind);  // "heavy", "arty", "silo": the log's and the config's
	// turret.heavy, turret.arty, turret.silo: true while a job or live frame of the kind, or a claim on one, holds the
	// next (a job of ours has its claim refreshed and its helpers topped up)
	bool HoldBigTurret(CAllyTeam::BigKind kind);
	// The kind's claim for the ally team, and its helpers
	void ClaimBigTurret(CAllyTeam::BigKind kind, IBuilderTask* task);
	// Our nearest free mobile ground constructor to centre that reaches it, may build defence (commander.json jobs)
	// and builds one of defs; nullptr: none
	CCircuitUnit* FindBigBuilder(const springai::AIFloat3& centre, const std::vector<CCircuitDef*>& defs);
	// turret.heavy_helpers, arty_helpers, silo_helpers: the nearest free mobile ground constructors within
	// heavy_helper_reach join task until it has that many besides its first builder
	void HelpBigTurret(IBuilderTask* task, int helpers, const char* caller);
	// A light def unit can build at centre (canHit: that can hit what it fled from); helping a turret of ours being
	// built, or a picker job, within turret.radius instead (in the field, not isAfterFlee: of the constructor too);
	// after a flee, no other defence that hits it within turret.defended_radius; the choke analysis (asked for now,
	// waited for while an after-flee ask lasts); the budget; one order a second. true: done (ordered, helped, or
	// nothing to have), false: try again next second. budgetMod: x the balance the budget asks for (the charge is
	// the full cost). isAlly: STurretOrder::isAlly. outRefusal NOTHING: no def for it there, or its order found no spot; LEFT, with
	// isKeptOnly: it left the job at once for a nearer one, and the job was dropped, so another may be asked
	enum class TurretRefusal: char {NONE, NOTHING, LEFT};
	bool TryTurret(CCircuitUnit* unit, const springai::AIFloat3& centre,
			const std::function<bool (const CCircuitDef*)>& canHit, bool isAfterFlee, const char* caller,
			bool& isOrdered, float budgetMod = 1.f, bool isAlly = true, TurretRefusal* outRefusal = nullptr,
			bool isKeptOnly = false);
	// The light defs and the tiers isTierOpen passes, given a tier's defs and whether our mex share unlocked it
	// (nullptr: the unlocked ones)
	std::vector<CCircuitDef*> GetTurretDefs(CCircuitUnit* unit, const springai::AIFloat3& centre,
			const std::function<bool (const CCircuitDef*)>& canHit,
			const std::function<bool (const std::vector<CCircuitDef*>&, bool)>& isTierOpen = nullptr) const;
	bool AssistTurret(CCircuitUnit* unit, const springai::AIFloat3& centre,
			const std::function<bool (const CCircuitDef*)>& canHit, bool isHelpNear, const char* caller);
	// Asks for a turret and starts the cooldown, whatever the result. isAlly: STurretOrder::isAlly. chargeMod: the
	// share of its cost the turret account is charged (turret.enemy_line_budget on the enemy line)
	IBuilderTask* OrderTurret(CCircuitUnit* unit, const springai::AIFloat3& centre,
			const std::vector<CCircuitDef*>& defs, const char* caller, bool isAlly = true, float chargeMod = 1.f);
	// Can hit what a flee is from: a flier with anti-air, in deep water with anti-water, else with anti-land
	static bool IsHitFor(const CCircuitDef* def, bool isAir, bool isWater);
	int turretChokeFrame = -1;  // the first order's frame while the choke analysis isn't ready
	int heavyFrame = -1;  // turret.heavy: the next search
	static constexpr int BIG_KINDS = static_cast<int>(CAllyTeam::BigKind::_SIZE_);
	struct SSweep {  // turret.arty, turret.silo: our line's chokes, searched one a tick, and the best spot so far
		std::vector<int> chokeIds;
		size_t next = 0;
		int searched = 0;
		int skipped = 0;  // no known enemy buildings within reach enough for a search (CTurretPicker::CanSweepBeWorth)
		int bestChoke = -1;
		springai::AIFloat3 bestCentre = -RgtVector;
		size_t bestRank = 0;  // its def's place in the list
		float bestValue = -1.f;
	};
	// By CAllyTeam::BigKind (HEAVY's unused): the sweep going on, and the frame the next one may start
	std::array<SSweep, BIG_KINDS> sweeps;
	std::array<int, BIG_KINDS> sweepFrames = {};
	// turret.heavy, turret.arty, turret.silo (by CAllyTeam::BigKind): allied frames being built, by unit id: when
	// progress last rose
	std::array<std::map<int, SEscFrame>, BIG_KINDS> bigFrames;
	static constexpr int BIG_STALE_SEC = 60;  // a frame whose progress hasn't risen this long no longer holds the next
	std::map<ICoreUnit::Id, int> turretCooldowns;  // unit id -> frame it may order again
	// (choke id, unit id; -1: any) -> frame an enemy line choke weighs its turret.choke_shield, and goes first with
	// turret.enemy_line_first, again after an order there
	std::map<std::pair<int, int>, int> linePauses;
public:

	/*
	 * Commander flee (always on) and hide (commander.json "hide")
	 */
	// DefaultMakeTask sends this armed builder to fight at home (IBuilderTask::Reevaluate re-plans on the same test)
	bool IsHomeFight(CCircuitUnit* unit);
	// quota.raid_defence: a commander the plan has called to a site (CRaidDefence::IsCalled; Reevaluate re-plans on it)
	bool IsSiegeCall(CCircuitUnit* unit) const;
	// The factory's turret job (CRaidDefence's fortification; one within that turret's range of it), nullptr: none
	IBuilderTask* FindSiegeDefence(CCircuitUnit* factory) const;
	// The turret it builds at pos: the first one porcupine.land/water lists (its build order) that hits ground
	CCircuitDef* GetSiegeDefenceDef(const springai::AIFloat3& pos) const;
	// That turret at factory's edge toward sidePos, on the nearest open site from there that covers all of the factory,
	// threat or not (the caller checks there's none yet: one at a time); nullptr: no such site. NOW for any builder to
	// take or help, past its flee zones (IsCommJobSafe)
	IBuilderTask* MakeSiegeDefence(CCircuitUnit* factory, CCircuitDef* buildDef, const springai::AIFloat3& sidePos);
	static bool IsSiegeJob(const IUnitTask* task);  // MakeSiegeDefence's
	// On that job and within siege_zero_dist of its site: no flee from danger (a health retreat still)
	bool IsAtSiegeJob(CCircuitUnit* unit) const;
	// Constructors (not the commander) that get there in time, nearest first, off any job but an urgent one, part-built
	// ones too, till the job builds in strongpoint_build_sec; past the usual cap on one job's build power
	void PullSiegeBuilders(IBuilderTask* task, const std::function<bool (CCircuitUnit*)>& isInTime);
	// An uncovered danger (recently seen ones included) within the wide (stop-fleeing) line: no morph now
	bool IsCommInDanger(CCircuitUnit* unit);
	/*
	 * Commander protect (quota.protect, CProtect): the commander's view of its dangers, and where it may flee to
	 */
	struct SCommView {
		float own = 0.f;  // its cover power (power x sqrt(health %))
		float danger = 0.f;  // seen dangers (gunships and moving blips included) within the radius, summed
		float airDanger = 0.f;  // the gunships' part of it
		springai::AIFloat3 dangerPos = -RgtVector;  // the nearest of them; invalid: none
		float dangerRange = 0.f;  // its weapon range
		bool isCornered = false;  // IsCommCornered
	};
	// false: no flee state for it (a flying builder, or its flee is off)
	bool GetCommView(CCircuitUnit* unit, float radius, SCommView& out);
	// It can move to pos, and pos is outside every seen flee zone (its stop-fleeing line, as a flee goal)
	bool IsCommFleeSpot(CCircuitUnit* unit, const springai::AIFloat3& pos);

	/*
	 * Commander attack (commander.json "attack"): near an enemy it clearly beats, our commander leaves its job, fights
	 * it as an attack group (CMilitaryManager::EnqueueCommAttack) and goes back to its jobs. The flee and the protect's
	 * meeting point win against anything stronger than it and its cover, but for a duel it is winning
	 */
	// The one filter the trigger (TryCommAttack) and the task's FindTarget share: in radius and leash, an enabled kind,
	// hittable and reachable, not banned, under no other enemy's area shield; a mobile raid target standing still or in
	// reach; walk + time to kill within the budget; an enemy commander: the duel at ratio_comm (IsCommDuelWon); cover
	// over threat x ratio on the straight walk to the firing spot. isKeep: the current target, at 1.0x, a 1.25x radius
	// and the time left. The attack task has no threat cap: this and IsCommRouteOk are its safety
	bool IsCommTargetOk(CCircuitUnit* comm, CEnemyInfo* enemy, bool isKeep);
	// As IsCommTargetOk's walk, on the route the task found (from its leader); isKeep: a target it took a route to
	bool IsCommRouteOk(CCircuitUnit* comm, CEnemyInfo* enemy, const F3Vec& path, bool isKeep);
	// Once per task update: the end by the commander's limits (leash, time, hide, morph, disarm), else NONE; keeps the
	// duel state (duelId) and notes a kill
	CommEnd GetCommAttackEnd(CCircuitUnit* comm, const CAttackTask* task);
	// The commander left its attack (CAttackTask::HandCommBack): but after a kill, a cooldown (doubling with each such
	// end in a row) and a ban on its last target; the end line
	void OnCommAttackEnd(CCircuitUnit* comm, const CAttackTask* task, CommEnd reason);
	// 20 s; after leash or time (isLong): 60 s
	void BanCommTarget(CCircuitUnit* comm, ICoreUnit::Id id, bool isLong);
	// quota.set_piece (CSetPiece): a commander may join a set piece, through the commander attack's gates
	// (IsCommAttackFree) without its target test. One quota.raid_defence has called: only for a rush (isRush), off its
	// urgent job
	bool IsSetPieceFree(CCircuitUnit* unit, bool isRush);
	// ... and joins it in a commander attack of its own with no target yet, which the set piece then holds (its filter,
	// comm_reach and its end instead of IsCommTargetOk, the leash and max_sec); nullptr: a gate failed
	CAttackTask* StartSetPieceAttack(CCircuitUnit* unit, bool isRush);
	// quota.cluster: the commander joins a cluster attack (CClusterAttackTask) as its commander, through the same gates
	// as a set piece's (IsSetPieceFree, not urgent jobs). It leaves as from any commander attack (HandCommBack,
	// OnCommAttackEnd: its cooldown and target bans). false: a gate is shut, it stays on its job
	bool JoinClusterAttack(CCircuitUnit* unit, CAttackTask* task);
	// Its attack's duel is still won at 1.0x where it stands (isAlpha: their D-gun taken as ready): neither the flee
	// nor the health retreat (with isAlpha) takes it out; both commanders walk at about the same speed
	bool IsCommDuelHeld(CCircuitUnit* unit, bool isAlpha);

	// A builder's damage rule (IBuilderTask::OnUnitDamaged, the commander attack): at or below its retreat health, or
	// disarmed, true (it retreats); else a repair request for a heavy or priority-repair unit under 90%
	bool IsWorkerRetreat(CCircuitUnit* unit);
	// Its jump for jobs: the "jump" attribute, or a commander with commander.json jobs.jump (CanJumpTo)
	void SetWorkerJump(CCircuitUnit* unit) const;

private:
	IUnitTask* DefaultMakeTask(CCircuitUnit* unit);
	// How a job ranks for a builder: travel cost x invWeight, lowest wins; beyond travelSec only as a fallback
	struct SJobRank {
		float invWeight;  // 1 / economy.builder_jobs.weight of the priority
		float travelSec;  // economy.builder_jobs.travel of the priority; max = no cap
	};
	// By the job's priority, except mex drops to NORMAL while energy is worse off than metal (IsEnergyStalling).
	// Not on the energy latch alone: then metal is as short, and a mex still helps. In the opening (economy.
	// builder_jobs.opening) a HIGH mex weighs mex_weight, and reclaim of less than reclaim_metal ranks as NORMAL
	// nearPos: builder_jobs.near_mex is on for a builder there (IsNearMexOn): a mex job within nearMexRange ranks
	// nearMexRank. isOpeningComm (IsOpeningComm): an energy job ranks as if opening.comm_energy times farther.
	// builder_jobs.big_energy: a big (IsBigDef) energy job while energy is short ranks as HIGH and that many times nearer
	SJobRank GetJobRank(const IBuilderTask* task, bool isEnergyStalling, const springai::AIFloat3* nearPos = nullptr,
			bool isOpeningComm = false) const;
	bool IsMexEnergyLow() const;  // the isEnergyStalling for GetJobRank: opening.energy_ratio in the opening
	bool IsOpeningComm(const CCircuitUnit* unit) const;
	bool IsMexInEnergyStall() const;  // builder_jobs.stall_mex_store
	IBuilderTask* MakeCommTask(CCircuitUnit* unit, const CQueryCostMap* query, float sqMaxBaseRange);
	// quota.arrival_map.comm_jobs: the arrival map for ranking a commander's jobs; nullptr: off, or no commander
	const CArrivalMap* GetCommJobMap(CCircuitUnit* unit) const;
	// x a job's rank: its walk counts as up to that share longer, by how far a matching enemy gets there first
	// (GetLateness). A tie-break, no job is left out for it. Not for an urgent job
	float GetCommLateMod(const CArrivalMap* map, CCircuitUnit* unit, const springai::AIFloat3& pos) const;

	struct SCommDanger {
		springai::AIFloat3 pos;
		float range;  // its ground/water weapon range, 0 for a blip
		float threat;
		bool isAir;  // a gunship
		bool isSeen;  // in radar or LOS now; else gone from both within COMM_DANGER_MEMORY (jobs and morph only)
		bool isStatic;  // an armed enemy building we know of (jobs only: IsCommJobSafe)
		ICoreUnit::Id id;  // commander attack: the enemy, an enemy commander (the duel), its damage a second
		bool isComm;
		float dps;
	};
	// An enemy area shield we know of (UpdateCommDangers): the commander attack leaves targets under it alone
	struct SCommShield {
		ICoreUnit::Id id;
		springai::AIFloat3 pos;
		float sqRadius;
	};
	// A spot a builder other than a commander fled from: every such builder's jobs keep off it until endFrame
	struct SFleeScar {
		springai::AIFloat3 pos;
		float range;  // the danger's weapon range
		float threat;  // what reached the builder as it fled
		int endFrame;
	};
	// Dangers in reach of a spot and their summed threat
	struct SCommZone {
		int count = 0;
		float threat = 0.f;
		void Add(float t) { ++count; threat += t; }
	};
	// Flee settings: a commander's from commander.json hide, other builders' from retreat.builder_flee and their own
	// builder_flee_margin
	struct SFleeCfg {
		float margin = -1.f;  // flee_margin: a flee starts at a danger's range + this; < 0 = off
		float allyThreat = 0.f;  // flee_ally_threat
		float allyRadius = 500.f;  // flee_ally_radius
	};
	// A ground builder with the flee on: its flee settings, and its view of the dangers (GetCommState)
	struct SCommState {
		const CSetupManager::SCommInfo::SHide* hide = nullptr;  // commanders only: hide mode and morph
		ICoreUnit::Id id = -1;
		SFleeCfg cfg;
		float wideMargin = 0.f;  // margin + max(25%, 50): where a flee stops
		int frame = -1;  // read at; reused for COMM_STATE_FRAMES
		SCommZone nearZone;  // seen dangers whose flee zone (range + flee_margin) reaches it
		SCommZone wideZone;  // seen dangers within range + wideMargin
		SCommZone allZone;  // as wideZone, recently seen ones included
		SCommZone attackZone;  // as wideZone, enemy commanders left out (TryCommAttack: the duel test judges them)
		// Nearest seen danger within the wide line, kept from the last refresh that saw one: a flee whose goal turns
		// unsafe while the danger near it has gone from sight still picks a new spot away from where it was. Also
		// what a cornered builder's defence must hit
		springai::AIFloat3 dangerPos;
		float dangerRange = 0.f;  // its weapon range
		bool isAir = false;  // it is a gunship
		float own = 0.f;  // its own cover power (power x sqrt(health %))
		// A commander at its retreat health, or disarmed: its cover is itself alone, and it takes no job a danger
		// reaches, whatever its cover (IsCommJobSafe)
		bool isHurt = false;
		float cover = 0.f;  // it and allies within flee_ally_radius, when allZone has any (stops once it covers all)
		int escapeFrame = -1;  // HasCommEscape evaluated at
		bool isEscape = false;
		springai::AIFloat3 escapeGoal;
		const IBuilderTask* cornerTask = nullptr;  // other builders: the defence it was cornered into (MakeCommDefence)
		// turret.after_flee: where its last flee started and whether from a gunship; a turret request left when that
		// flee ended clear or covered (its frame, -1 = none)
		springai::AIFloat3 fleeFrom = -RgtVector;
		bool isFleeAir = false;
		int turretAskFrame = -1;
		// Commander attack (commander.json attack; commanders only)
		const CSetupManager::SCommInfo::SAttack* attack = nullptr;  // nullptr or not isEnable: off
		unsigned attackTick = 0;  // UpdateCommFlee passes: TryCommAttack on every COMM_ATTACK_TICKS-th
		const CAttackTask* attackTask = nullptr;  // the attack it is in (compared only)
		int attackStart = -1;  // its frame
		int attackEnd = -1;  // the last attack's end
		int cooldownUntil = -1;  // no new attack before this frame
		int attackFails = 0;  // ends without a kill in a row, at most 2 (the cooldown x 2^this)
		springai::AIFloat3 anchor = -RgtVector;  // where the chain of attacks began (the leash's centre)
		ICoreUnit::Id attackTargetId = -1;  // the task's target at its last update
		const CCircuitDef* attackTargetDef = nullptr;  // the last target's (the end line's duel)
		int attackKills = 0;
		ICoreUnit::Id duelId = -1;  // the enemy commander it fights while the time-to-kill edge holds 1.0 (the flee lets it be)
		std::unordered_map<ICoreUnit::Id, int> attackBans;  // target id -> frame the ban ends
		bool IsComm() const { return hide != nullptr; }
		// Cover beats threat x mod by flee_ally_threat (< 0 = never covered)
		bool IsCovered(float threat, float mod) const {
			return (cfg.allyThreat >= 0.f) && (cover - threat * mod >= cfg.allyThreat);
		}
		// Some danger in the zone, and not covered
		bool IsExposed(const SCommZone& zone, float mod) const {
			return (zone.count > 0) && !IsCovered(zone.threat, mod);
		}
	};
	// commander.json jobs per commander def, looked up once (GetCommJobs reads the def name)
	mutable std::unordered_map<CCircuitDef::Id, const CSetupManager::SCommInfo::SJobs*> commJobs;
	// An ally that covers a commander: a ground-capable armed mobile or a static defence, with its cover power
	struct SCommCover {
		ICoreUnit::Id id;
		springai::AIFloat3 pos;
		float power;
		const CCircuitDef* def;
	};
	static float GetCommWideMargin(float margin) { return margin + std::max(0.25f * margin, 50.f); }
	void AddComm(CCircuitUnit* unit);  // a state for a ground builder with the flee on
	void UpdateCommDangers();
	// Outside every seen flee zone (range + margin)
	bool IsCommSafe(const springai::AIFloat3& pos, float margin);
	void UpdateCommCovers();
	// Cover power within radius of pos, skipId left out (and allies whose def fails isCounted); stops summing once it
	// reaches enough
	float GetCommCover(const springai::AIFloat3& pos, float radius, ICoreUnit::Id skipId, float enough,
			const std::function<bool (const CCircuitDef*)>& isCounted = nullptr);
	// nullptr: a flying builder, or its flee is off
	SCommState* GetCommState(CCircuitUnit* unit);
	// A safe flee spot not at its feet exists (state->escapeGoal)
	bool HasCommEscape(CCircuitUnit* unit, SCommState* state);
	// An uncovered seen danger within the wide line and nowhere better to flee to
	bool IsCommCornered(CCircuitUnit* unit, SCommState* state);
	// Other builders: on the defence they were cornered into (cornerTask), which they finish (a metal stall doesn't stop them)
	bool IsFinishingDefence(CCircuitUnit* unit, const SCommState* state) const;
	// Metal is short and builders pull more than income: their new metal jobs wait (MakeBuilderTask)
	bool IsMetalStalling() const;
	// A job at pos: always with no state (flee off); else outside the flee zones (wide line, recently seen dangers
	// included), or covered 1.25x there. Other builders: a fight-back task is measured at the start line, and the
	// flee scars count
	bool IsCommJobSafe(const SCommState* state, const springai::AIFloat3& pos, const IBuilderTask* task = nullptr);
	// Cornered: a static defence on its far side from the danger; nullptr = none to build, or one
	// already on the go (the current task). Other builders keep it as cornerTask
	IBuilderTask* MakeCommDefence(CCircuitUnit* unit, SCommState* state);
	// The danger exits every pick starts with: true when one decides, outTask then its task, or nullptr to keep at the
	// current one (a defence it was cornered into, or is building)
	bool MakeDangerTask(CCircuitUnit* unit, SCommState* commState, IUnitTask*& outTask);
	// IsSiegeCall: at a factory, its turret job while there is one; else nullptr in a home fight (MakeDangerTask's
	// IsHomeFight fights), else it stands at the site's spot between the site and the raid (a stand job)
	IUnitTask* MakeSiegeTask(CCircuitUnit* unit);
	// A walking builder in the opening: the danger exits, then a pick only while a NOW job or a stall fix it could
	// take waits, kept only if it is one
	IUnitTask* MakeUrgentTask(CCircuitUnit* unit, const IBuilderTask* current);
	// Hide mode for a commander now (commander.json hide; latches isCommHide): its jobs stay within hide.task_radius of
	// base and on our ground (MakeCommTask). nullptr when it doesn't hide
	const CSetupManager::SCommInfo::SHide* GetCommHide(CCircuitUnit* unit, const SCommState* commState);
	// The mex board (CMexBoard): would unit's own picker put it on a mex job at pos, reach aside? Flee zones, threat it
	// can't stand on enemy ground, a hiding commander's range and territory. Empty when it takes no mex job
	// (commander.json jobs). Sets unit's threat type
	std::function<bool (const springai::AIFloat3& pos)> GetMexJobTest(CCircuitUnit* unit);
	// builder_jobs.near_mex: after the opening, while energy isn't short
	bool IsNearMexOn() const;
	// True when unit (between jobs) ranks mex jobs within nearMexRange of pos above all but NOW (MakeBuilderTask).
	// isQueue: queues one on the nearest open spot there if none it would take is queued
	bool PrepareNearMex(CCircuitUnit* unit, const springai::AIFloat3& pos, bool isQueue);
	// Hide mode: allied strength (the commander's own left out) at pos at least matches the enemy's, on our ground
	bool IsCommTerritory(CCircuitUnit* unit, const springai::AIFloat3& pos) const;
	// A flee spot outside every seen flee zone, not at its feet; false = none (cornered)
	bool FindCommFleeGoal(CCircuitUnit* unit, const springai::AIFloat3& dangerPos, bool isAir, float margin,
						  springai::AIFloat3& outGoal);
	void UpdateCommFlee();
	// Commander protect: the protect's meeting point (turrets) for our commander while it has one
	// (CProtect::GetMeetingPoint). Asked only by its flee: a health retreat keeps its own goal
	bool GetProtectMeet(CCircuitUnit* unit, springai::AIFloat3& outPos) const;
	void StartCommFlee(CCircuitUnit* unit, SCommState* state);
	void ContinueCommFlee(CCircuitUnit* unit, CRetreatTask* retreat, SCommState* state);
	void LogFlee(CCircuitUnit* unit, const char* event, const SCommState* state) const;
	/*
	 * Commander attack
	 */
	// Every COMM_ATTACK_TICKS-th flee pass the flee declined: the gates (attack on, health, no hide, not exposed at the
	// flee's end line, not disarmed or morphing, the opening switch, cooldown, on a job or idle, no home fight, a job
	// neither NOW nor about to finish, no anchored protect), then the nearest enemy that passes IsCommTargetOk
	bool TryCommAttack(CCircuitUnit* unit, SCommState* state);
	// TryCommAttack's gates; isUrgentOk: its job may be urgent (a rush set piece comes first)
	bool IsCommAttackFree(CCircuitUnit* unit, SCommState* state, bool isUrgentOk = false);
	// The attack's start: its anchor, the task and its state (target nullptr: none yet, a set piece's)
	CAttackTask* BeginCommAttack(CCircuitUnit* unit, SCommState* state, CEnemyInfo* target);
	// Its kind (SAttack::Kind) among kinds, 0: none (unknown type, not seen: in LOS, a building also in radar)
	unsigned GetCommTargetKind(const CEnemyInfo* enemy, unsigned kinds) const;
	// The anchor holds while an attack runs and for cooldown_sec after one; else the attack starts a new chain at pos
	bool IsCommAnchorKept(const SCommState* state, int frame) const;
	// Walk (elmos) + our time to kill enemy within max_sec / 2 (/ 3 in the opening), and the attack's time left
	bool IsCommWalkInBudget(CCircuitUnit* comm, const SCommState& state, CEnemyInfo* enemy, float walk, bool isKeep);
	// Damage a second: an enemy commander's fitted weapons once read, else its def's
	float GetEnemyDps(CEnemyInfo* enemy);
	// Seconds: our fitted dps (and a ready D-gun's alpha, where CDGunAction fires it) against its health and shield
	// (out of LOS: its def's health)
	float GetCommTimeToKill(CCircuitUnit* comm, const CEnemyInfo* enemy);
	// Their time to kill us at pos (the enemy commander and every other danger reaching pos) at least ratio x ours on
	// the enemy commander; fills commCheck's kill times
	bool IsCommDuelWon(CCircuitUnit* comm, SCommState* state, CEnemyInfo* enemy, const springai::AIFloat3& pos,
			float ratio, bool isAlpha);
	// Cover (its own power, and allies within flee_ally_radius) over ratio x the threat of every danger reaching (range
	// + the flee's end margin) the walk's end and samples along it (length: the walk's), but the duel's (duelId)
	bool IsCommWalkCovered(CCircuitUnit* comm, SCommState* state, const F3Vec& walk, float length, float ratio,
			ICoreUnit::Id duelId);
	// pos is under an area shield (commShields) of an enemy other than id
	bool IsUnderEnemyShield(const springai::AIFloat3& pos, ICoreUnit::Id id) const;
	// The target at the last task update left the enemy list: a kill
	bool NoteCommKill(SCommState* state, const CEnemyInfo* current);
	// COMM ROUTE (always logged): our commander left in the military idle task is put back in ours
	void CheckCommRoute(CCircuitUnit* unit);
	// The last values IsCommTargetOk worked out, for the start line
	struct SCommCheck {
		float cover = 0.f, threat = 0.f, walkSec = 0.f, killSec = 0.f, theirKillSec = 0.f;
	} commCheck;
	IBuilderTask* MakeBuilderTask(CCircuitUnit* unit, const CQueryCostMap* query);
	// MakeBuilderTask's best queued job for unit; none it would take: ecoTask, else one beyond its travel cap.
	// isByArrival: a commander's by GetCommLateMod; false: for the log, what it would pick without (it queues nothing).
	// The threat type must be unit's
	const IBuilderTask* PickBuilderJob(CCircuitUnit* unit, const CQueryCostMap* query, const IBuilderTask* ecoTask,
			bool isByArrival);
	IBuilderTask* CreateBuilderTask(const springai::AIFloat3& position, CCircuitUnit* unit);

	void AddBuildList(CCircuitUnit* unit);
	void RemoveBuildList(CCircuitUnit* unit);

	void Watchdog();
	void UpdateIdle();
	void UpdateBuild();
	void UpdateEscort();
	// builder_jobs.big_assist, every 3 s: repair jobs for big frames; our unplaced jobs of a type with a frame up are
	// dropped
	void UpdateBigFrames();
	// big_assist: a big frame or job (pos) with none of our builders on it, in enemy-held ground and under enemy weapons,
	// as a builder's pick skips a job. Influence alone (it spreads far past weapon reach) left a frame out while the new
	// one's site, tested by threat alone, went up beside it
	bool IsBigLost(const IBuilderTask* job, const springai::AIFloat3& pos) const;
	// A big frame (big_assist) our builder started off its job (taken off it as it started it, gone idle): the queued
	// job of its def whose site it stands on takes it, its builders repair it; with none, UpdateBigFrames gives it a
	// repair job. Reclaimed (or left), it kept that job's site taken, and the job's next builder started another beside it
	void LinkSiteJob(CCircuitUnit* frame);

	Handlers2 createdHandler;
	Handlers1 finishedHandler;
	Handlers1 idleHandler;
	EHandlers damagedHandler;
	EHandlers destroyedHandler;

	std::map<CAllyUnit*, IBuilderTask*> unfinishedUnits;
	std::map<ICoreUnit::Id, CBRepairTask*> repairedUnits;
	std::map<CAllyUnit*, CBReclaimTask*> reclaimedUnits;
	std::vector<std::set<IBuilderTask*>> buildTasks;  // UnitDef based tasks
	unsigned int buildTasksCount;
	float buildPower;
	float workerCost;
	std::vector<IUnitTask*> buildUpdates;  // owner
	unsigned int buildIterator;

	std::set<CCircuitUnit*> workers;
	std::map<CCircuitUnit*, SCommState> comms;  // ground workers with the flee on, commanders and other builders
	std::vector<SCommDanger> commDangers;
	std::vector<SCommShield> commShields;  // UpdateCommDangers: enemy area shields
	int commDangerFrame;  // frame commDangers was built at
	std::vector<SFleeScar> fleeScars;  // StartCommFlee adds them, UpdateCommDangers drops expired ones
	std::vector<SCommCover> commCovers;
	int commCoverFrame;  // frame commCovers was built at
	F3Vec commFleeSpots;  // FindCommFleeGoal scratch
	float commThrMod;  // quota.thr_mod.comm: undone for enemy commanders' threat in the flee
	SFleeCfg builderFlee;  // retreat.builder_flee: the flee of builders other than commanders
	bool isFleeLog;  // retreat.flee_log: LogFlee writes flee starts and ends
	bool isCommHide;  // hide by threat, latched once triggered
	bool isCommHideAir;  // enemy air now (live): hide, and only our buildings' ground counts as territory
	float prioRepairRange;  // range to pull busy workers onto NOW repair, 0 = disabled
	float prioRepairShare;  // max share of workers that can be on NOW repair at once
	SJobRank jobRanks[4];  // LOW, NORMAL, HIGH, NOW
	SJobRank openingMexRank;  // economy.builder_jobs.opening.mex_weight, HIGH's travel cap
	float nearMexRange;  // builder_jobs.near_mex, 0 = off
	SJobRank nearMexRank;  // above every rank but NOW's, HIGH's travel cap
	float openingReclaimMetal;  // opening.reclaim_metal
	float openingEnergyRatio;  // opening.energy_ratio: < 0 = off (IsMexEnergyLow)
	float openingCommEnergy;  // opening.comm_energy: 1 = off (IsOpeningComm)
	int openingPatrolFrames;  // opening.patrol_sec: CreateBuilderTask's patrol with nothing to do
	// MakeSwitchTask's shares of the current job's walk (0 = off) and commit_sec, in seconds
	float jobSwitch;  // switch: back toward our base, same kind
	float jobSwitchForward;  // switch_forward
	float jobSwitchOther;  // switch_other
	float jobCommitSec;
	float bigAssistCost;  // builder_jobs.big_assist, 0 = off
	float bigAllyRange;  // builder_jobs.big_assist_ally: an ally's frame counts this near our base, 0 = never
	float bigEnergyWeight;  // builder_jobs.big_energy: x HIGH's weight for a big energy job while energy is short, 1 = off
	CMexBoard* mexBoard = nullptr;  // owner
	bool isPrioRepairSafe;  // apply builder threat check to NOW repair of mobile units
	bool isPrioRepairSafeStatic;  // same for static units
	bool isPrioRepairSafeHeld;  // the threat check also needs an enemy-held area (as regular jobs); false = threat alone
	bool isRepairHitBuilder;  // drop a priority repair when one of its builders is hit
	bool isRepairHitTarget;  // drop a priority repair of a mobile unit when the unit is hit while builders are on it
	int repairHitCooldown;  // frames without new priority repair for the unit after such a drop
	float prioRepairLeash;  // cancel started priority repair if target gets this far beyond build range, 0 = off
	int prioRepairCooldown;  // frames without new priority repair job after leash break
	float repairFleeShare;  // target moving away faster than this share of its max speed counts as fleeing, 0 = off
	int repairChaseFrames;  // frames a builder may chase a repair target without closing in, 0 = off
	float repairChaseClose;  // elmos the gap must shrink by within repairChaseFrames
	std::map<ICoreUnit::Id, int> leashUntil;  // unitId: frame until which priority repair is held off
	SEscort escort;
	std::set<IUnitTask*> escortTasks;
	std::map<CCircuitUnit*, std::shared_ptr<IPathQuery>> costQueries;  // IPathQuery owner
	bool isJobChain;
	std::vector<IBuilderTask*> arrivals;  // OnArrival's: live until UpdateBuild, the only place tasks are deleted
	std::vector<int> builderLossFrames;  // GetBuilderLosses: the last minute's, oldest first
	bool IsOpeningLog() const;
	void UpdateOpeningLog();
	void LogOpening(int frame);
	std::map<ICoreUnit::Id, SOpeningStats> openingStats;
	int energyStallSec = 0;
	unsigned int buildersLost = 0, mexesLost = 0;

	CCircuitDef* terraDef;
	std::unordered_map<IBuilderTask::BT, std::unordered_map<CCircuitDef*, SBuildChain*>> buildChains;  // owner
	struct SSuper {
		float minIncome;  // metal per second
		float maxTime;  // seconds
		// porcupine.superweapon.energy_first: <def> -> count; no superweapon from an idle builder before we have at
		// least that many of each (nanoframes count), unless the def can't be built yet
		std::vector<std::pair<CCircuitDef*, int>> energyFirst;
	} super;
	bool IsSuperEnergyReady() const;

public:
	void UpdateAreaUsers();
	// The builders with the flee on (commanders among them, the only ones that may join a set piece: CSetPiece)
	const std::map<CCircuitUnit*, SCommState>& GetComms() const { return comms; }
private:
	std::unordered_set<STerrainMapMobileType::Id> workerMobileTypes;
	std::unordered_set<CCircuitDef*> workerDefs;
	std::map<STerrainMapArea*, std::map<CCircuitDef*, int>> buildAreas;  // area <=> worker types

	virtual void Load(std::istream& is) override;
	virtual void Save(std::ostream& os) const override;
};

} // namespace circuit

#endif // SRC_CIRCUIT_MODULE_BUILDERMANAGER_H_
