/*
 * ScoutTask.h
 *
 *  Created on: Jan 28, 2015
 *      Author: rlcevg
 */

#ifndef SRC_CIRCUIT_TASK_FIGHTER_SCOUTTASK_H_
#define SRC_CIRCUIT_TASK_FIGHTER_SCOUTTASK_H_

#include "task/fighter/FighterTask.h"
#include "unit/CoreUnit.h"

#include <memory>
#include <unordered_map>
#include <vector>

namespace circuit {

class ISquadTask;

class CScoutTask: public IFighterTask {
public:
	CScoutTask(ITaskManager* mgr, float powerMod);
	virtual ~CScoutTask();

	virtual bool CanAssignTo(CCircuitUnit* unit) const override;
	virtual void AssignTo(CCircuitUnit* unit) override;
	virtual void RemoveAssignee(CCircuitUnit* unit) override;

	virtual void Start(CCircuitUnit* unit) override;
	virtual void Update() override;

	virtual void OnUnitIdle(CCircuitUnit* unit) override;

	virtual void OnRearmStart(CCircuitUnit* unit) override;
	// A scout checks its danger every quota.flee_reach poll_frames, and flees at once: its own checks come only with
	// the task's staggered update, up to a second apart, which is all the warning a fast enemy's threat range gives.
	// True (Update runs) when its path ahead turned dangerous, or a turret it stopped for is on the threat map
	virtual bool PollFlee(int frame) override;
	// A turret seen for the first time (CMilitaryManager::ReactSuddenThreat): a scout on its way into its range stops,
	// until the turret is on the threat map and it can plan round it; one fleeing, or in its range already, runs at once
	void OnSuddenThreat(const CEnemyInfo* turret, int frame);
	// quota.cluster: pass on this target until the frame (a cluster's HOLD near us, or an enemy our scout fled from)
	void HoldTarget(ICoreUnit::Id id, int until) {
		int& held = heldTargets[id];
		held = std::max(held, until);
	}

	// Fresh from a raid stint that ended at danger: no new stint for RAID_DELAY_FRAMES (the flee runs first)
	void DelayRaidStint();
	// quota.set_piece: its unit if it may join one (armed, on the ground: a raid stint's gate; not fleeing, nor fresh
	// from a stint that ended at danger), else nullptr
	CCircuitUnit* GetSetPieceUnit(int frame) const;
	// A raid group of its own for the unit, which still counts as a scout (CMilitaryManager::SetScoutStint) until its
	// raid group hands it back to a new scout task. The unit leaves: this task aborts
	ISquadTask* StartRaidStint(CCircuitUnit* unit);
	// For good (quota.scout_to_raid): a raid group of its own, no stint, so it never comes back to scouting (until a
	// new task is made for it, e.g. after a retreat). The unit leaves: this task aborts
	ISquadTask* JoinRaid(CCircuitUnit* unit);

private:
	void Execute(CCircuitUnit* unit, bool isUpdating);
	bool FindTarget(CCircuitUnit* unit, const springai::AIFloat3& pos);
	void ApplyTargetPath(const CQueryPathMulti* query, bool isUpdating);
	void FallbackScout(CCircuitUnit* unit, bool isUpdating);
	void ApplyScoutPath(const CQueryPathSingle* query);

	// Threat-awareness helpers
	float GetSafeThreat(CCircuitUnit* unit) const;  // threat above this is too dangerous for the scout
	// Hard threat cap for path queries; goalMod = thr_mod.distance multiplier at the goal (the stricter of start and goal is used)
	float GetPathThreatCap(CCircuitUnit* unit, float goalMod = 1.f) const;
	void AttackTarget(CCircuitUnit* unit, const springai::AIFloat3& firePos, int frame);
	void ApproachTarget(CCircuitUnit* unit, const springai::AIFloat3& pos, float fireRange, bool isUpdating);
	void ApplyApproachPath(const CQueryPathSingle* query, ICoreUnit::Id targetId, bool isUpdating);
	// Scout spot, else a random safe spot no nearer our base than the scout, else our frontline cluster; -RgtVector if none
	springai::AIFloat3 PickScoutPosition(CCircuitUnit* unit);
	void RunScoutQuery(CCircuitUnit* unit);
	const F3Vec& GetSafeFrontPos(CCircuitUnit* unit);  // FillFrontPos: safe ones, not where we stand (scratch)
	// Reachable spots on rings around pos (250 to 3000 elmos, 16 directions, nearest ring first; scratch)
	// isOnMap: drop the points off the map (else clamped to its edge)
	const F3Vec& GetRingSpots(CCircuitUnit* unit, const springai::AIFloat3& pos, bool isOnMap = false) const;
	// No safe route to the picked spot, or none picked: an armed ground scout raids for a while (a raid stint,
	// CMilitaryManager::SetScoutStint) and then looks again; others (and right after a stint ended at danger) explore
	void OnNoSafeRoute(CCircuitUnit* unit);
	// Head for the nearest unseen safe spot (or safe frontline spot) reachable without crossing danger; hold if none
	void ExploreNear(CCircuitUnit* unit);

