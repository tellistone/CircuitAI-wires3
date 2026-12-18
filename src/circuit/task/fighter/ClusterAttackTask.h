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

#include <set>
#include <vector>

namespace circuit {

class CTerrainManager;
struct STerrainMapArea;

/*
 * Cluster attack (quota.cluster, CClusterPlanner). When one of our armed mobile units comes near an enemy, it and the
 * eligible units round it are judged as one group, whatever squads they belong to. On FIGHT or FALL BACK they are lent
 * to this task, which fights as one or falls back toward help as one; on HOLD nobody is lent. Once no member is near
 * an enemy, every unit goes back to the squad it came from (the planner's loans), with no merging.
 *
 * The planner works out the verdict every 6 frames and writes it here (SView); Update acts on it. Fighting keeps the
 * attack group's firing spots (and the joint assignment), melee spots, scoots, kiting, escorts and the commander slot,
 * and its target rules (FindTarget's runner, reach, depth and ranking checks, PickTarget). Falling back walks the attack
 * group's escape path. There is no formation, no merging, reinforcing or gathering, and no own escape: whether to fall
 * back is the verdict's.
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
		bool isCornered = false;  // FALL BACK can't reach its point before the enemies that catch us: it fights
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
		std::set<ICoreUnit::Id> fled;  // enemies members holding most of its strength fled from: passed on
		int squadCount = 0;  // squads its units came from
		int formFrame = -1;
		int verdictFrame = -1;  // the verdict last changed
		int nearFrame = -1;  // a member was last near an enemy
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
	virtual bool IsStandingGround(int frame) const override { return view.isCornered; }

	SView& GetView() { return view; }
	const SView& GetView() const { return view; }
	// quota.flee_reach: the planner's evaluation for this cluster, kept on the task so that its members' hits put a
	// left-out enemy back in (IFighterTask::OnUnitDamaged). The escape discount itself stays off (isFleeExclOn)
	SFleeState& UseClusterFleeState() { return UseFleeState(); }

protected:
	virtual bool IsFormationAllowed(int frame) const override { return false; }  // each unit at its own pace
	virtual bool IsOutOfReach(CCircuitUnit* unit, int frame) const override { return false; }  // every member fights

private:
	void Fight(int frame);
	void FallBack(int frame);
	// The path of one move type's head: its units walk it to their own places round the point
	void ApplyFallbackPath(STerrainMapMobileType::Id mobileId, const CQueryPathSingle* query, int epoch);
	// Among the enemies within members' reach: by value and distance from the centre, without the attack group's threat
	// gate (the ratio decided). Armed ones first, the raid preferences when raiders hold most of the enemy strength,
	// target_dist_mod and the siege bonus. Only one most of the fighters can go after, reach and hit at its depth; out of
	// contact, not a runner (the attack group's rules)
	CEnemyInfo* PickTarget(int frame);
	struct SPickFighter {
		CCircuitUnit* unit;
		float power;
		springai::AIFloat3 pos;
	};
	struct SReachCache {
		STerrainMapArea* area;
		float yesRange;  // the shortest range found reachable
		float noRange;  // the longest range found unreachable
	};
	// Its weapons reach the enemy's depth: under water only with anti-water weapons (FindTarget's rule)
	static bool IsYReachable(const CCircuitDef* cdef, CCircuitDef* edef, float elevation, const springai::AIFloat3& ePos);
	// Its move type gets within range of the enemy (CTerrainManager::CanMobileReachAt), cached per move type
	static bool IsGroundReachable(CTerrainManager* terrainMgr, STerrainMapArea* area, const springai::AIFloat3& ePos,
			float range, std::vector<SReachCache>& cache);

	SView view;
	springai::AIFloat3 fallbackGoal = -RgtVector;  // the point its units were last sent to
	int fallbackOrderFrame = -1;
	int fallbackEpoch = 0;  // a new point: paths still coming back to the last one are dropped
	std::set<CCircuitUnit*> fallbackSent;  // units walking a path to the current point (not sent again)
};

} // namespace circuit

#endif // SRC_CIRCUIT_TASK_FIGHTER_CLUSTERATTACKTASK_H_
