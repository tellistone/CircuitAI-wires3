/*
 * ClusterAttackTask.h
 *
 *  Created on: Dec 17, 2026
 *      Author: Claude
 */

#ifndef SRC_CIRCUIT_TASK_FIGHTER_CLUSTERATTACKTASK_H_
#define SRC_CIRCUIT_TASK_FIGHTER_CLUSTERATTACKTASK_H_

#include "task/fighter/AttackTask.h"
#include "unit/CoreUnit.h"

#include <map>
#include <set>
#include <vector>

namespace circuit {

class CClusterRaidTask;

/*
 * Cluster attack (quota.cluster, CClusterPlanner). When one of our armed mobile units comes near an enemy, it and the
 * eligible units round it are judged as one group, whatever squads they belong to. On FIGHT or FALL BACK they are lent
 * to this task, which fights as one or falls back toward help as one; on HOLD nobody is lent. Once no member is near
 * an enemy, every unit goes back to the squad it came from (the planner's loans), with no merging.
 *
 * The planner works out the verdict every 6 frames and writes it here (SView); Update acts on it. Fighting keeps the
 * attack group's firing spots (and the joint assignment), melee spots, scoots, kiting, escorts and the commander slot,
 * and its target rules (FindTarget's runner, reach, depth and ranking checks, contact first: PickTarget). Its routes:
 * far members walk the attack group's target route in (to a building's firing cell), falling back its escape route.
 * There is no formation, no merging, reinforcing or gathering, and no own escape: whether to fall back is the verdict's.
 * A cornered cluster (its fall back point can't be reached before faster enemies catch it) is released at once: each
 * squad then uses its own escape or cornered logic.
 */
class CClusterAttackTask: public CAttackTask {
public:
	enum class Verdict: char {HOLD = 0, FIGHT, FALL_BACK};
	static const char* VerdictName(Verdict v);
	// May a unit of this type go after that enemy, by the attack group's target rules: a type its weapons target and
	// it may chase (Zero-K's noChaseCategory keeps ground units off planes), a flier only with anti-air, a mobile one
	// not by an anti-static unit. An unknown blip (edef nullptr): yes
	static bool CanGoAfter(const CCircuitDef* cdef, const CCircuitDef* edef);

	// The planner's latest judgement and the cluster's state (CClusterPlanner)
	struct SView {
		int id = 0;  // C<id> on the debug view and in the log
		Verdict verdict = Verdict::HOLD;
		bool isCautious = false;  // members holding most of its strength fled lately: the start line / 0.75
		bool isRaidGround = false;  // its lines are raid defence's (chosen when it formed)
		bool isRaidHeavy = false;  // raiders and scouts hold most of the enemy strength
		float startLine = 1.f;  // ratio to start fighting (without the caution)
		float keepLine = 1.f;  // ratio to keep fighting
		float ratio = 0.f;
		float ours = 0.f;
		float theirs = 0.f;
		float arriving = 0.f;  // of ours: walking-in squads' units
		springai::AIFloat3 centre = -RgtVector;  // strength-weighted centre of the members
		float radius = 0.f;  // its farthest member from the centre
		springai::AIFloat3 fightPoint = -RgtVector;  // -RgtVector: no enemy in reach
		springai::AIFloat3 fallbackPos = -RgtVector;  // while falling back
		const IFighterTask* fallbackTo = nullptr;  // the other cluster whose member is its fallback point (compared only)
		std::vector<ICoreUnit::Id> reach;  // enemies within members' reach this pass (target candidates)
		// Enemies members holding most of its strength fled from: passed on (PickTarget), unless in contact
		std::set<ICoreUnit::Id> fled;
		int squadCount = 0;  // squads its units came from
		int formFrame = -1;
		int verdictFrame = -1;  // the verdict last changed
		int nearFrame = -1;  // a member was last near an enemy
		int targetFrame = -1;  // it last had a target (or was falling back): FIGHT with none for release_sec, released
		bool isUpdateDue = false;  // act at the next poll: a verdict change, its target gone, a member first hit
		int labelFrame = -1;
		int drawFrame = -1;
		springai::AIFloat3 labelPos = -RgtVector;
		int figureId = -1;  // the debug view's figure group (-1: none)
	};

	CClusterAttackTask(ITaskManager* mgr, int id);
	virtual ~CClusterAttackTask();

	virtual bool CanAssignTo(CCircuitUnit* unit) const override { return false; }  // only the planner lends units
	virtual void AssignTo(CCircuitUnit* unit) override;
	// Never ends itself when empty: the planner ends clusters (a unit taken by a retreat or a death ends its loan)
	virtual void RemoveAssignee(CCircuitUnit* unit) override;

	virtual void Start(CCircuitUnit* unit) override;
	// Acts on the planner's verdict: FIGHT, FALL BACK (HOLD: the planner releases everyone)
	virtual void Update() override;

	virtual void OnUnitIdle(CCircuitUnit* unit) override;
	virtual void OnUnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker) override;
	virtual void OnUnitDestroyed(CCircuitUnit* unit, CEnemyInfo* attacker) override;

	virtual bool IsFleeing(int frame) const override { return view.verdict == Verdict::FALL_BACK; }
	virtual bool IsStandingGround(int frame) const override { return false; }  // cornered: released, not standing