	void ActivatePath(CCircuitUnit* unit, const std::shared_ptr<PathInfo>& pPath, ICoreUnit::Id pathTargetId, bool isCapped);
	bool NeedRepath(CCircuitUnit* unit, ICoreUnit::Id targetId) const;
	bool IsPathUnsafe(CCircuitUnit* unit) const;

	// Danger at p: threat x thr_mod.distance(p) / GetSafeThreat; at 1 or more the scout can't take it
	float GetDangerRatio(CCircuitUnit* unit, const springai::AIFloat3& p) const;
	bool IsInDanger(CCircuitUnit* unit, const springai::AIFloat3& p) const { return GetDangerRatio(unit, p) >= 1.f; }
	// Flee: a scout standing in danger runs to the nearest spot well clear of it (least-threat route), and resumes
	// scouting once it has been out of danger for FLEE_CLEAR_FRAMES. Scouts never head home.
	bool CheckFlee(CCircuitUnit* unit, const springai::AIFloat3& pos, int frame);  // true: fleeing, skip scouting
	// CheckFlee's danger: it stands in it (IsInDanger), or a stronger enemy could fire at it within quota.flee_reach
	// scout_warn_sec
	bool IsFleeDanger(CCircuitUnit* unit, const springai::AIFloat3& pos) const;
	void Flee(CCircuitUnit* unit, const springai::AIFloat3& pos, int frame);
	void ApplyFleePath(const CQueryPathSingle* query);
	void DropGoal(CCircuitUnit* unit);  // danger there or on the way: gives up its spot (blocked for a while) or target
	bool IsFleeing(int frame) const { return frame < fleeUntil; }
	void HoldScout(CCircuitUnit* unit, int frames = FRAMES_PER_SEC);  // nowhere safe to scout right now: circle nearby

	std::unordered_map<ICoreUnit::Id, int> badTargets;
	std::unordered_map<ICoreUnit::Id, int> heldTargets;  // HoldTarget: skipped by FindTarget until the frame
	int lastPathFrame = -1;  // when the current travel path was applied
	ICoreUnit::Id lastPathTargetId = -1;  // target the current travel path leads to (-1: none)
	bool isPathCapped = false;  // current travel path avoids tiles above safe threat
	int lastAttackFrame = -1;
	int lastStallCheck = -1;  // last check for an empty order queue
	ICoreUnit::Id lastAttackId = -1;  // enemy id -> frame until which it is skipped

	static constexpr int FLEE_CLEAR_FRAMES = FRAMES_PER_SEC * 2;  // out of danger this long ends the flee
	static constexpr float FRONT_ARRIVE_DIST = 200.f;  // last-resort front spot: not one we already stand at
	static constexpr int EXPLORE_HOLD_FRAMES = FRAMES_PER_SEC * 3;  // boxed in: this long at most before looking again
	int fleeUntil = -1;  // fleeing until this frame (pushed on while in danger); -1: not fleeing
	int lastFleeFrame = -1;  // last flee path request
	springai::AIFloat3 fleePos = -RgtVector;  // where the current run ends
	static constexpr float FLEE_HEAD_START = 1.f;  // seconds: our turn round and pick-up (CFleeChasers)
	static constexpr size_t FLEE_TRIES = 3;
	std::vector<springai::AIFloat3> fleeBad;  // this flee's spots whose route ran into the enemy (up to FLEE_TRIES)
	int pollFrame = -1;  // PollFlee's last check
	int holdUntil = -1;  // HoldScout: no new scouting pick until this frame
	static constexpr int RAID_STINT_FRAMES = FRAMES_PER_SEC * 10;  // a raid stint lasts at least this long
	static constexpr int RAID_DELAY_FRAMES = FRAMES_PER_SEC * 5;  // DelayRaidStint
	bool isRaidPending = false;  // OnNoSafeRoute: StartRaidStint on the next Update (not inside its loop over units)
	// FindTarget, quota.scout_to_raid: an undefended enemy building in our LOS (for the log); JoinRaid on the next Update
	const CCircuitDef* preyDef = nullptr;
	ICoreUnit::Id preyId = -1;
	int raidAllowedFrame = -1;  // DelayRaidStint
};

} // namespace circuit

#endif // SRC_CIRCUIT_TASK_FIGHTER_SCOUTTASK_H_
