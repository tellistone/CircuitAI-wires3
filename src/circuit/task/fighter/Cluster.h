/*
 * Cluster.h
 *
 *  Created on: Dec 18, 2026
 *      Author: Claude
 */

#ifndef SRC_CIRCUIT_TASK_FIGHTER_CLUSTER_H_
#define SRC_CIRCUIT_TASK_FIGHTER_CLUSTER_H_

#include "task/fighter/FighterTask.h"
#include "unit/CoreUnit.h"

#include "AIFloat3.h"

#include <memory>
#include <set>
#include <vector>

namespace circuit {

class CCircuitUnit;
class CClusterAttackTask;
class CClusterRaidTask;

/*
 * A cluster (quota.cluster): CClusterPlanner's record of one temporary fight, its judgement and its debug view. The task
 * holding its units is a cluster attack (CClusterAttackTask), or in raid mode a raid group (CClusterRaidTask); a mode
 * change swaps the task and keeps the cluster. Each task holds it (shared), so it outlives them: a task ended but not
 * yet deleted still reads it, while the planner forgets it the moment its task ends (CClusterPlanner::OnTaskEnd)
 */
class CCluster: public std::enable_shared_from_this<CCluster> {
public:
	enum class Verdict: char {HOLD = 0, FIGHT, FALL_BACK};
	static const char* VerdictName(Verdict v);

	// The planner's latest judgement and the cluster's state
	struct SView {
		int id = 0;  // C<id> on the debug view and in the log
		Verdict verdict = Verdict::HOLD;
		bool isCautious = false;  // members holding most of its strength fled lately: the start line / 0.75
		bool isRaidGround = false;  // its lines are raid defence's (chosen when it formed)
		bool isRaidHeavy = false;  // raiders and scouts hold most of the enemy strength
		// fall_back raid: fell back as a raid group, which it stays (on our ground too) while all raiders and scouts
		bool isRaidFallBack = false;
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
		const CCluster* fallbackTo = nullptr;  // the other cluster whose member is its fallback point (compared only)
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

	CCluster(int id, int frame);

	SView& GetView() { return view; }
	const SView& GetView() const { return view; }

	// The task holding its units now; the cluster attack (nullptr in raid mode); the raid group (raid mode only)
	IFighterTask* GetTask() const { return task; }
	CClusterAttackTask* GetAttack() const { return attack; }
	CClusterRaidTask* GetRaid() const { return raid; }
	bool IsRaidMode() const { return raid != nullptr; }
	void SetTask(CClusterAttackTask* t);  // by the task's constructor
	void SetTask(CClusterRaidTask* t);

	const std::set<CCircuitUnit*>& GetMembers() const { return task->GetAssignees(); }
	CEnemyInfo* GetTarget() const { return task->GetTarget(); }

private:
	SView view;
	IFighterTask* task = nullptr;
	CClusterAttackTask* attack = nullptr;
	CClusterRaidTask* raid = nullptr;
};

} // namespace circuit

#endif // SRC_CIRCUIT_TASK_FIGHTER_CLUSTER_H_