	SView& GetView() { return view; }
	const SView& GetView() const { return view; }
	// quota.flee_reach: the planner's evaluation for this cluster, kept on the task so that its members' hits put a
	// left-out enemy back in (IFighterTask::OnUnitDamaged). The escape discount itself stays off (isFleeExclOn)
	SFleeState& UseClusterFleeState() { return UseFleeState(); }

	// Raid mode (CClusterRaidTask): all raiders and scouts, outside our ground. Its units are the raid group's, which
	// fights as a raid group; this task keeps the planner's view and loans, with no units of its own
	bool IsRaidMode() const { return raidHost != nullptr; }
	CClusterRaidTask* GetRaidHost() const { return raidHost; }
	void SetRaidHost(CClusterRaidTask* host) { raidHost = host; }
	// The task holding its units: the raid group in raid mode, else itself
	IFighterTask* GetHost();
	const std::set<CCircuitUnit*>& GetMembers() const;

protected:
	virtual bool IsFormationAllowed(int frame) const override { return false; }  // each unit at its own pace
	// Every member fights; one walking a route in to the target (UpdateApproach) gets its firing spot once near
	virtual bool IsOutOfReach(CCircuitUnit* unit, int frame) const override {
		return (move.kind == Move::APPROACH) && (approachers.find(unit) != approachers.end());
	}

private:
	// isHold: at its fall back point, nowhere further to go: only what it is in contact with (PickTarget), no route in
	void Fight(int frame, bool isHold = false);
	void FallBack(int frame);
	// Members far from the target walk a threat-aware route in (the attack group's target route weights) rather than
	// straight across the fight, to a building's firing cell when it has one; near it, their firing spots
	void UpdateApproach(int frame);
	// Where the approach goes: the target, or for a cell target (quota.attack_static_cells) its safe firing cell
	// nearest the centre (the anchor when it has none)
	springai::AIFloat3 GetApproachGoal(int frame);

	/*
	 * Group moves along the attack group's routes: one path per move type from its unit nearest the centre (a cluster
	 * mixes bots, vehicles and hovers), each unit walking it to its own place round the goal
	 */
	enum class Move: char {NONE = 0, FALL_BACK, APPROACH};
	struct SMove {
		Move kind = Move::NONE;
		springai::AIFloat3 goal = -RgtVector;
		int epoch = 0;  // a new move: paths still coming back for the last one are dropped
		int startFrame = -1;  // its paths were last asked for anew (re-planned every MOVE_REPLAN while it lasts)
		std::set<CCircuitUnit*> sent;  // walking its path (not asked again)
		std::map<STerrainMapMobileType::Id, int> retryFrame;  // a move type is asked again from then (path pending, none)
	};
	// A new move when the kind changes, the goal moves more than newGoalDist, or isForce. true: a new one
	bool SetMove(Move kind, const springai::AIFloat3& goal, float newGoalDist, bool isForce = false);
	void EndMove() { SetMove(Move::NONE, -RgtVector, 0.f, true); }
	// This kind of move under way since MOVE_REPLAN: plan its paths anew
	bool IsReplanDue(Move kind, int frame) const;
	// Paths for the units not walking one yet (only: of these), one query per move type not waiting on its own
	void SendMove(AttackRoute route, const std::set<CCircuitUnit*>* only, int frame);
	// Within OFF_PATH_DIST of a point of the path (else it asks for its own: ApplyMove)
	static bool IsNearPath(const springai::AIFloat3& pos, const std::vector<springai::AIFloat3>& path);
	// The path of one move type's head. None found: a straight move to its place (an approacher: its firing spot)
	void ApplyMove(Move kind, int epoch, STerrainMapMobileType::Id mobileId, const CQueryPathSingle* query);
	// Among the enemies within members' reach: those in contact first, then by value and distance from the centre,
	// without the attack group's threat gate (the ratio decided). Armed ones first, the raid preferences when raiders
	// hold most of the enemy strength, target_dist_mod and the siege bonus. Only one most of the fighters can go after,
	// reach and hit at its depth; out of contact, not a runner (the attack group's rules)
	CEnemyInfo* PickTarget(int frame, bool isContactOnly = false);
	struct SPickFighter {
		CCircuitUnit* unit;
		float power;
		springai::AIFloat3 pos;
	};
	// Its weapons reach the enemy's depth: under water only with anti-water weapons (FindTarget's rule)
	static bool IsYReachable(const CCircuitDef* cdef, CCircuitDef* edef, float elevation, const springai::AIFloat3& ePos);

	SView view;
	CClusterRaidTask* raidHost = nullptr;  // raid mode
	SMove move;
	std::set<CCircuitUnit*> approachers;  // far members on a route in to the target (no firing spot yet)
	std::set<CCircuitUnit*> approachFailed;  // no route in for this target, or it ended short: straight to their spots
	ICoreUnit::Id approachTargetId = -1;  // the approach's target: another one, a new move and approachFailed anew
	// The approach's firing cell for a cell target, worked out again at most every CELL_REPLAN
	springai::AIFloat3 approachCell = -RgtVector;
	ICoreUnit::Id cellTargetId = -1;
	int cellEpoch = -1;
	int cellFrame = -1;
};

} // namespace circuit

#endif // SRC_CIRCUIT_TASK_FIGHTER_CLUSTERATTACKTASK_H_
