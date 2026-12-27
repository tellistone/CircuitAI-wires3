/*
 * ClusterPlanner.cpp
 *
 *  Created on: Dec 17, 2026
 *      Author: Claude
 */

#include "module/ClusterPlanner.h"
#include "module/AttackBalance.h"
#include "module/Strategy.h"
#include "module/BuilderManager.h"
#include "module/FactoryManager.h"
#include "module/MilitaryManager.h"
#include "module/RaidDefence.h"
#include "module/SetPiece.h"
#include "map/ThreatMap.h"
#include "task/fighter/AttackTask.h"
#include "task/fighter/ClusterAttackTask.h"
#include "task/fighter/ClusterRaidTask.h"
#include "task/fighter/DefendTask.h"
#include "task/fighter/FleeReach.h"
#include "task/fighter/GuardTask.h"
#include "task/fighter/RaidDefendTask.h"
#include "task/fighter/RaidTask.h"
#include "task/fighter/ScoutTask.h"
#include "task/fighter/SquadTask.h"
#include "task/fighter/SupportTask.h"
#include "terrain/TerrainManager.h"
#include "unit/action/TravelAction.h"
#include "unit/enemy/EnemyUnit.h"
#include "unit/CircuitDef.h"
#include "unit/CircuitUnit.h"
#include "CircuitAI.h"
#include "util/Utils.h"

#include "spring/SpringMap.h"

#include "AIColor.h"
#include "AISCommands.h"
#include "Drawer.h"
#include "Figure.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numeric>

namespace circuit {

using namespace springai;

namespace {
const float NEAR_IN_SEC    = 2.f;   // near: an enemy could be in range within this at the combined speed ...
const float NEAR_OUT_SEC   = 2.5f;  // ... and no longer near beyond this (hysteresis, no timer)
const int   NO_TARGET_FRAMES = FRAMES_PER_SEC * 5;  // released for want of a target: its enemies ignored this long
const float STUCK_DIST     = 32.f;  // a member walking a path that moves less than this ...
const int   STUCK_FRAMES   = FRAMES_PER_SEC * 5;  // ... in this long is stuck
const int   STUCK_BAN_FRAMES = FRAMES_PER_SEC * 10;  // ... and joins no cluster for this long
const float IDLE_DIST      = 24.f;  // falling back, a member that moves less than this ...
const int   IDLE_FRAMES    = FRAMES_PER_SEC * 1;  // ... in this long, not firing, is idle (the fall back on this long)
const int   IDLE_BAN_FRAMES = FRAMES_PER_SEC * 5;  // ... back to its squad, and joins no cluster for this long
const float GUARD_LEASH    = 600.f; // a guard stays within this of its builder in a cluster (GuardTask's NEAR_VIP_DIST)
const int   HIT_FRAMES     = FRAMES_PER_SEC * 2;  // a hit this recent: near, and FALL BACK (fog, or a live attacker)
const float CLEAR_SEC      = 1.f;   // falling back: under fire while an enemy is within its range + this of its walk
const float AIR_NEAR_SEC   = 3.f;   // anti-air joins a candidate an armed flier is within its range + this of its flight of
const float AIR_KEEP_SEC   = 5.f;   // ... and stays in a cluster while one is within this (hysteresis, no timer)
const float FULL_SEC       = 2.f;   // a unit within this of weapon range of the fight point counts in full
const float CAUTION        = 0.75f; // fled lately: the start line / this
const int   HOLD_FRAMES    = FRAMES_PER_SEC * 1;  // a HOLD's enemies held as targets this long (renewed each pass)
const int   RAID_HELD_FRAMES = FRAMES_PER_SEC * 5;  // at release: what its units fled from, held by a raid or scout task
const float TURRET_MARGIN  = 64.f;  // a fallback point stays this far outside every enemy turret's range
const float KEEP_RADIUS    = 1.25f; // a member stays in its cluster within this x its leash and max_radius (no flicker)
const float CORE_SHARE     = 0.5f;  // a contact's core: our near units within this x max_radius of its strongest one
const int   COMP_ROUNDS    = 3;     // a spread group splits into at most this many clusters per pass
const float FALLBACK_ARRIVE = 200.f;  // the centre this near its fallback point: reached, the next one
const size_t FALLBACK_CANDS = 24;   // fallback candidates judged, nearest first
const float FALLBACK_TIE   = 0.05f; // scores this close: the nearer point
const int   FIRST_ORDERS   = 4;     // new clusters' first updates a frame
const int   DRAW_FRAMES    = FRAMES_PER_SEC / 2;  // the debug view's redraw
const int   LABEL_FRAMES   = FRAMES_PER_SEC * 5;  // a label is replaced this often (or on a verdict change)
const int   HOLD_LOG_FRAMES = FRAMES_PER_SEC * 5;  // one HOLD line per lead unit this often
const int   WALK_RESEND    = FRAMES_PER_SEC * 2;  // a walking-in squad's move is sent again this often ...
const float WALK_NEW_GOAL  = 128.f;  // ... or when the cluster's centre moved this far
const int   HEALTH_FRAMES  = FRAMES_PER_SEC;  // a unit's health is read again this often (sooner when hit)
const float MIN_SPEED      = 1.f;   // elmos per second
const float NO_THEIRS      = 0.01f; // theirs below this: nothing to fear (ratio NO_THEIRS_RATIO)
const float NO_THEIRS_RATIO = 99.f;
const float CIRCLE_MARGIN  = 64.f;  // the debug circle runs this far outside the farthest member
const int   CIRCLE_SEGMENTS = 24;

// A walk's end: the unit follows its squad's path again, if it has one. A unit that joined the squad since its last
// path (one back from a cluster too) has a travel action with no path yet, which must not run (ITravelAction reads the
// path): it waits for its squad's next orders
void ResumeSquadPath(CCircuitUnit* unit)
{
	ITravelAction* travel = unit->GetTravelAct();
	if ((travel != nullptr) && (travel->GetPath() != nullptr) && !travel->GetPath()->posPath.empty()) {
		travel->StateActivate();
	}
}
}  // namespace

const char* CClusterPlanner::FleeCheckName(FleeCheck v)
{
	static const char* names[] = {"ratio", "raid", "either"};
	return names[static_cast<size_t>(v)];
}

const char* CClusterPlanner::FallBackName(FallBack v)
{
	static const char* names[] = {"group", "release", "raid"};
	return names[static_cast<size_t>(v)];
}

CClusterPlanner::CClusterPlanner(CCircuitAI* circuit, const SConfig& cfg)
		: circuit(circuit)
		, cfg(cfg)
{
}

CClusterPlanner::~CClusterPlanner()
{
}

/*
 * Events
 */

void CClusterPlanner::OnUnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker)
{
	if (!cfg.isEnabled) {
		return;
	}
	healths.erase(unit->GetId());  // read again
	// An aircraft's hit draws no units together and holds no fall back (clusters are ground fights)
	if ((attacker != nullptr) && (attacker->GetCircuitDef() != nullptr) && attacker->GetCircuitDef()->IsAbleToFly()) {
		return;
	}
	const int frame = circuit->GetLastFrame();
	SHit& h = hits[unit->GetId()];
	const bool isFirst = (h.frame < 0) || (frame - h.frame > HIT_FRAMES);
	h.frame = frame;
	if (attacker == nullptr) {
		h.fogFrame = frame;
	} else {
		h.by = attacker->GetId();
		h.byFrame = frame;
	}
	// A member's first hit (none in the last HIT_FRAMES): its cluster acts at the next poll. The hits of a fight it is
	// in already wait for its own update (and every pass judges them)
	// A raid group (raid mode) sees to its own hits
	CCluster* cluster = isFirst ? ClusterOf(unit->GetTask()) : nullptr;
	if ((cluster != nullptr) && !cluster->IsRaidMode()) {
		cluster->GetView().isUpdateDue = true;
	}
}

void CClusterPlanner::OnFallBackIdle(CCircuitUnit* unit)
{
	idleMarks.insert(unit->GetId());
}

void CClusterPlanner::OnUnitDestroyed(CCircuitUnit* unit)
{
	if (!cfg.isEnabled) {
		return;
	}
	const ICoreUnit::Id id = unit->GetId();
	hits.erase(id);
	wasNear.erase(id);
	fled.erase(id);
	healths.erase(id);
	idleChecks.erase(id);
	idleMarks.erase(id);
	EndLoan(unit);
}

void CClusterPlanner::OnTaskEnd(IFighterTask* task)
{
	if (!cfg.isEnabled) {
		return;
	}
	CCluster* cluster = ClusterOf(task);
	if (cluster != nullptr) {
		// Units still in it (they go to the idle task, then a new task): their loans end. None after a mode change
		// (StartRaid, StopRaid moved them first)
		for (CCircuitUnit* unit : task->GetAssignees()) {
			EndLoan(unit);
		}
		// Its cluster ends with the task holding its units (EndCluster, or from outside the planner); a mode change's
		// old task leaves it on
		if ((cluster->GetTask() != task) || (clusters.erase(cluster) == 0)) {
			return;
		}
		ClearDraw(cluster);
		pending.erase(std::remove(pending.begin(), pending.end(), cluster), pending.end());
		// No live cluster names it as where it falls back to (its address may be a new cluster's soon)
		for (CCluster* other : clusters) {
			if (other->GetView().fallbackTo == cluster) {
				other->GetView().fallbackTo = nullptr;
			}
		}
		for (auto it = walkIns.begin(); it != walkIns.end();) {
			if (it->second.cluster == cluster) {
				for (CCircuitUnit* unit : it->first->GetAssignees()) {
					ResumeSquadPath(unit);  // the rest at its squad's next update
				}
				it = walkIns.erase(it);
			} else {
				++it;
			}
		}
		return;
	}
	// A squad: its loans come back through a new task
	for (auto& kv : loans) {
		if (kv.second.prior == task) {
			kv.second.prior = nullptr;
		}
	}
	walkIns.erase(task);
}

void CClusterPlanner::OnClusterLeave(CCluster* cluster, CCircuitUnit* unit)
{
	if (isPlannerOp) {
		return;
	}
	// A retreat, a death, a player's order: its loan ends; after repair it gets a new task the usual way
	EndLoan(unit);
	cluster->GetView().isUpdateDue = true;
}

bool CClusterPlanner::IsPaused(const IUnitTask* task) const
{
	if (!cfg.isEnabled || (task->GetType() != IUnitTask::Type::FIGHTER)) {
		return false;
	}
	const IFighterTask* fighter = static_cast<const IFighterTask*>(task);
	if (fighter->GetFightType() == IFighterTask::FightType::CLUSTER) {
		return fighter->GetAssignees().empty();  // its last unit gone (a death, a retreat): the planner ends it next pass
	}
	return fighter->IsDormant() || (walkIns.find(fighter) != walkIns.end());
}

bool CClusterPlanner::IsLentFrom(const CCircuitUnit* unit, IFighterTask::FightType type) const
{
	if (loans.empty()) {
		return false;
	}
	auto it = loans.find(const_cast<CCircuitUnit*>(unit));
	return (it != loans.end()) && (it->second.type == type);
}

/*
 * The pass
 */

void CClusterPlanner::Update()
{
	if (!cfg.isEnabled) {
		return;
	}
	const int frame = circuit->GetLastFrame();
	if (frame >= passFrame + PASS_FRAMES) {
		passFrame = frame;
		Pass();
	}
	RunPending(frame);
	if (frame >= logFrame + FRAMES_PER_SEC * 60) {
		logFrame = frame;
		Log();
	}
}

void CClusterPlanner::Pass()
{
	SCOPED_TIME(circuit, __PRETTY_FUNCTION__);
	const int frame = circuit->GetLastFrame();
	for (auto it = hits.begin(); it != hits.end();) {
		it = (frame - it->second.frame > HIT_FRAMES) ? hits.erase(it) : std::next(it);
	}
	for (auto it = fled.begin(); it != fled.end();) {
		it = (frame - it->second.frame > GetHorizonFrames()) ? fled.erase(it) : std::next(it);
	}
	for (auto it = ignores.begin(); it != ignores.end();) {
		it = (frame >= it->second.until) ? ignores.erase(it) : std::next(it);
	}
	for (auto it = stuckUntil.begin(); it != stuckUntil.end();) {
		it = (frame >= it->second) ? stuckUntil.erase(it) : std::next(it);
	}
	for (auto it = moveChecks.begin(); it != moveChecks.end();) {  // a live member's check is never this old (IsStuck)
		it = (frame - it->second.frame > STUCK_FRAMES * 2) ? moveChecks.erase(it) : std::next(it);
	}
	for (auto it = idleChecks.begin(); it != idleChecks.end();) {  // nor this one (IsIdleInFallBack)
		it = (frame - it->second.frame > IDLE_FRAMES * 2) ? idleChecks.erase(it) : std::next(it);
	}

	GatherFoes(frame);
	GatherMates(frame);
	idleMarks.clear();  // read by the members' checks (IsStuck); the rest left their clusters
	if (mates.empty() && clusters.empty()) {
		return;
	}
	// Near now, read against last pass's set (3 s to stop being near), then that set replaced
	std::set<ICoreUnit::Id> nowNear;
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	for (SMate& m : mates) {
		m.isNear = !m.isStuck && !m.isAway && IsNearAny(m, frame);
		// A commander on its jobs counts only if it can join (the commander-attack gates), checked only when near
		if (m.isNear && m.isComm && (m.cluster == nullptr) && !builderMgr->IsSetPieceFree(m.unit, false)) {
			m.isNear = false;
		}
		if (m.isNear) {
			nowNear.insert(m.unit->GetId());
		}
	}
	wasNear.swap(nowNear);
	BuildComps(frame);
	AddEscorts();
	MatchComps();

	// Members that are in no candidate any more go back to their squads (a straggler, or the cluster's end). Members
	// of another candidate move with its lending below
	std::vector<CCluster*> alive(clusters.begin(), clusters.end());
	for (CCluster* cluster : alive) {
		const std::set<CCircuitUnit*> members = cluster->GetMembers();  // copy: releases change it
		for (CCircuitUnit* unit : members) {
			auto mit = mateIdx.find(unit);
			if ((mit == mateIdx.end()) || (mates[mit->second].comp < 0)) {
				Release(unit, cluster, frame);
			}
		}
	}

	// Judge each candidate, lend or release
	for (size_t c = 0; c < comps.size(); ++c) {
		SComp& comp = comps[c];
		CCluster* cluster = comp.cluster;
		if ((cluster == nullptr) && !cfg.isOneSquad && IsOneSquad(comp.mates)) {
			continue;  // one squad's contact: it fights as itself (its own engage, flee and cornered logic)
		}
		SJudge j;
		Judge(comp.mates, cluster, frame, j);
		// Raid mode: raiders and scouts only (escorts aside), off our ground; or a fall back as a raid group (fall_back
		// raid). The cluster's units are a raid group's (CClusterRaidTask), whose own rules decide its targets, engage and
		// escape; the planner only picks its members, and releases them once none is near an enemy or it hunts nothing
		// for release_sec (UpdateRaid)
		const bool isRaidOnly = IsRaidOnly(comp.mates);
		if (cluster == nullptr) {
			if (isRaidOnly && IsRaidModeGround(j, false)) {
				cluster = NewCluster(comp.mates, true, frame);
				comp.cluster = cluster;
				cluster->GetView().nearFrame = frame;
				++cntFormed;
				UpdateRaid(cluster, comp, j, frame);
				LogVerdict(cluster, "formed", frame);
				continue;
			}
			// A new contact: its lines from where its fight point is; nobody is lent on HOLD. It goes by the ratio
			// (flee_check needs a task's units)
			CCluster::SView probe;
			ChooseLines(probe, j, comp.mates, frame);
			probe.isCautious = IsCautious(comp.mates, frame, &probe.fled);
			scratchFlee = SFleeState();  // this contact's evaluation, if DecideFlee makes one
			Verdict verdict = Decide(probe, j, Verdict::HOLD);
			if ((verdict != Verdict::FIGHT) && IsFleeOn()) {
				verdict = DecideFlee(probe, j, comp.mates, nullptr, Verdict::HOLD, frame);
			}
			if (verdict == Verdict::HOLD) {
				++cntHolds;
				HoldTargets(comp.mates, j.reach, frame);
				LogHold(comp, j, frame, "hold");
				continue;
			}
			if (verdict == Verdict::FALL_BACK) {
				// Cornered from the start: none formed, each squad uses its own escape or cornered logic
				std::vector<ICoreUnit::Id> catchers;
				if (PickFallBack(probe, nullptr, comp.mates, j, Verdict::HOLD, frame, catchers)) {
					++cntCornered;
					LogHold(comp, j, frame, "cornered");
					continue;
				}
				// flee_check raid: only the raid check falls back, and it needs a task's units. Not cornered, a new contact
				// below the line holds (its squads' own escapes see to it); else a cluster released on HOLD would form again
				// at once as a fall back by the ratio
				if (cfg.fleeCheck == FleeCheck::RAID) {
					++cntHolds;
					HoldTargets(comp.mates, j.reach, frame);
					LogHold(comp, j, frame, "hold");
					continue;
				}
				// Nothing about to fire on it: no fall back to make, its squads see to it (as a HOLD)
				if (!IsUnderFire(comp.mates, j)) {
					++cntClear;
					HoldTargets(comp.mates, j.reach, frame);
					LogHold(comp, j, frame, "fall back, clear");
					continue;
				}
				// fall_back release: none formed, its squads fall back on their own, holding those enemies as fled from
				if (cfg.fallBack == FallBack::RELEASE) {
					++cntFallRelease;
					RecordFlee(comp.mates, j, frame);
					HoldTargets(comp.mates, j.reach, frame);
					LogHold(comp, j, frame, "fall back, released");
					continue;
				}
			}
			// fall_back raid: raiders and scouts only fall back as a raid group; any other cluster as a group
			const bool isRaidEscape = (verdict == Verdict::FALL_BACK) && (cfg.fallBack == FallBack::RAID) && isRaidOnly;
			cluster = NewCluster(comp.mates, isRaidEscape, frame);
			comp.cluster = cluster;
			CCluster::SView& view = cluster->GetView();
			view.startLine = probe.startLine;
			view.keepLine = probe.keepLine;
			view.isRaidGround = probe.isRaidGround;
			view.isCautious = probe.isCautious;
			view.nearFrame = frame;
			++cntFormed;
			if (isRaidEscape) {
				// A raid group from the start, its escape first
				view.isRaidFallBack = true;
				++cntFallBacks;
				RecordFlee(comp.mates, j, frame);
				UpdateRaid(cluster, comp, j, frame);
				LogVerdict(cluster, "formed, falling back", frame);
				continue;
			}
			view.fled = probe.fled;
			view.fallbackPos = probe.fallbackPos;
			view.fallbackTo = probe.fallbackTo;
			view.targetFrame = frame;  // release_sec to pick its first target
			cluster->GetAttack()->UseClusterFleeState() = scratchFlee;  // the evaluation it formed with
			ApplyJudge(cluster, j, verdict, comp.mates, frame);
			for (size_t i : comp.mates) {
				Lend(mates[i], cluster, frame);
			}
			LogVerdict(cluster, "formed", frame);
			pending.push_back(cluster);
			continue;
		}

		CCluster::SView& view = cluster->GetView();
		if (comp.hasSeed) {
			view.nearFrame = frame;
		}
		// Into raid mode or out of it: its units move to a new raid group, or back to a new cluster attack. Out: judged
		// afresh, its lines chosen now (StopRaid: a raid group hunting a target keeps fighting at the keep line). Only
		// raiders and scouts: any other unit joining makes it a cluster attack at once. A fall back as a raid group stays
		// one on our ground too; with fall_back raid, so does a raid group that reaches it running from a fight (as a
		// cluster attack it would only fall back as a raid group again, its escape begun anew)
		if (isRaidOnly && cluster->IsRaidMode() && !view.isRaidFallBack && (cfg.fallBack == FallBack::RAID)
			&& cluster->GetRaid()->IsEscaping(frame) && !IsRaidModeGround(j, true))
		{
			view.isRaidFallBack = true;
		}
		const bool isRaid = isRaidOnly
				&& ((cluster->IsRaidMode() && view.isRaidFallBack) || IsRaidModeGround(j, cluster->IsRaidMode()));
		if (isRaid && !cluster->IsRaidMode()) {
			StartRaid(cluster, comp.mates, frame);
		} else if (!isRaid && cluster->IsRaidMode()) {
			StopRaid(cluster, frame);
			ChooseLines(view, j, comp.mates, frame);
		}
		if (isRaid) {
			UpdateRaid(cluster, comp, j, frame);
			continue;
		}
		view.isCautious = IsCautious(comp.mates, frame, &view.fled);
		const Verdict prev = view.verdict;
		// A target now (its last update picked one), or a fall back under way: not idle
		if ((cluster->GetTarget() != nullptr) || (prev != Verdict::FIGHT)) {
			view.targetFrame = frame;
		}
		Verdict verdict = Decide(view, j, prev);
		if ((verdict != Verdict::FIGHT) && IsFleeOn()) {
			verdict = DecideFlee(view, j, comp.mates, cluster, prev, frame);
		}
		// flee_check raid or either: the raid group's escape check on its units makes it fall back. isHeldBack: raid, and
		// only the ratio's verdict falls back: it holds instead (released), unless cornered. No check made (a commander in
		// it): the ratio's verdict stands
		bool isHeldBack = false;
		if (cfg.fleeCheck != FleeCheck::RATIO) {
			bool isChecked = false;
			if (IsRaidFleeDanger(cluster, comp.mates, j, frame, isChecked)) {
				verdict = Verdict::FALL_BACK;
			} else if (isChecked && (cfg.fleeCheck == FleeCheck::RAID)) {
				// Its fall back ends once the check clears: released as out of threat (its squads hold those enemies as
				// fled from), never straight back in. The ratio leaves out a turret beside the fight that the check counts,
				// so turning back on the ratio would walk it into the same danger again
				if (prev == Verdict::FALL_BACK) {
					Disband(cluster, Ending::CLEAR, comp.mates, j.reach, frame);
					continue;
				}
				isHeldBack = (verdict == Verdict::FALL_BACK);
			}
		}
		// Fighting with nothing to pick for release_sec (every enemy near is a runner, out of reach, held, or one most
		// of it can't hit): no fight to make here
		if ((verdict == Verdict::FIGHT) && (prev == Verdict::FIGHT)
			&& (frame - view.targetFrame > std::max(static_cast<int>(cfg.releaseSec * FRAMES_PER_SEC), PASS_FRAMES)))
		{
			Disband(cluster, Ending::NO_TARGET, comp.mates, j.reach, frame);
			continue;
		}
		if (verdict == Verdict::FALL_BACK) {
			// Cornered (its fall back point can't be reached before faster enemies catch it): released at once, before
			// any newcomer is lent; those enemies (in reach, or catching it) included
			std::vector<ICoreUnit::Id> catchers;
			if (PickFallBack(view, cluster, comp.mates, j, prev, frame, catchers)) {
				for (ICoreUnit::Id id : j.reach) {
					if (std::find(catchers.begin(), catchers.end(), id) == catchers.end()) {
						catchers.push_back(id);
					}
				}
				Disband(cluster, Ending::CORNERED, comp.mates, catchers, frame);
				continue;
			}
			if (isHeldBack) {
				Disband(cluster, Ending::HOLD, comp.mates, j.reach, frame);
				continue;
			}
			// Out of immediate threat (no enemy that can fight within its range + CLEAR_SEC of its walk of a member, no
			// hit lately): released, its squads take it from here
			if (!IsUnderFire(comp.mates, j)) {
				if (prev != Verdict::FALL_BACK) {
					RecordFlee(comp.mates, j, frame);  // a fall back all the same: passed on as one (PassFledOn)
				}
				Disband(cluster, Ending::CLEAR, comp.mates, j.reach, frame);
				continue;
			}
			if (cfg.fallBack == FallBack::RELEASE) {
				if (prev != Verdict::FALL_BACK) {
					RecordFlee(comp.mates, j, frame);
				}
				Disband(cluster, Ending::FELL_BACK, comp.mates, j.reach, frame);
				continue;
			}
			if ((cfg.fallBack == FallBack::RAID) && isRaidOnly) {
				// Raiders and scouts only: a raid group from now on (its escape, then its own engage rules), until released
				// (UpdateRaid) or another kind of unit joins. Any other cluster falls back as a group
				++cntFallBacks;
				RecordFlee(comp.mates, j, frame);
				view.isRaidFallBack = true;
				StartRaid(cluster, comp.mates, frame);
				UpdateRaid(cluster, comp, j, frame);
				LogVerdict(cluster, "FALL BACK: as a raid group", frame);
				continue;
			}
		}
		if (verdict == Verdict::HOLD) {
			Disband(cluster, Ending::HOLD, comp.mates, j.reach, frame);
			continue;
		}
		// Lend the newcomers, move members of other clusters in (a merge)
		for (size_t i : comp.mates) {
			Lend(mates[i], cluster, frame);
		}
		ApplyJudge(cluster, j, verdict, comp.mates, frame);
	}

	// Members whose candidate went to no cluster of theirs: the weaker part of a split that holds, is cornered or is one
	// squad's, or members of another cluster in a candidate released above. Left in their cluster they'd fight on its
	// verdict, unjudged: back to their squads
	for (const SMate& m : mates) {
		if ((m.cluster == nullptr) || (m.comp < 0) || (comps[m.comp].cluster == m.cluster)
			|| (clusters.find(m.cluster) == clusters.end()) || (m.unit->GetTask() != m.cluster->GetTask()))
		{
			continue;
		}
		Release(m.unit, m.cluster, frame);
	}

	// Clusters no candidate kept (merged into another, or released above): end them
	alive.assign(clusters.begin(), clusters.end());
	for (CCluster* cluster : alive) {
		if (cluster->GetMembers().empty()) {
			EndCluster(cluster);
		}
	}

	// Two clusters falling back to each other: the stronger holds its ground, the weaker goes to it
	for (CCluster* a : clusters) {
		CCluster::SView& va = a->GetView();
		if ((va.verdict != Verdict::FALL_BACK) || (va.fallbackTo == nullptr)) {
			continue;
		}
		for (CCluster* b : clusters) {
			const CCluster::SView& vb = b->GetView();
			if ((b == va.fallbackTo) && (vb.fallbackTo == a) && (va.ours >= vb.ours)) {
				va.fallbackPos = va.centre;
				va.fallbackTo = nullptr;
			}
		}
	}

	UpdateWalkIns(frame);

	// The polls: act now on a verdict change, a lost target, a member's first hit (a raid group: its own updates)
	for (CCluster* cluster : clusters) {
		CCluster::SView& view = cluster->GetView();
		if (cluster->IsRaidMode()) {
			Draw(cluster, frame, false);
			continue;
		}
		if ((view.verdict == Verdict::FIGHT) && (cluster->GetTarget() != nullptr)
			&& (std::find(view.reach.begin(), view.reach.end(), cluster->GetTarget()->GetId()) == view.reach.end()))
		{
			view.isUpdateDue = true;  // its target left reach
		}
		if ((view.verdict == Verdict::FIGHT) && (cluster->GetTarget() == nullptr) && !view.reach.empty()) {
			view.isUpdateDue = true;  // its target died
		}
		if (view.isUpdateDue && (std::find(pending.begin(), pending.end(), cluster) == pending.end())) {
			pending.push_back(cluster);
		}
		Draw(cluster, frame, false);
	}
}

int CClusterPlanner::GetHorizonFrames() const
{
	return static_cast<int>(cfg.horizonSec * FRAMES_PER_SEC);
}

float CClusterPlanner::GetWeight(float sec) const
{
	if (sec <= FULL_SEC) {
		return 1.f;
	}
	if (sec >= cfg.horizonSec) {
		return 0.f;
	}
	return (cfg.horizonSec - sec) / (cfg.horizonSec - FULL_SEC);
}

bool CClusterPlanner::IsFleeOn() const
{
	const CFleeReach* fleeReach = circuit->GetMilitaryManager()->GetFleeReach();
	return fleeReach->IsOn() && fleeReach->IsActive(IFighterTask::FightType::CLUSTER);
}

void CClusterPlanner::GatherFoes(int frame)
{
	foes.clear();
	const CRaidDefence::SConfig& rdCfg = circuit->GetMilitaryManager()->GetRaidDefence()->GetConfig();
	const CCircuitDef* blipDef = rdCfg.blipDef;
	const float sqBlipSpeed = SQUARE(rdCfg.blipSpeed / FRAMES_PER_SEC);
	const int horizonFrames = GetHorizonFrames();
	for (const auto& kv : circuit->GetEnemyInfos()) {
		CEnemyInfo* enemy = kv.second;
		const CEnemyUnit* data = enemy->GetData();
		if (data->IsDead() || enemy->IsBeingBuilt() || enemy->IsParalyzed() || enemy->IsDisarmed()) {
			continue;
		}
		const AIFloat3& pos = enemy->GetPos();
		CCircuitDef* edef = enemy->GetCircuitDef();
		if (enemy->IsHidden()) {
			// Our units looked and it's gone; but a unit that can dive, last seen in water, counts on for the horizon
			if ((edef == nullptr) || !(edef->IsSubmarine() || edef->IsAmphibious()) || (pos.y >= 0.f)
				|| (frame - data->GetLastSeen() > horizonFrames))
			{
				continue;
			}
		}
		const CCircuitDef* def = edef;
		float threat = enemy->GetThreat();
		if (def == nullptr) {
			// An unknown blip: valued as raid defence values a fast one (blip_as); a slow one is no fighter
			if ((blipDef == nullptr) || !enemy->IsInRadarOrLOS() || (enemy->GetVel().SqLength2D() < sqBlipSpeed)) {
				continue;
			}
			def = blipDef;
			threat = blipDef->GetThreat();
		}
		SFoe f;
		f.info = enemy;
		f.id = enemy->GetId();
		f.pos = pos;
		f.speed = std::max(def->GetSpeed(), 0.f);
		// Against our included units (ground, hover, ships, amphibians): its anti-air range is none of their concern
		f.range = def->GetGroundRange();
		// Our included units are ground units: an enemy that only shoots aircraft is no threat to them (anti-air)
		f.threat = (def->HasAntiLand() || def->HasAntiWater()) ? std::max(threat, 0.f) : 0.f;
		f.rangeType = static_cast<int>(CCircuitDef::GetRangeType(edef, pos));
		f.isMobile = def->IsMobile();
		f.isFlier = def->IsAbleToFly();
		const bool isArmed = def->IsAttacker() && (f.threat > 0.f);
		// An aircraft forms, holds or chases off no cluster (a ground fight): its range and speed would draw units
		// together wherever it flies. Its threat still counts in the ratio (GetTheirsAt)
		f.isNearSource = f.isMobile && !f.isFlier && isArmed && enemy->IsInRadarOrLOS() && !enemy->IsHidden();
		f.isAirThreat = f.isFlier && isArmed && enemy->IsInRadarOrLOS() && !enemy->IsHidden();
		f.isRaider = def->IsRaiderOrScout();
		f.isTurret = !f.isMobile && isArmed;
		foes.push_back(f);
	}
}

bool CClusterPlanner::IsIncludedTask(const IFighterTask* task) const
{
	if (task->IsDead()) {
		return false;
	}
	switch (task->GetFightType()) {
		case IFighterTask::FightType::SCOUT:
		case IFighterTask::FightType::RAID:
		case IFighterTask::FightType::RAID_DEFEND:
		case IFighterTask::FightType::ATTACK:
		case IFighterTask::FightType::DEFEND:
		case IFighterTask::FightType::GUARD:
		case IFighterTask::FightType::SUPPORT:  // escorts only (AddEscorts)
		case IFighterTask::FightType::AA:  // anti-air, while enemy aircraft threaten a candidate (AddEscorts)
			break;
		default:
			return false;
	}
	// A set piece released onto its target: that fight is already coordinated
	return !circuit->GetMilitaryManager()->GetSetPiece()->IsReleasedOnTarget(task);
}

float CClusterPlanner::GetHealth(CCircuitUnit* unit, int frame)
{
	SHealth& h = healths[unit->GetId()];
	if (frame >= h.frame + HEALTH_FRAMES) {
		h.frame = frame;
		h.share = utils::clamp(unit->GetHealthPercent(), 0.f, 1.f);
		// A shielded unit's shield is part of its health (quota.attack_shield_flee's idea): a Thug, Felon or Aspis ball
		// with its shields down counts for less, so the cluster neither starts nor keeps a fight on empty shields
		const CCircuitDef* cdef = unit->GetCircuitDef();
		const float maxShield = cdef->GetMaxShield();
		const float maxHealth = cdef->GetHealth();
		if (unit->HasShield() && (maxShield > 0.f) && (maxHealth > 0.f)) {
			const float shield = utils::clamp(unit->GetShieldPower(), 0.f, maxShield);
			h.share = (h.share * maxHealth + shield) / (maxHealth + maxShield);
		}
	}
	return h.share;
}

void CClusterPlanner::GatherMates(int frame)
{
	mates.clear();
	mateIdx.clear();
	allies.clear();
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	const CSetPiece* setPiece = militaryMgr->GetSetPiece();
	// Allies: a fight of our own beside us under its own orders, counted as ours
	auto addAllies = [&](const IFighterTask* task) {
		for (CCircuitUnit* unit : task->GetAssignees()) {
			const CCircuitDef* cdef = unit->GetCircuitDef();
			if (!cdef->IsAbleToFly()) {
				allies.push_back({unit->GetPos(frame), std::max(cdef->GetSpeed(), MIN_SPEED),
						std::max(unit->GetFireRange(CCircuitDef::RangeType::LAND), unit->GetFireRange(CCircuitDef::RangeType::WATER)),
						cdef->GetPower() * sqrtf(GetHealth(unit, frame)), cdef->GetRaidThrMod()});
			}
		}
	};
	auto add = [&](CCircuitUnit* unit, IFighterTask* task) {
		CCircuitDef* cdef = unit->GetCircuitDef();
		if (cdef->IsAbleToFly() || (unit->GetArea() == nullptr)) {
			return;
		}
		SMate m;
		m.unit = unit;
		m.task = task;
		m.cluster = ClusterOf(task);
		m.pos = unit->GetPos(frame);
		m.speed = std::max(cdef->GetSpeed(), MIN_SPEED);
		m.range = std::max(unit->GetFireRange(CCircuitDef::RangeType::LAND), unit->GetFireRange(CCircuitDef::RangeType::WATER));
		for (int t = 0; t < 3; ++t) {
			m.ranges[t] = unit->GetFireRange(static_cast<CCircuitDef::RangeType>(t));
		}
		m.power = unit->IsDisarmed(frame) ? 0.f : cdef->GetPower() * sqrtf(GetHealth(unit, frame));
		m.raidMod = cdef->GetRaidThrMod();
		m.isComm = cdef->IsRoleComm();
		m.isEscort = !m.isComm && (!IFighterTask::IsArmedUnit(cdef) || IFighterTask::IsAntiAirOnly(cdef));
		m.isAA = !m.isComm && IFighterTask::IsArmedUnit(cdef) && IFighterTask::IsAntiAirOnly(cdef);
		m.isNear = false;
		m.comp = -1;
		m.isStuck = IsStuck(m, frame);
		m.isSetPiece = (m.cluster == nullptr) && (task != nullptr) && setPiece->Has(task);
		m.isAway = IsAwayFromHome(m, frame);
		mateIdx[unit] = mates.size();
		mates.push_back(m);
	};
	for (IFighterTask::FightType type : {IFighterTask::FightType::SCOUT, IFighterTask::FightType::RAID,
		IFighterTask::FightType::RAID_DEFEND, IFighterTask::FightType::ATTACK, IFighterTask::FightType::DEFEND,
		IFighterTask::FightType::GUARD, IFighterTask::FightType::SUPPORT, IFighterTask::FightType::AA,
		IFighterTask::FightType::CLUSTER})
	{
		for (IFighterTask* task : militaryMgr->GetTasks(type)) {
			if (task->IsDead()) {
				continue;
			}
			if ((type != IFighterTask::FightType::CLUSTER) && !IsIncludedTask(task)) {
				if (setPiece->IsReleasedOnTarget(task)) {
					addAllies(task);  // a set piece on its target: that fight is its own, and ours
				}
				continue;
			}
			for (CCircuitUnit* unit : task->GetAssignees()) {
				if ((type == IFighterTask::FightType::SUPPORT) && IFighterTask::IsArmedUnit(unit->GetCircuitDef())) {
					continue;
				}
				add(unit, task);
			}
		}
	}
	// Commander attacks (off the group lists): the commander and the units that joined it
	for (const IFighterTask* task : militaryMgr->GetCommAttacks()) {
		if (!task->IsDead()) {
			addAllies(task);
		}
	}
	// Our finished turrets (counted as ours) and our commanders, found again every second
	if (frame >= turretFrame + FRAMES_PER_SEC) {
		turretFrame = frame;
		turrets.clear();
		aaTurrets.clear();
		commIds.clear();
		for (const auto& kv : circuit->GetTeamUnits()) {
			CCircuitUnit* unit = kv.second;
			CCircuitDef* cdef = unit->GetCircuitDef();
			if (cdef->IsRoleComm()) {
				commIds.push_back(unit->GetId());
				continue;
			}
			// A turret counts with its range against ground. An anti-air one only against their aircraft (no fallback
			// point)
			if (!cdef->IsMobile() && IFighterTask::IsStaticDefence(cdef) && cdef->IsAttacker()
				&& !unit->GetUnit()->IsBeingBuilt())
			{
				if (cdef->HasAntiLand() || cdef->HasAntiWater()) {
					turrets.push_back({unit->GetPos(frame), 0.f, cdef->GetGroundRange(), cdef->GetPower(),
							cdef->GetRaidThrMod()});
				} else if (cdef->HasAntiAir()) {
					aaTurrets.push_back({unit->GetPos(frame), 0.f, cdef->GetMaxRange(CCircuitDef::RangeType::AIR),
							cdef->GetPower(), 1.f});
				}
			}
		}
	}
	// Our commanders on their jobs (by their gates, never pulled in by distance). In a commander attack: counted above;
	// in a cluster: gathered with its members
	for (ICoreUnit::Id id : commIds) {
		CCircuitUnit* unit = circuit->GetTeamUnit(id);  // nullptr: gone since the scan (its id may be another's later)
		IUnitTask* task = ((unit != nullptr) && unit->GetCircuitDef()->IsRoleComm()) ? unit->GetTask() : nullptr;
		if ((task != nullptr)
			&& ((task->GetType() == IUnitTask::Type::BUILDER) || (task->GetType() == IUnitTask::Type::IDLE)))
		{
			add(unit, nullptr);
		}
	}
}

bool CClusterPlanner::IsNearAny(const SMate& m, int frame) const
{
	if (m.isEscort) {
		return false;  // escorts follow their squads
	}
	const SIgnore* ign = GetIgnore(m.unit, frame);
	// Waiting for a set piece: its target's members are the set piece's (its points, step backs, rushes), not a
	// cluster's. Another enemy near pulls it in (it leaves the set piece: OnClusterLend)
	const CSetPiece* setPiece = m.isSetPiece ? circuit->GetMilitaryManager()->GetSetPiece() : nullptr;
	auto hit = hits.find(m.unit->GetId());
	if ((hit != hits.end()) && (frame - hit->second.frame <= HIT_FRAMES)
		&& ((ign == nullptr) || ((hit->second.by < 0) ? !ign->isStrict : !IsIgnored(ign, hit->second.by)))
		&& ((setPiece == nullptr) || (hit->second.by < 0) || !setPiece->IsMember(hit->second.by)))
	{
		return true;
	}
	const float sec = (wasNear.find(m.unit->GetId()) != wasNear.end()) ? NEAR_OUT_SEC : NEAR_IN_SEC;
	for (const SFoe& f : foes) {
		if (!f.isNearSource || ((setPiece != nullptr) && setPiece->IsMember(f.id))) {
			continue;
		}
		// The commander: an enemy that can hit it, within that enemy's weapon range of it (not its own, and no travel
		// time); never pulled in by distance. Released so twice for want of a target: not even then
		if (m.isComm) {
			if ((f.range > 0.f) && (m.pos.SqDistance2D(f.pos) <= SQUARE(f.range))
				&& ((ign == nullptr) || !ign->isStrict || !IsIgnored(ign, f.id)))
			{
				return true;
			}
			continue;
		}
		// Released for want of a target: one of those enemies only within its weapon range (a real contact). Released
		// so twice: not even then
		if ((ign != nullptr) && IsIgnored(ign, f.id)
			&& (ign->isStrict || (m.pos.SqDistance2D(f.pos) > SQUARE(m.ranges[f.rangeType]))))
		{
			continue;
		}
		if ((m.ranges[f.rangeType] <= 0.f)
			|| !CClusterAttackTask::CanGoAfter(m.unit->GetCircuitDef(), f.info->GetCircuitDef()))
		{
			continue;  // it can't hit that one or may not go after it (a flier over a ground-only unit, a plane, a diver)
		}
		// Up to near_range: a long-range unit shooting from afar is in no close fight (it joins when close to others).
		// Not near one on ground its move type can't get within range of (a cliff top, across water): nothing to fight
		const float myRange = std::min(m.ranges[f.rangeType], cfg.nearRange);
		const float sqDist = m.pos.SqDistance2D(f.pos);
		const float reach = std::max(myRange, f.range) + sec * (m.speed + f.speed);
		if ((sqDist <= SQUARE(reach))
			&& circuit->GetTerrainManager()->CanMobileReachAt(m.unit->GetArea(), f.pos, m.ranges[f.rangeType]))
		{
			return true;
		}
	}
	return false;
}

const CClusterPlanner::SIgnore* CClusterPlanner::GetIgnore(const CCircuitUnit* unit, int frame) const
{
	auto it = ignores.find(unit->GetId());
	return ((it != ignores.end()) && (frame < it->second.until)) ? &it->second : nullptr;
}

bool CClusterPlanner::IsIgnored(const SIgnore* ign, ICoreUnit::Id enemyId)
{
	return std::find(ign->enemies.begin(), ign->enemies.end(), enemyId) != ign->enemies.end();
}

bool CClusterPlanner::IsAwayFromHome(const SMate& m, int frame) const
{
	if (cfg.isScoutHome && circuit->GetMilitaryManager()->IsScout(m.unit->GetCircuitDef())
		&& !CRaidTask::IsHomeGround(circuit, m.pos))
	{
		return true;
	}
	const IFighterTask* squad = m.task;
	if (m.cluster != nullptr) {
		auto it = loans.find(m.unit);
		squad = (it != loans.end()) ? it->second.prior : nullptr;
	}
	if ((squad == nullptr) || squad->IsDead()) {
		return false;
	}
	AIFloat3 home = -RgtVector;
	float radius = 0.f;
	switch (squad->GetFightType()) {
		case IFighterTask::FightType::RAID_DEFEND: {
			home = static_cast<const CRaidDefendTask*>(squad)->GetOrder().goal;  // invalid: where it stands
			radius = CRaidDefence::FIGHT_RADIUS;
		} break;
		case IFighterTask::FightType::DEFEND: {
			if (static_cast<const CDefendTask*>(squad)->IsSolo()) {
				const CRaidDefence* raidDefence = circuit->GetMilitaryManager()->GetRaidDefence();
				const CRaidDefence::SAnchor* anchor = raidDefence->FindAnchor(m.unit);
				if (anchor != nullptr) {
					home = anchor->spot;
					radius = (1.f + raidDefence->GetConfig().riotLeash) * m.unit->GetCircuitDef()->GetMaxRange();
				}
			}
		} break;
		case IFighterTask::FightType::GUARD: {
			CCircuitUnit* vip = circuit->GetTeamUnit(static_cast<const CFGuardTask*>(squad)->GetVipId());
			if (vip != nullptr) {
				home = vip->GetPos(frame);
				radius = GUARD_LEASH;
			}
		} break;
		default: break;
	}
	if (!utils::is_valid(home)) {
		return false;
	}
	if (m.cluster != nullptr) {
		radius *= KEEP_RADIUS;
	}
	return m.pos.SqDistance2D(home) > SQUARE(radius);
}

bool CClusterPlanner::IsStuck(const SMate& m, int frame)
{
	const ICoreUnit::Id id = m.unit->GetId();
	if (stuckUntil.find(id) != stuckUntil.end()) {
		return true;  // released as stuck lately (pruned in Pass)
	}
	if ((m.cluster == nullptr) || m.cluster->IsRaidMode()) {  // a raid group: its own stuck release
		moveChecks.erase(id);
		idleChecks.erase(id);
		idleMarks.erase(id);
		return false;
	}
	if (IsIdleInFallBack(m, frame)) {
		moveChecks.erase(id);
		idleChecks.erase(id);
		stuckUntil[id] = frame + IDLE_BAN_FRAMES;
		++cntIdle;
		circuit->DLOG("CLUSTER C%i: #%i idle while falling back, back to its squad", m.cluster->GetView().id, id);
		return true;
	}
	// Only while it walks one of the cluster's paths (approach, fall back): firing, kiting and spot moves
	// have the attack group's stall checks. Planted on purpose: not stuck (as the squads' regroup)
	ITravelAction* travel = m.unit->GetTravelAct();
	auto it = moveChecks.find(id);
	if ((travel == nullptr) || !travel->IsActive() || m.unit->IsPlanted() || (it == moveChecks.end())
		|| (m.pos.SqDistance2D(it->second.pos) > SQUARE(STUCK_DIST)))
	{
		moveChecks[id] = {m.pos, frame};
		return false;
	}
	if (frame - it->second.frame <= STUCK_FRAMES) {
		return false;
	}
	moveChecks.erase(it);
	stuckUntil[id] = frame + STUCK_BAN_FRAMES;
	++cntStuck;
	circuit->DLOG("CLUSTER C%i: #%i stuck, back to its squad", m.cluster->GetView().id, id);
	return true;
}

bool CClusterPlanner::IsIdleInFallBack(const SMate& m, int frame)
{
	const ICoreUnit::Id id = m.unit->GetId();
	const bool isMarked = (idleMarks.erase(id) > 0);  // the engine said idle since the last pass
	const CCluster::SView& view = m.cluster->GetView();
	if (view.verdict != Verdict::FALL_BACK) {
		idleChecks.erase(id);
		return false;
	}
	auto it = idleChecks.find(id);
	if ((it == idleChecks.end()) || (m.pos.SqDistance2D(it->second.pos) > SQUARE(IDLE_DIST))) {
		idleChecks[id] = {m.pos, frame};  // moving (or the first look): standing from now
		if (!isMarked) {
			return false;
		}
		it = idleChecks.find(id);
	}
	// Firing (its weapon reloading): it fights where it stands, not idle. Its paths and orders get the fall back's first
	// IDLE_FRAMES (a new fall back: units turn and set off)
	if ((m.unit->GetWeaponReloadLeft(frame) > 0) || (frame - view.verdictFrame < IDLE_FRAMES)) {
		return false;
	}
	// The engine's idle while walking a path is a step reached before the next order: not idle, unless it stands
	const ITravelAction* travel = m.unit->GetTravelAct();
	const bool isPathDone = (travel == nullptr) || !travel->IsActive();
	return (isMarked && isPathDone) || (frame - it->second.frame >= IDLE_FRAMES);
}

void CClusterPlanner::BuildComps(int frame)
{
	comps.clear();
	const size_t n = mates.size();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	const int releaseFrames = static_cast<int>(cfg.releaseSec * FRAMES_PER_SEC);
	// A cluster within its release time, or falling back, keeps its members as if they were near
	auto isKept = [&](const CCluster* cluster) {
		if (cluster == nullptr) {
			return false;
		}
		const CCluster::SView& view = cluster->GetView();
		return (view.verdict == Verdict::FALL_BACK) || (frame - view.nearFrame <= releaseFrames);
	};
	std::vector<size_t> seeds;
	for (size_t i = 0; i < n; ++i) {
		if (mates[i].isNear) {
			seeds.push_back(i);
		}
	}
	// Who may link: seeds, kept members, and units that could reach a seed within the horizon (never the commander nor
	// an escort by distance)
	std::vector<char> isEligible(n, 0);
	for (size_t i = 0; i < n; ++i) {
		const SMate& m = mates[i];
		if (m.isEscort || m.isStuck || m.isAway) {
			continue;  // a stuck or away member goes back to its squad below (in no candidate)
		}
		if (m.isSetPiece && !m.isNear) {
			continue;  // waiting for a set piece: only its own contact with another enemy pulls it in, not distance
		}
		if (m.isNear || isKept(m.cluster)) {
			isEligible[i] = 1;
			continue;
		}
		if (m.isComm) {
			continue;
		}
		for (size_t s : seeds) {
			const SMate& sm = mates[s];
			if (m.pos.SqDistance2D(sm.pos) <= SQUARE(cfg.horizonSec * (m.speed + sm.speed))) {
				isEligible[i] = 1;
				break;
			}
		}
	}
	std::vector<size_t> elig;
	for (size_t i = 0; i < n; ++i) {
		if (isEligible[i]) {
			elig.push_back(i);
		}
	}
	// Union-find over a pool: linked within join_sec at the combined speed (keep_sec within one cluster), on the same
	// move area both ways; everyone in a cluster that falls back stays together. Then each component of 2 units or more,
	// with a seed or a kept cluster's members, is held round its contact: the core of near units round its strongest
	// near unit (all of its units if none is near). Each unit within its leash of the core's strength-weighted centre
	// (join_sec of travel at its own speed + its range up to near_range) and max_radius; a member of the cluster that
	// holds most of the core, KEEP_RADIUS x both; a member of a cluster that falls back, KEEP_RADIUS x max_radius only.
	// A group spread over two contacts, or a chain across the map, is no one cluster: what falls outside goes into
	// outLeft, and makes its own next round
	std::vector<size_t> parent(n);
	auto find = [&parent](size_t x) {
		while (parent[x] != x) {
			parent[x] = parent[parent[x]];
			x = parent[x];
		}
		return x;
	};
	auto unite = [&](size_t a, size_t b) {
		a = find(a);
		b = find(b);
		if (a != b) {
			parent[b] = a;
		}
	};
	auto formComps = [&](const std::vector<size_t>& pool, std::vector<size_t>& outLeft) {
		for (size_t i : pool) {
			parent[i] = i;
		}
		for (size_t a = 0; a < pool.size(); ++a) {
			const SMate& ma = mates[pool[a]];
			for (size_t b = a + 1; b < pool.size(); ++b) {
				const SMate& mb = mates[pool[b]];
				const bool isSame = (ma.cluster != nullptr) && (ma.cluster == mb.cluster);
				if (isSame && (ma.cluster->GetView().verdict == Verdict::FALL_BACK)) {
					unite(pool[a], pool[b]);  // nobody leaves a cluster that falls back (but by max_radius)
					continue;
				}
				if (ma.isComm && mb.isComm) {
					continue;
				}
				const float sec = isSame ? cfg.keepSec : cfg.joinSec;
				if ((ma.pos.SqDistance2D(mb.pos) > SQUARE(sec * (ma.speed + mb.speed)))
					|| !terrainMgr->CanMoveToPos(ma.unit->GetArea(), mb.pos)
					|| !terrainMgr->CanMoveToPos(mb.unit->GetArea(), ma.pos))
				{
					continue;
				}
				unite(pool[a], pool[b]);
			}
		}
		std::map<size_t, size_t> rootComp;
		std::vector<std::vector<size_t>> groups;
		for (size_t i : pool) {
			const size_t root = find(i);
			auto it = rootComp.find(root);
			if (it == rootComp.end()) {
				it = rootComp.emplace(root, groups.size()).first;
				groups.emplace_back();
			}
			groups[it->second].push_back(i);
		}
		for (const std::vector<size_t>& group : groups) {
			if (group.size() < 2) {
				continue;
			}
			// The contact: the core round the near unit with the most near strength within CORE_SHARE x max_radius of it
			std::vector<size_t> cands;
			for (size_t i : group) {
				if (mates[i].isNear) {
					cands.push_back(i);
				}
			}
			if (cands.empty()) {
				cands = group;  // a kept cluster with nobody near (within its release time)
			}
			const float sqCore = SQUARE(cfg.maxRadius * CORE_SHARE);
			size_t best = cands.front();
			float bestPower = -1.f;
			for (size_t a : cands) {
				float power = 0.f;
				for (size_t b : cands) {
					if (mates[a].pos.SqDistance2D(mates[b].pos) <= sqCore) {
						power += mates[b].power + 0.1f;
					}
				}
				if (power > bestPower) {
					bestPower = power;
					best = a;
				}
			}
			AIFloat3 anchor(ZeroVector);
			float weight = 0.f;
			std::map<const CCluster*, float> coreBy;
			for (size_t b : cands) {
				if (mates[best].pos.SqDistance2D(mates[b].pos) <= sqCore) {
					const float w = mates[b].power + 0.1f;
					anchor += mates[b].pos * w;
					weight += w;
					coreBy[mates[b].cluster] += w;
				}
			}
			anchor /= weight;
			// The cluster holding most of the core: its members get the wider leash (they stay rather than flicker)
			const CCluster* owner = nullptr;
			float ownerW = 0.f;
			for (const auto& kv : coreBy) {
				if ((kv.first != nullptr) && (kv.second > ownerW)) {
					owner = kv.first;
					ownerW = kv.second;
				}
			}
			SComp comp;
			for (size_t i : group) {
				const SMate& m = mates[i];
				const bool isFallBack = (m.cluster != nullptr) && (m.cluster->GetView().verdict == Verdict::FALL_BACK);
				const bool isOwn = (m.cluster != nullptr) && (m.cluster == owner);
				float radius = cfg.maxRadius * ((isOwn || isFallBack) ? KEEP_RADIUS : 1.f);
				if (!isFallBack) {  // falling back, the fast ones string out ahead: they stay
					const float leash = cfg.joinSec * m.speed + std::min(m.range, cfg.nearRange);
					radius = std::min(radius, leash * (isOwn ? KEEP_RADIUS : 1.f));
				}
				if (m.pos.SqDistance2D(anchor) > SQUARE(radius)) {
					outLeft.push_back(i);
					continue;
				}
				comp.mates.push_back(i);
				comp.hasSeed |= m.isNear;
				comp.isKept |= isKept(m.cluster);
				comp.strength += m.power;
			}
			if ((comp.mates.size() < 2) || !(comp.hasSeed || comp.isKept)) {
				continue;
			}
			const int c = static_cast<int>(comps.size());
			for (size_t i : comp.mates) {
				mates[i].comp = c;
			}
			comps.push_back(std::move(comp));
		}
	};
	// Up to COMP_ROUNDS times: the units a component left out can make their own (another contact, along a chain or
	// where a cluster spread out); the rest go back to their squads
	std::vector<size_t> pool = std::move(elig);
	for (int round = 0; (round < COMP_ROUNDS) && (pool.size() >= 2); ++round) {
		std::vector<size_t> left;
		formComps(pool, left);
		pool = std::move(left);
	}
}

const IFighterTask* CClusterPlanner::GetSquadOf(const SMate& m) const
{
	if (m.cluster != nullptr) {
		auto it = loans.find(m.unit);
		return (it != loans.end()) ? it->second.prior : nullptr;
	}
	if (m.task == nullptr) {
		return nullptr;
	}
	if (m.task->GetFightType() == IFighterTask::FightType::SUPPORT) {
		return static_cast<const CSupportTask*>(m.task)->GetHost();  // compared only
	}
	return m.task;
}

bool CClusterPlanner::IsOneSquad(const std::vector<size_t>& members) const
{
	const IFighterTask* squad = nullptr;
	for (size_t i : members) {
		const SMate& m = mates[i];
		if (m.isEscort) {
			continue;
		}
		const IFighterTask* s = GetSquadOf(m);
		if (m.isComm || (m.cluster != nullptr) || (s == nullptr) || ((squad != nullptr) && (s != squad))) {
			return false;
		}
		squad = s;
	}
	return squad != nullptr;
}

void CClusterPlanner::AddEscorts()
{
	// Escorts follow their squad once every other unit of it is in a candidate, to the one holding most of its strength
	std::map<const IFighterTask*, std::vector<size_t>> bySquad;
	for (size_t i = 0; i < mates.size(); ++i) {
		const IFighterTask* squad = GetSquadOf(mates[i]);
		if (squad != nullptr) {
			bySquad[squad].push_back(i);
		}
	}
	auto squadComp = [&](const SMate& e) {
		const IFighterTask* squad = GetSquadOf(e);
		auto it = bySquad.find(squad);
		if ((squad == nullptr) || (it == bySquad.end())) {
			return -1;
		}
		std::map<int, float> byComp;
		bool isAny = false;
		for (size_t j : it->second) {
			const SMate& m = mates[j];
			if (m.isEscort) {
				continue;
			}
			isAny = true;
			if (m.comp < 0) {
				return -1;
			}
			byComp[m.comp] += m.power + 1e-3f;
		}
		if (!isAny) {
			return -1;
		}
		auto best = std::max_element(byComp.begin(), byComp.end(),
				[](const std::pair<const int, float>& a, const std::pair<const int, float>& b) { return a.second < b.second; });
		return best->first;
	};
	// Anti-air also joins, whatever its squad does (an anti-air squad's units, an attack group's anti-air escorts), the
	// candidate that enemy aircraft threaten (an armed flier within its range + AIR_NEAR_SEC of its flight of a member,
	// AIR_KEEP_SEC once that holds a cluster's members) if it could reach it within join_sec plus its range against
	// aircraft (x KEEP_RADIUS for a member): its nearest such. Once they're gone, it goes back to its squad
	std::vector<char> isAirThreatened(comps.size(), 0);
	bool isAnyAir = false;
	for (const SFoe& f : foes) {
		isAnyAir = isAnyAir || f.isAirThreat;
	}
	if (isAnyAir) {
		for (size_t c = 0; c < comps.size(); ++c) {
			const bool isKept = std::any_of(comps[c].mates.begin(), comps[c].mates.end(),
					[this](size_t i) { return mates[i].cluster != nullptr; });
			const float sec = isKept ? AIR_KEEP_SEC : AIR_NEAR_SEC;
			for (const SFoe& f : foes) {
				if (!f.isAirThreat) {
					continue;
				}
				const float reach = f.range + sec * f.speed;
				for (size_t i : comps[c].mates) {
					if (mates[i].pos.SqDistance2D(f.pos) <= SQUARE(reach)) {
						isAirThreatened[c] = 1;
						break;
					}
				}
				if (isAirThreatened[c]) {
					break;
				}
			}
		}
	}
	for (size_t i = 0; i < mates.size(); ++i) {
		SMate& e = mates[i];
		if (!e.isEscort || (e.comp >= 0) || e.isStuck) {
			continue;  // stuck, or idle in a fall back: back to its squad (IsStuck)
		}
		int comp = squadComp(e);
		if ((comp < 0) && e.isAA && isAnyAir && !e.isStuck && !e.isAway && !e.isSetPiece) {
			const float airRange = e.ranges[static_cast<int>(CCircuitDef::RangeType::AIR)];
			const float join = (cfg.joinSec * e.speed + airRange) * ((e.cluster != nullptr) ? KEEP_RADIUS : 1.f);
			float minSqDist = SQUARE(join);
			for (size_t c = 0; c < comps.size(); ++c) {
				if (!isAirThreatened[c]) {
					continue;
				}
				for (size_t j : comps[c].mates) {
					const float sqDist = e.pos.SqDistance2D(mates[j].pos);
					if (!mates[j].isEscort && (sqDist <= minSqDist)) {
						minSqDist = sqDist;
						comp = static_cast<int>(c);
					}
				}
			}
		}
		if (comp >= 0) {
			e.comp = comp;
			comps[comp].mates.push_back(i);
		}
	}
}

void CClusterPlanner::MatchComps()
{
	// Each candidate to the existing cluster holding the largest share of its strength; a cluster to one candidate only
	struct SShare {
		size_t comp;
		CCluster* task;
		float strength;
	};
	std::vector<SShare> shares;
	for (size_t c = 0; c < comps.size(); ++c) {
		std::map<CCluster*, float> byTask;
		for (size_t i : comps[c].mates) {
			if ((mates[i].cluster != nullptr) && !mates[i].isEscort) {  // escorts follow (anti-air joins where it's needed)
				byTask[mates[i].cluster] += mates[i].power + 1e-3f;
			}
		}
		for (const auto& kv : byTask) {
			shares.push_back({c, kv.first, kv.second});
		}
		if (byTask.size() > 1) {
			++cntMerges;
		}
	}
	std::sort(shares.begin(), shares.end(), [](const SShare& a, const SShare& b) { return a.strength > b.strength; });
	std::set<CCluster*> taken;
	for (const SShare& s : shares) {
		if (comps[s.comp].cluster != nullptr) {
			continue;  // matched to a stronger share: this cluster's members merge into it
		}
		if (taken.find(s.task) != taken.end()) {
			++cntSplits;  // the stronger part kept that cluster
			continue;
		}
		comps[s.comp].cluster = s.task;
		taken.insert(s.task);
	}
}

/*
 * The judgement
 */

float CClusterPlanner::GetOursAt(const AIFloat3& point, const std::vector<size_t>& members, CCluster* cluster,
		bool isRaidHeavy, bool isAllArmy, float airCap, float* outArriving) const
{
	float sum = 0.f;
	float modSum = 0.f;
	float arriving = 0.f;
	float aa = 0.f;  // anti-air: only against their aircraft
	auto weigh = [&](const AIFloat3& pos, float speed, float range, bool isStatic) {
		const float dist = pos.distance2D(point);
		if (isStatic) {
			return (dist <= range) ? 1.f : 0.f;  // a structure counts in full where it reaches, else not at all
		}
		return GetWeight(std::max(dist - range, 0.f) / std::max(speed, MIN_SPEED));
	};
	auto add = [&](const AIFloat3& pos, float speed, float range, float power, float raidMod, bool isStatic) {
		const float w = weigh(pos, speed, range, isStatic);
		sum += w * power;
		modSum += w * power * raidMod;
		return w * power;
	};
	// Anti-air by its range against aircraft (the fliers over the fight point)
	auto addMate = [&](const SMate& m) {
		if (m.isAA) {
			if (airCap > 0.f) {
				aa += weigh(m.pos, m.speed, m.ranges[static_cast<int>(CCircuitDef::RangeType::AIR)], false) * m.power;
			}
		} else if (!m.isEscort) {
			add(m.pos, m.speed, m.range, m.power, m.raidMod, false);
		}
	};
	if (isAllArmy) {
		for (const SMate& m : mates) {
			addMate(m);
		}
	} else {
		for (size_t i : members) {
			addMate(mates[i]);
		}
		// Lending squads' units walking in
		if (cluster != nullptr) {
			for (const auto& kv : walkIns) {
				if (kv.second.cluster != cluster) {
					continue;
				}
				for (CCircuitUnit* unit : kv.first->GetAssignees()) {
					auto it = mateIdx.find(unit);
					if ((it != mateIdx.end()) && (mates[it->second].comp < 0) && !mates[it->second].isEscort) {
						const SMate& m = mates[it->second];
						arriving += add(m.pos, m.speed, m.range, m.power, m.raidMod, false);
					}
				}
			}
		}
	}
	for (const SOwn& t : turrets) {
		add(t.pos, t.speed, t.range, t.power, t.raidMod, true);
	}
	for (const SOwn& a : allies) {
		add(a.pos, a.speed, a.range, a.power, a.raidMod, false);
	}
	if (airCap > 0.f) {
		for (const SOwn& t : aaTurrets) {
			aa += weigh(t.pos, t.speed, t.range, true) * t.power;
		}
	}
	if (outArriving != nullptr) {
		*outArriving = arriving;
	}
	// quota.raid_attack_factor: against raiders and scouts, as the attack group's GetRaidFactor
	if (isRaidHeavy && (sum > 0.f)) {
		sum *= std::min(modSum / sum, 1.f);
	}
	// Our anti-air answers their aircraft's part of theirs, and no more (it can't fight the ground): an attack group's
	// anti-air-only units count so too (quota.escort.no_aa_power, GetAirShare)
	return sum + std::min(aa, airCap);
}

float CClusterPlanner::GetTheirsAt(const AIFloat3& point, const std::vector<ICoreUnit::Id>& excluded,
		float* outRaidShare, float* outAir) const
{
	float sum = 0.f;
	float raid = 0.f;
	float air = 0.f;
	for (const SFoe& f : foes) {
		if ((f.threat <= 0.f)
			|| (!excluded.empty() && (std::find(excluded.begin(), excluded.end(), f.id) != excluded.end())))
		{
			continue;
		}
		const float dist = f.pos.distance2D(point);
		const float w = f.isMobile ? GetWeight(std::max(dist - f.range, 0.f) / std::max(f.speed, MIN_SPEED))
				: ((dist <= f.range) ? 1.f : 0.f);
		sum += w * f.threat;
		if (f.isRaider) {
			raid += w * f.threat;
		}
		if (f.isFlier) {
			air += w * f.threat;
		}
	}
	if (outRaidShare != nullptr) {
		*outRaidShare = (sum > 0.f) ? raid / sum : 0.f;
	}
	if (outAir != nullptr) {
		*outAir = air;
	}
	return sum;
}

void CClusterPlanner::Judge(const std::vector<size_t>& members, CCluster* cluster, int frame, SJudge& out)
{
	// The centre: strength-weighted; the radius: its farthest member
	AIFloat3 centre(ZeroVector);
	float weight = 0.f;
	for (size_t i : members) {
		const float w = mates[i].power + 0.1f;
		centre += mates[i].pos * w;
		weight += w;
	}
	out.centre = (weight > 0.f) ? centre / weight : mates[members.front()].pos;
	out.radius = 0.f;
	for (size_t i : members) {
		out.radius = std::max(out.radius, out.centre.distance2D(mates[i].pos));
		auto hit = hits.find(mates[i].unit->GetId());
		if (out.isHit || (hit == hits.end())) {
			continue;
		}
		// From the fog, or by an attacker still alive (the one that just died in our fight is no reason to leave)
		const SHit& h = hit->second;
		out.isHit = ((h.fogFrame >= 0) && (frame - h.fogFrame <= HIT_FRAMES))
				|| ((h.byFrame >= 0) && (frame - h.byFrame <= HIT_FRAMES) && (circuit->GetEnemyInfo(h.by) != nullptr));
	}
	// The fight point: the strength-weighted centre of the enemies within members' reach (in range of a member that can
	// hit them within NEAR_IN_SEC at the combined speed; a cluster keeps them to NEAR_OUT_SEC, so an enemy at the edge
	// doesn't end and start a fight every pass)
	const float reachSec = (cluster != nullptr) ? NEAR_OUT_SEC : NEAR_IN_SEC;
	out.reachSec = reachSec;
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	AIFloat3 point(ZeroVector);
	float pointWeight = 0.f;
	out.reach.clear();
	for (const SFoe& f : foes) {
		if (f.info->IsHidden() || f.isFlier) {
			continue;  // an aircraft is no target of a cluster (its units still shoot it as it passes)
		}
		bool isReach = false;
		for (size_t i : members) {
			const SMate& m = mates[i];
			const float myRange = m.ranges[f.rangeType];
			// Escorts' weapons (anti-air only) don't make the fight; nor an enemy we may not go after (a plane)
			if (m.isEscort || (myRange <= 0.f)
				|| !CClusterAttackTask::CanGoAfter(m.unit->GetCircuitDef(), f.info->GetCircuitDef()))
			{
				continue;
			}
			// Our range up to near_range, as for being near: what a long-range member alone reaches holds no cluster.
			// Not on ground its move type can't get within range of (a cliff top, across water: the pick's rule)
			const float reach = std::max(std::min(myRange, cfg.nearRange), f.range) + reachSec * (m.speed + f.speed);
			if ((m.pos.SqDistance2D(f.pos) <= SQUARE(reach))
				&& terrainMgr->CanMobileReachAt(m.unit->GetArea(), f.pos, myRange))
			{
				isReach = true;
				break;
			}
		}
		if (!isReach) {
			continue;
		}
		out.reach.push_back(f.id);
		const float w = f.threat + 0.01f;  // unarmed ones matter only when nothing else is there
		point += f.pos * w;
		pointWeight += w;
	}
	if (pointWeight <= 0.f) {
		out.fightPoint = -RgtVector;
		out.ratio = 0.f;
		return;
	}
	out.fightPoint = point / pointWeight;
	CTerrainManager::CorrectPosition(out.fightPoint);
	float raidShare;
	out.theirs = GetTheirsAt(out.fightPoint, out.excluded, &raidShare, &out.theirsAir);
	out.isRaidHeavy = (raidShare > 0.5f) && circuit->GetMilitaryManager()->IsRaidAttackFactor();
	out.ours = GetOursAt(out.fightPoint, members, cluster, out.isRaidHeavy, false, out.theirsAir, &out.arriving);
	out.ratio = (out.theirs > NO_THEIRS) ? out.ours / out.theirs : NO_THEIRS_RATIO;
	out.isThreatened = IsThreatened(members, out.excluded, reachSec);
}

bool CClusterPlanner::IsThreatened(const std::vector<size_t>& members, const std::vector<ICoreUnit::Id>& excluded,
		float sec) const
{
	// An enemy that can catch us could be in range of a member within sec at the combined speed
	for (const SFoe& f : foes) {
		if (!f.isNearSource
			|| (!excluded.empty() && (std::find(excluded.begin(), excluded.end(), f.id) != excluded.end())))
		{
			continue;
		}
		for (size_t i : members) {
			const SMate& m = mates[i];
			const float reach = f.range + sec * (m.speed + f.speed);
			if (m.pos.SqDistance2D(f.pos) <= SQUARE(reach)) {
				return true;
			}
		}
	}
	return false;
}

bool CClusterPlanner::IsUnderFire(const std::vector<size_t>& members, const SJudge& j) const
{
	// Hit lately (fog, or a live attacker), or an enemy that can fight is in range of a member, or a moment's walk from
	// it (at its own speed: falling back, ours takes us away). The flee reach's left-out enemies don't count
	if (j.isHit) {
		return true;
	}
	for (const SFoe& f : foes) {
		if (!f.isNearSource
			|| (!j.excluded.empty() && (std::find(j.excluded.begin(), j.excluded.end(), f.id) != j.excluded.end())))
		{
			continue;
		}
		const float reach = f.range + CLEAR_SEC * f.speed;
		for (size_t i : members) {
			if (mates[i].pos.SqDistance2D(f.pos) <= SQUARE(reach)) {
				return true;
			}
		}
	}
	return false;
}

void CClusterPlanner::ChooseLines(CCluster::SView& view, const SJudge& j, const std::vector<size_t>& members,
		int frame)
{
	// Chosen once, where the fight point is: raid defence's own lines on its ground, else quota.cluster's
	const CRaidDefence* raidDefence = circuit->GetMilitaryManager()->GetRaidDefence();
	const AIFloat3& at = utils::is_valid(j.fightPoint) ? j.fightPoint : j.centre;
	view.isRaidGround = raidDefence->IsNearSite(at);
	if (view.isRaidGround) {
		view.startLine = raidDefence->GetConfig().cofAttack;
		view.keepLine = std::min(raidDefence->GetConfig().cofFight, view.startLine);
	} else {
		view.startLine = cfg.engage;
		view.keepLine = cfg.keep;
	}
}

bool CClusterPlanner::IsCautious(const std::vector<size_t>& members, int frame, std::set<ICoreUnit::Id>* outFled) const
{
	// Members holding most of the strength fled lately; the enemies they fled from are passed on as targets
	float total = 0.f;
	float fledPower = 0.f;
	std::map<ICoreUnit::Id, float> byEnemy;
	for (size_t i : members) {
		const SMate& m = mates[i];
		const float p = m.power + 1e-3f;
		total += p;
		auto it = fled.find(m.unit->GetId());
		if (it == fled.end()) {
			continue;
		}
		fledPower += p;
		for (ICoreUnit::Id id : it->second.enemies) {
			byEnemy[id] += p;
		}
	}
	if (outFled != nullptr) {
		outFled->clear();
		for (const auto& kv : byEnemy) {
			if (kv.second > 0.5f * total) {
				outFled->insert(kv.first);
			}
		}
	}
	return fledPower > 0.5f * total;
}

CClusterPlanner::Verdict CClusterPlanner::Decide(const CCluster::SView& view, const SJudge& j,
		Verdict prev) const
{
	if (!utils::is_valid(j.fightPoint)) {
		// No enemy in reach: a cluster hit from the fog falls back; a new contact forms nothing (a stray shot, a turret
		// out of sight: its squads handle it); else the fight is over
		return (j.isHit && (prev != Verdict::HOLD)) ? Verdict::FALL_BACK : Verdict::HOLD;
	}
	// The margins are the only anti-flip: the keep line while fighting, the start line (cautious after a flee) else
	const float start = view.startLine / (view.isCautious ? CAUTION : 1.f);
	const float line = (prev == Verdict::FIGHT) ? view.keepLine : start;
	if (j.ratio >= line) {
		return Verdict::FIGHT;
	}
	return (j.isThreatened || j.isHit) ? Verdict::FALL_BACK : Verdict::HOLD;
}

CClusterPlanner::Verdict CClusterPlanner::DecideFlee(const CCluster::SView& view, SJudge& j,
		const std::vector<size_t>& members, CCluster* cluster, Verdict prev, int frame)
{
	// quota.flee_reach, below the line: the enemies that can't catch us before we could turn and leave are left out of
	// theirs and of the FALL BACK test (a cluster that outranges or outruns them kites rather than holds)
	if (!utils::is_valid(j.fightPoint)) {
		return Decide(view, j, prev);
	}
	// A cluster's own state: its members' hits put a left-out enemy back in (IFighterTask::OnUnitDamaged)
	CClusterAttackTask* attack = (cluster != nullptr) ? cluster->GetAttack() : nullptr;
	SFleeState& fs = (attack != nullptr) ? attack->UseClusterFleeState() : scratchFlee;
	if (!EvaluateFlee(fs, members, j, frame)) {
		return Decide(view, j, prev);
	}
	j.excluded.clear();
	for (const SFleeState::SExcl& e : fs.excluded) {
		j.excluded.push_back(e.id);
	}
	if (j.excluded.empty()) {
		return Decide(view, j, prev);
	}
	float raidShare;
	j.theirs = GetTheirsAt(j.fightPoint, j.excluded, &raidShare, &j.theirsAir);
	j.ours = GetOursAt(j.fightPoint, members, cluster, j.isRaidHeavy, false, j.theirsAir, &j.arriving);  // anti-air's cap
	j.ratio = (j.theirs > NO_THEIRS) ? j.ours / j.theirs : NO_THEIRS_RATIO;
	j.isThreatened = IsThreatened(members, j.excluded, j.reachSec);
	return Decide(view, j, prev);
}

bool CClusterPlanner::EvaluateFlee(SFleeState& fs, const std::vector<size_t>& members, const SJudge& j, int frame)
{
	if ((fs.evalFrame == frame) && !fs.isForce) {
		return true;  // once a pass (DecideFlee, IsRaidFleeDanger)
	}
	std::set<CCircuitUnit*> units;
	CCircuitUnit* slowest = nullptr;
	for (size_t i : members) {
		if (!mates[i].isEscort) {
			units.insert(mates[i].unit);
			if ((slowest == nullptr) || (mates[i].speed < slowest->GetCircuitDef()->GetSpeed())) {
				slowest = mates[i].unit;
			}
		}
	}
	if (units.empty()) {
		return false;
	}
	if (frame >= fs.havenFrame + FRAMES_PER_SEC) {
		fs.haven = circuit->GetFactoryManager()->GetClosestHaven(slowest);
		fs.havenFrame = frame;
	}
	circuit->GetMilitaryManager()->GetFleeReach()->Evaluate(fs, units, j.fightPoint, fs.haven, PASS_FRAMES, frame);
	return true;
}

bool CClusterPlanner::IsRaidFleeDanger(CCluster* cluster, const std::vector<size_t>& members, const SJudge& j,
		int frame, bool& outIsChecked)
{
	// A commander in it: its allowance is the commander's cover test (CAttackTask::GetBaseAllowedThreatAt), no danger
	// ever, so no check
	CClusterAttackTask* attack = cluster->GetAttack();
	outIsChecked = (attack != nullptr) && !attack->GetAssignees().empty() && (attack->GetComm() == nullptr);
	if (!outIsChecked) {
		return false;
	}
	// As CRaidTask::IsFleeDanger: the threat on its units at quota.raid_flee_share of its strength (or on its leader's
	// path ahead); with quota.flee_reach, then again without the enemies that can't catch it before it turns and leaves
	const float fleeShare = circuit->GetMilitaryManager()->GetRaidFleeShare();
	if (!attack->IsInFleeDanger(frame, fleeShare, false)) {
		return false;
	}
	if (!IsFleeOn() || !utils::is_valid(j.fightPoint)) {
		return true;
	}
	SFleeState& fs = attack->UseClusterFleeState();
	if (!EvaluateFlee(fs, members, j, frame) || !fs.IsHolding()) {
		return true;
	}
	return attack->IsInFleeDanger(frame, fleeShare, true);
}

void CClusterPlanner::ApplyJudge(CCluster* cluster, const SJudge& j, Verdict verdict,
		const std::vector<size_t>& members, int frame)
{
	CCluster::SView& view = cluster->GetView();
	const Verdict prev = view.verdict;
	view.centre = j.centre;
	view.radius = j.radius;
	view.fightPoint = j.fightPoint;
	view.ours = j.ours;
	view.theirs = j.theirs;
	view.arriving = j.arriving;
	view.ratio = j.ratio;
	view.isRaidHeavy = j.isRaidHeavy;
	view.reach = j.reach;
	std::set<const IFighterTask*> squads;
	for (size_t i : members) {
		const IFighterTask* squad = GetSquadOf(mates[i]);
		if (squad != nullptr) {
			squads.insert(squad);
		}
	}
	view.squadCount = static_cast<int>(squads.size());
	// FALL BACK: its point was picked with the cornered test (PickFallBack), before any newcomer was lent
	if (verdict != Verdict::FALL_BACK) {
		view.fallbackPos = -RgtVector;
		view.fallbackTo = nullptr;
	}
	view.verdict = verdict;
	if (verdict != prev) {
		view.verdictFrame = frame;
		view.isUpdateDue = true;
		if (verdict == Verdict::FIGHT) {
			++cntFights;
		} else if (verdict == Verdict::FALL_BACK) {
			++cntFallBacks;
			RecordFlee(members, j, frame);
		}
		if (view.formFrame != frame) {
			LogVerdict(cluster, "verdict", frame);
		}
		Draw(cluster, frame, true);
	}
}

bool CClusterPlanner::PickFallBack(CCluster::SView& view, CCluster* cluster,
		const std::vector<size_t>& members, const SJudge& j, Verdict prev, int frame, std::vector<ICoreUnit::Id>& outCatchers)
{
	if (prev != Verdict::FALL_BACK) {
		view.fallbackPos = -RgtVector;  // a new fall back: a new point
	}
	PickFallbackPos(view, cluster, members, j, frame);
	return IsCornered(view, members, j, outCatchers);
}

void CClusterPlanner::PickFallbackPos(CCluster::SView& view, CCluster* cluster,
		const std::vector<size_t>& members, const SJudge& j, int frame)
{
	float slowest = std::numeric_limits<float>::max();
	CCircuitUnit* slowUnit = nullptr;
	for (size_t i : members) {
		if (mates[i].speed < slowest) {
			slowest = mates[i].speed;
			slowUnit = mates[i].unit;
		}
	}
	if (slowUnit == nullptr) {
		return;
	}
	const float maxDist = cfg.horizonSec * slowest;
	// The enemy side: the fight point, else the centre of the enemies that threaten us
	const AIFloat3 enemyPos = utils::is_valid(j.fightPoint) ? j.fightPoint : j.centre;
	const float hereDist = j.centre.distance2D(enemyPos);
	const AIFloat3 haven = circuit->GetFactoryManager()->GetClosestHaven(slowUnit);
	auto isValid = [&](const AIFloat3& p, bool isHaven) {
		return isHaven || ((p.distance2D(j.centre) <= maxDist) && (p.distance2D(enemyPos) > hereDist));
	};
	// Keep the point till it stops being valid, or is reached
	if (utils::is_valid(view.fallbackPos)) {
		const bool isHaven = view.fallbackPos.SqDistance2D(haven) < 1.f;
		if (isValid(view.fallbackPos, isHaven) && (j.centre.SqDistance2D(view.fallbackPos) > SQUARE(FALLBACK_ARRIVE))) {
			return;
		}
	}
	// Candidates: any armed unit or turret of ours within the horizon (commanders included; not its own members, which
	// fall back with it), farther than FALLBACK_ARRIVE (a point it would reach at once is no way back: it crept back a
	// step at a time while shot at), and the haven
	std::vector<char> isOwn(mates.size(), 0);
	for (size_t i : members) {
		isOwn[i] = 1;
	}
	struct SCand {
		AIFloat3 pos;
		float dist;
		const CCluster* owner;
		bool isHaven;
	};
	std::vector<SCand> cands;
	auto addCand = [&](const AIFloat3& p, const CCluster* owner) {
		const float d = p.distance2D(j.centre);
		if ((d > FALLBACK_ARRIVE) && isValid(p, false)) {
			cands.push_back({p, d, owner, false});
		}
	};
	for (size_t i = 0; i < mates.size(); ++i) {
		const SMate& m = mates[i];
		if (!m.isEscort && !isOwn[i] && ((cluster == nullptr) || (m.cluster != cluster))) {
			// Another cluster's member: that cluster, while it lives (one ended this pass is no destination)
			const bool isOther = (m.cluster != nullptr) && (m.cluster != cluster) && (clusters.find(m.cluster) != clusters.end());
			addCand(m.pos, isOther ? m.cluster : nullptr);
		}
	}
	for (const SOwn& t : turrets) {
		addCand(t.pos, nullptr);
	}
	for (const SOwn& a : allies) {
		addCand(a.pos, nullptr);
	}
	std::sort(cands.begin(), cands.end(), [](const SCand& a, const SCand& b) { return a.dist < b.dist; });
	if (cands.size() > FALLBACK_CANDS) {
		cands.resize(FALLBACK_CANDS);
	}
	cands.push_back({haven, haven.distance2D(j.centre), nullptr, true});
	// quota.arrival_map.retreat: among our groups and turrets, one where a matching enemy gets before us only if there is
	// no other, as an attack group's escape. The haven neither gains nor loses by it (far, and a cluster that faster
	// enemies catch on the way there is cornered: IsCornered): it comes last, and its score decides
	const CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	const CArrivalMap* map = (militaryMgr->GetArrivalCfg().isOn && militaryMgr->GetArrivalCfg().isRetreat)
			? militaryMgr->GetStrategy()->GetArrivalMap() : nullptr;
	CArrivalMap::SOwn own;
	float ownPower = 0.f;
	if (map != nullptr) {
		std::set<CCircuitUnit*> units;
		for (size_t i : members) {
			units.insert(mates[i].unit);
			ownPower += (mates[i].isEscort || mates[i].isAA) ? 0.f : mates[i].power;
		}
		FillOwn(units, *map, own);
	}
	// Outside every known enemy turret's range + TURRET_MARGIN: moved back along the way from the turret
	auto pushOut = [&](AIFloat3& p) {
		for (int pass = 0; pass < 2; ++pass) {
			for (const SFoe& f : foes) {
				if (!f.isTurret) {
					continue;
				}
				const float keep = f.range + TURRET_MARGIN;
				AIFloat3 d = p - f.pos;
				d.y = 0.f;
				const float len = d.Length2D();
				if (len >= keep) {
					continue;
				}
				p = (len > 1.f) ? f.pos + d * (keep / len) : AIFloat3(f.pos.x + keep, f.pos.y, f.pos.z);
				CTerrainManager::CorrectPosition(p);
			}
		}
	};
	// Score: the ratio as if the fight were there: our units by their travel time to it, against the enemies that can
	// reach it. The best wins; between equals, the nearest
	float bestScore = -1.f;
	float bestDist = std::numeric_limits<float>::max();
	const SCand* best = nullptr;
	bool isBestTheirs = false;
	AIFloat3 bestPos;
	for (SCand& c : cands) {
		AIFloat3 p = c.pos;
		pushOut(p);
		const bool isTheirs = c.isHaven ? isBestTheirs : (map != nullptr)
				&& IsTheirs(*map, p, p.distance2D(j.centre) / std::max(slowest, MIN_SPEED), own, ownPower, j.excluded);
		if ((best != nullptr) && isTheirs && !isBestTheirs) {
			continue;
		}
		float theirsAir;
		const float theirs = GetTheirsAt(p, j.excluded, nullptr, &theirsAir);
		const float ours = GetOursAt(p, members, cluster, j.isRaidHeavy, true, theirsAir);
		const float score = (theirs > NO_THEIRS) ? ours / theirs : NO_THEIRS_RATIO;
		const bool isTie = fabsf(score - bestScore) <= FALLBACK_TIE * std::max(bestScore, 1e-3f);
		const bool isOnlyOurs = isBestTheirs && !isTheirs;
		if ((best == nullptr) || isOnlyOurs || (isTie ? (c.dist < bestDist) : (score > bestScore))) {
			bestScore = (isTie && !isOnlyOurs) ? std::max(score, bestScore) : score;
			isBestTheirs = isTheirs;
			bestDist = c.dist;
			best = &c;
			bestPos = p;
		}
	}
	view.fallbackPos = bestPos;
	view.fallbackTo = best->owner;
}

bool CClusterPlanner::IsTheirs(const CArrivalMap& map, const AIFloat3& pos, float sec, const CArrivalMap::SOwn& own,
		float ownPower, const std::vector<ICoreUnit::Id>& excluded) const
{
	float cover = 0.f;
	for (const SOwn& t : turrets) {
		cover += (t.pos.SqDistance2D(pos) <= SQUARE(t.range)) ? t.power : 0.f;
	}
	const float line = circuit->GetMilitaryManager()->GetAttackBalance()->GetLine(CAttackBalance::Line::PICK);
	return map.GetWindowAt(pos, circuit->GetThreatMap()->IsWaterAt(pos), sec, ownPower, 0.f, cover, line, own,
			&excluded).window <= 0.f;
}

void CClusterPlanner::FillOwn(const std::set<CCircuitUnit*>& units, const CArrivalMap& map,
		CArrivalMap::SOwn& outOwn) const
{
	outOwn.tasks.clear();
	outOwn.units.clear();
	outOwn.isAmph = !units.empty();
	for (CCircuitUnit* unit : units) {
		outOwn.units.insert(unit->GetId());
		outOwn.isAmph = outOwn.isAmph && unit->GetCircuitDef()->IsAmphibious();
		auto it = loans.find(unit);
		if ((it != loans.end()) && (it->second.frame < map.frame)) {
			continue;
		}
		// Not lent yet (a new contact): its own task is its squad
		const IUnitTask* task = (it != loans.end()) ? it->second.prior : unit->GetTask();
		if ((task != nullptr) && (task->GetType() == IUnitTask::Type::FIGHTER)) {
			outOwn.tasks.insert(static_cast<const IFighterTask*>(task));
		}
	}
}

bool CClusterPlanner::IsCornered(const CCluster::SView& view, const std::vector<size_t>& members,
		const SJudge& j, std::vector<ICoreUnit::Id>& outCatchers) const
{
	outCatchers.clear();
	if (!utils::is_valid(view.fallbackPos)) {
		return false;
	}
	float slowest = std::numeric_limits<float>::max();
	for (size_t i : members) {
		if (!mates[i].isEscort) {
			slowest = std::min(slowest, mates[i].speed);
		}
	}
	if (slowest == std::numeric_limits<float>::max()) {
		return false;
	}
	// A cornered cluster is released (its units then ignore these enemies a while): no hysteresis needed
	const float backSec = j.centre.distance2D(view.fallbackPos) / slowest;
	// An enemy faster than us closes the gap to its range at the difference of the speeds: in range before we get there?
	for (const SFoe& f : foes) {
		if (!f.isNearSource || (f.speed <= slowest)
			|| (!j.excluded.empty() && (std::find(j.excluded.begin(), j.excluded.end(), f.id) != j.excluded.end())))
		{
			continue;
		}
		float gap = std::numeric_limits<float>::max();
		for (size_t i : members) {
			gap = std::min(gap, std::max(mates[i].pos.distance2D(f.pos) - f.range, 0.f));
		}
		if (gap / (f.speed - slowest) < backSec) {
			outCatchers.push_back(f.id);
		}
	}
	return !outCatchers.empty();
}

void CClusterPlanner::IgnoreFor(CCluster* cluster, const std::vector<ICoreUnit::Id>& enemies, bool isStrict,
		int frame)
{
	// A unit released so again before its last ignore ran out (it re-formed and had nothing to pick again): strict, with
	// the enemies of both
	for (CCircuitUnit* unit : cluster->GetMembers()) {
		SIgnore ign = {frame + NO_TARGET_FRAMES, enemies, isStrict};
		const SIgnore* old = GetIgnore(unit, frame);
		if (old != nullptr) {
			for (ICoreUnit::Id id : old->enemies) {
				if (!IsIgnored(&ign, id)) {
					ign.enemies.push_back(id);
				}
			}
			ign.isStrict = true;
		}
		ignores[unit->GetId()] = std::move(ign);
	}
}

void CClusterPlanner::HoldTargets(const std::vector<size_t>& members, const std::vector<ICoreUnit::Id>& enemies, int frame)
{
	// HOLD: the raiding and scouting squads among these units pass on its enemies for a moment, renewed each pass; never
	// raid defence, which follows its own plan
	if (enemies.empty()) {
		return;
	}
	const int until = frame + HOLD_FRAMES + PASS_FRAMES;
	std::set<IUnitTask*> done;
	for (size_t i : members) {
		IUnitTask* task = mates[i].unit->GetTask();
		if ((task == nullptr) || (task->GetType() != IUnitTask::Type::FIGHTER) || mates[i].isSetPiece
			|| !done.insert(task).second)
		{
			continue;  // a group waiting for a set piece takes its targets from it
		}
		IFighterTask* fighter = static_cast<IFighterTask*>(task);
		if (fighter->GetFightType() == IFighterTask::FightType::RAID) {
			for (ICoreUnit::Id id : enemies) {
				static_cast<CRaidTask*>(fighter)->HoldTarget(id, until);
			}
		} else if (fighter->GetFightType() == IFighterTask::FightType::SCOUT) {
			for (ICoreUnit::Id id : enemies) {
				static_cast<CScoutTask*>(fighter)->HoldTarget(id, until);
			}
		}
	}
}

void CClusterPlanner::UpdateRaid(CCluster* cluster, const SComp& comp, const SJudge& j, int frame)
{
	CCluster::SView& view = cluster->GetView();
	// Hunting, running from a fight, or gathering its units (the raid group's regroup): not idle. Nothing for
	// release_sec: released, as a cluster with no target
	const CClusterRaidTask* raid = cluster->GetRaid();
	const bool isEscaping = raid->IsEscaping(frame);
	if ((raid->GetTarget() != nullptr) || isEscaping || (raid->GetState() == IUnitTask::State::REGROUP)) {
		view.targetFrame = frame;
	}
	if (isEscaping) {
		RecordFlee(comp.mates, j, frame);  // as a fall back: its squads hold those enemies at release
	}
	if (frame - view.targetFrame > std::max(static_cast<int>(cfg.releaseSec * FRAMES_PER_SEC), PASS_FRAMES)) {
		Disband(cluster, Ending::NO_TARGET, comp.mates, j.reach, frame);
		return;
	}
	for (size_t i : comp.mates) {
		Lend(mates[i], cluster, frame);  // escorts stay with their squads
	}
	ApplyJudge(cluster, j, Verdict::FIGHT, comp.mates, frame);
}

void CClusterPlanner::Disband(CCluster* cluster, Ending why, const std::vector<size_t>& members,
		const std::vector<ICoreUnit::Id>& enemies, int frame)
{
	// Those enemies don't bring its units together again for NO_TARGET_FRAMES unless one comes within a unit's weapon
	// range (a unit released so twice: not even then, SIgnore); cornered: not even then
	switch (why) {
		case Ending::NO_TARGET: {
			++cntNoTarget;
			LogVerdict(cluster, "HOLD: no target, released", frame);
			IgnoreFor(cluster, enemies, false, frame);
		} break;
		case Ending::CORNERED: {
			++cntCornered;
			LogVerdict(cluster, "cornered, released", frame);
			IgnoreFor(cluster, enemies, true, frame);
			// Its flee memory isn't passed on (PassFledOn): those enemies catch its units, and a squad holding them as
			// fled from wouldn't shoot back. Its own escape decides what it lets go
			for (CCircuitUnit* unit : cluster->GetMembers()) {
				fled.erase(unit->GetId());
			}
		} break;
		case Ending::CLEAR: {
			++cntClear;
			LogVerdict(cluster, "fall back, clear: released", frame);
			IgnoreFor(cluster, enemies, false, frame);
		} break;
		case Ending::FELL_BACK: {
			++cntFallRelease;
			LogVerdict(cluster, "FALL BACK: released", frame);
			IgnoreFor(cluster, enemies, false, frame);
		} break;
		case Ending::HOLD: {
			++cntHolds;
			LogVerdict(cluster, "HOLD: released", frame);
		} break;
	}
	ReleaseAll(cluster, frame);
	if ((why == Ending::CLEAR) || (why == Ending::FELL_BACK) || (why == Ending::HOLD)) {
		HoldTargets(members, enemies, frame);  // the squads they went back to
	}
	EndCluster(cluster);
}

/*
 * Lending and releasing
 */

CCluster* CClusterPlanner::NewCluster(const std::vector<size_t>& members, bool isRaid, int frame)
{
	std::shared_ptr<CCluster> cluster = std::make_shared<CCluster>(nextId++, frame);  // its task holds it
	if (isRaid) {
		NewRaidGroup(cluster, members, frame);
	} else {
		CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
		militaryMgr->AddFightTask(IFighterTask::FightType::CLUSTER, new CClusterAttackTask(militaryMgr, cluster));
	}
	clusters.insert(cluster.get());
	return cluster.get();
}

bool CClusterPlanner::IsRaidOnly(const std::vector<size_t>& members) const
{
	bool isAny = false;
	for (size_t i : members) {
		const SMate& m = mates[i];
		if (m.isEscort) {
			continue;  // they stay with their squads
		}
		const CCircuitDef* cdef = m.unit->GetCircuitDef();
		if (m.isComm || !(cdef->IsRoleRaider() || cdef->IsRoleScout())) {
			return false;
		}
		isAny = true;
	}
	return isAny;
}

bool CClusterPlanner::IsRaidModeGround(const SJudge& j, bool isRaidMode) const
{
	// Off our ground (CRaidTask::IsHomeGround: not the base, not a region of ours, nor contested with our buildings in
	// it): its centre, and its fight point if it has one. A raid group stays one while either is off it
	const bool isCentreAway = utils::is_valid(j.centre) && !CRaidTask::IsHomeGround(circuit, j.centre);
	const bool isPointValid = utils::is_valid(j.fightPoint);
	const bool isPointAway = isPointValid && !CRaidTask::IsHomeGround(circuit, j.fightPoint);
	return isRaidMode ? (isCentreAway || isPointAway) : (isCentreAway && (isPointAway || !isPointValid));
}

CClusterRaidTask* CClusterPlanner::NewRaidGroup(const std::shared_ptr<CCluster>& cluster,
		const std::vector<size_t>& members, int frame)
{
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	// It judges threat as its units' raid groups do: their power multipliers, weighted by power (none from a raid
	// group: a new raid group's)
	float modSum = 0.f;
	float powerSum = 0.f;
	int count = 0;
	for (size_t i : members) {
		const SMate& m = mates[i];
		if (m.isEscort) {
			continue;
		}
		++count;
		const IFighterTask* squad = GetSquadOf(m);
		if ((squad == nullptr) || squad->IsDead() || (squad->GetBehaviourType() != IFighterTask::FightType::RAID)) {
			continue;
		}
		const float p = m.power + 1e-3f;
		modSum += p * squad->GetPowerMod();
		powerSum += p;
	}
	const float powerMod = (powerSum > 0.f) ? (modSum / powerSum) : militaryMgr->NewRaidPowerMod();
	CClusterRaidTask* raid = new CClusterRaidTask(militaryMgr, cluster, powerMod);  // the cluster's task from now on
	militaryMgr->AddFightTask(IFighterTask::FightType::CLUSTER, raid);
	CCluster::SView& view = cluster->GetView();
	view.fallbackPos = -RgtVector;
	view.fallbackTo = nullptr;
	view.fled.clear();
	view.targetFrame = frame;  // release_sec to pick its first target
	view.isUpdateDue = false;
	pending.erase(std::remove(pending.begin(), pending.end(), cluster.get()), pending.end());
	pending.push_back(cluster.get());  // its raid group's first orders
	++cntRaid;
	if (circuit->IsDebugLog()) {
		circuit->DLOG("CLUSTER C%i raid group at frame %i: %i units, power mod %.2f", view.id, frame,
				count, powerMod);
	}
	return raid;
}

void CClusterPlanner::StartRaid(CCluster* cluster, const std::vector<size_t>& members, int frame)
{
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	CClusterAttackTask* attack = cluster->GetAttack();
	// Escorts (and a commander, never in one) go back to their squads: a raid group takes neither
	const std::set<CCircuitUnit*> units = attack->GetAssignees();  // copy: releases change it
	std::vector<CCircuitUnit*> raiders;
	for (CCircuitUnit* unit : units) {
		auto it = mateIdx.find(unit);
		const bool isEscort = (it != mateIdx.end()) && mates[it->second].isEscort;
		if (isEscort || (unit == attack->GetComm())) {
			Release(unit, cluster, frame);
		} else {
			raiders.push_back(unit);
		}
	}
	CClusterRaidTask* raid = NewRaidGroup(cluster->shared_from_this(), members, frame);
	isPlannerOp = true;
	for (CCircuitUnit* unit : raiders) {
		militaryMgr->AssignTask(unit, raid);  // loans stay as they are
	}
	militaryMgr->AbortTask(attack);  // empty now: OnTaskEnd leaves the cluster on
	isPlannerOp = false;
	for (CCircuitUnit* unit : raiders) {
		auto it = mateIdx.find(unit);
		if (it != mateIdx.end()) {
			mates[it->second].task = raid;
		}
	}
}

void CClusterPlanner::StopRaid(CCluster* cluster, int frame)
{
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	CClusterRaidTask* raid = cluster->GetRaid();
	// A raid group hunting a target (not running from one); asked first: the moves and its end let go of its target
	const bool isHunting = (raid->GetTarget() != nullptr) && !raid->IsEscaping(frame);
	const std::set<CCircuitUnit*> members = raid->GetAssignees();  // copy: the moves change it
	CClusterAttackTask* attack = new CClusterAttackTask(militaryMgr, cluster->shared_from_this());  // its task now
	militaryMgr->AddFightTask(IFighterTask::FightType::CLUSTER, attack);
	isPlannerOp = true;
	for (CCircuitUnit* unit : members) {
		militaryMgr->AssignTask(unit, attack);  // loans stay as they are
	}
	militaryMgr->AbortTask(raid);  // empty now: OnTaskEnd leaves the cluster on
	isPlannerOp = false;
	for (CCircuitUnit* unit : members) {
		auto it = mateIdx.find(unit);
		if (it != mateIdx.end()) {
			mates[it->second].task = attack;
		}
	}
	// Judged afresh. Hunting: it fights on at the keep line, its orders at once (the polls); else at the start line,
	// where any verdict is a change and acts at once. A cluster attack now, its fall back as a raid group over
	CCluster::SView& view = cluster->GetView();
	view.isRaidFallBack = false;
	view.verdict = isHunting ? Verdict::FIGHT : Verdict::HOLD;
	view.verdictFrame = frame;
	view.targetFrame = frame;
	view.isUpdateDue = isHunting;
	if (circuit->IsDebugLog()) {
		circuit->DLOG("CLUSTER C%i cluster attack again at frame %i: %i units, %s", view.id, frame,
				static_cast<int>(members.size()), isHunting ? "hunting (keep line)" : "start line");
	}
}

void CClusterPlanner::SyncMate(SMate& m) const
{
	IUnitTask* task = m.unit->GetTask();
	IFighterTask* fighter = ((task != nullptr) && (task->GetType() == IUnitTask::Type::FIGHTER))
			? static_cast<IFighterTask*>(task) : nullptr;
	m.task = fighter;
	m.cluster = ClusterOf(fighter);
}

CCluster* CClusterPlanner::ClusterOf(IUnitTask* task)
{
	if ((task == nullptr) || (task->GetType() != IUnitTask::Type::FIGHTER)) {
		return nullptr;
	}
	IFighterTask* fighter = static_cast<IFighterTask*>(task);
	if (fighter->GetFightType() != IFighterTask::FightType::CLUSTER) {
		return nullptr;
	}
	return fighter->IsClusterRaid() ? static_cast<CClusterRaidTask*>(fighter)->GetCluster()
			: static_cast<CClusterAttackTask*>(fighter)->GetCluster();
}

void CClusterPlanner::Lend(SMate& m, CCluster* cluster, int frame)
{
	SyncMate(m);  // a release this pass may have moved it (another cluster's HOLD)
	if (m.cluster == cluster) {
		return;
	}
	if (m.isComm) {
		if (m.cluster != nullptr) {
			Release(m.unit, m.cluster, frame);  // from another cluster: it may join again through its gates
			return;
		}
		// Through the commander-attack gates, into the commander slot; never lent (a raid group takes none)
		CClusterAttackTask* attack = cluster->GetAttack();
		if ((attack != nullptr) && (attack->GetComm() == nullptr)
			&& circuit->GetBuilderManager()->JoinClusterAttack(m.unit, attack))
		{
			++cntComm;
			m.cluster = cluster;
			m.task = attack;
		}
		return;
	}
	if (cluster->IsRaidMode() && m.isEscort) {
		if (m.cluster != nullptr) {
			Release(m.unit, m.cluster, frame);  // a raid group takes no escorts
		}
		return;
	}
	if (m.cluster != nullptr) {
		// From another cluster (a merge, or the weaker part of a split): its loan goes with it
		isPlannerOp = true;
		circuit->GetMilitaryManager()->AssignTask(m.unit, cluster->GetTask());
		isPlannerOp = false;
		m.cluster = cluster;
		m.task = cluster->GetTask();
		return;
	}
	IFighterTask* prior = m.task;
	if ((prior == nullptr) || !IsIncludedTask(prior)) {
		return;  // retreating, or in a task clusters don't take from
	}
	// A squad waiting for a set piece leaves it: from now on an ordinary squad
	circuit->GetMilitaryManager()->GetSetPiece()->OnClusterLend(prior, frame);
	const bool isStint = circuit->GetMilitaryManager()->IsScoutStint(m.unit);  // the stint ends with the loan
	loans[m.unit] = {prior, isStint ? IFighterTask::FightType::SCOUT : prior->GetFightType(), frame};
	prior->AddLoan();  // before it loses the unit: an empty squad waits dormant instead of ending
	isPlannerOp = true;
	circuit->GetMilitaryManager()->AssignTask(m.unit, cluster->GetTask());
	isPlannerOp = false;
	m.cluster = cluster;
	m.task = cluster->GetTask();
	++cntLent;
}

void CClusterPlanner::Release(CCircuitUnit* unit, CCluster* cluster, int frame)
{
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	CClusterAttackTask* attack = cluster->GetAttack();
	if ((attack != nullptr) && (unit == attack->GetComm())) {
		attack->EndComm(CommEnd::NO_TARGET);
		isPlannerOp = true;
		attack->RemoveAssignee(unit);  // HandCommBack: back to its jobs, its cooldown
		isPlannerOp = false;
		return;
	}
	auto it = loans.find(unit);
	IFighterTask* prior = (it != loans.end()) ? it->second.prior : nullptr;
	const bool isScout = (it != loans.end()) && (it->second.type == IFighterTask::FightType::SCOUT);
	loans.erase(unit);
	if ((prior != nullptr) && !prior->IsDead()) {
		prior->RemoveLoan();
		// Back to its squad if it's dormant (waiting for it), or its leader is within the horizon; a guard slot only if
		// it's still free. A scout that was on a raid stint goes back to scouting, not raiding for good
		const IFighterTask::FightType priorType = prior->GetFightType();
		bool isBack = prior->GetAssignees().empty()
				|| (priorType == IFighterTask::FightType::SUPPORT);  // an escort: its task follows the host anyway
		if (!isBack && ((priorType == IFighterTask::FightType::RAID) || (priorType == IFighterTask::FightType::RAID_DEFEND)
			|| (priorType == IFighterTask::FightType::ATTACK) || (priorType == IFighterTask::FightType::DEFEND)
			|| (priorType == IFighterTask::FightType::AA)))
		{
			const ISquadTask* squad = static_cast<const ISquadTask*>(prior);
			const AIFloat3& leaderPos = squad->GetLeaderPos(frame);
			const float speed = std::max(unit->GetCircuitDef()->GetSpeed(), MIN_SPEED);
			isBack = utils::is_valid(leaderPos)
					&& (leaderPos.SqDistance2D(unit->GetPos(frame)) <= SQUARE(cfg.horizonSec * speed));
		}
		if (isBack && (!isScout || (priorType == IFighterTask::FightType::SCOUT))) {
			militaryMgr->WakeDormant(prior);
			isPlannerOp = true;
			militaryMgr->AssignTask(unit, prior);  // rejoins where it is: the squad's regroup brings it in
			isPlannerOp = false;
			PassFledOn(unit, prior, frame);
			++cntReturned;
			return;
		}
		if (prior->GetAssignees().empty() && (prior->GetLoanCount() == 0)
			&& (prior->GetFightType() != IFighterTask::FightType::GUARD))
		{
			militaryMgr->WakeDormant(prior);
			militaryMgr->AbortTask(prior);  // nothing left to wait for
		}
	}
	// Its squad ended or is beyond the horizon: a new task the usual way (joins the nearest suitable group)
	isPlannerOp = true;
	cluster->GetTask()->RemoveAssignee(unit);  // to the idle task
	isPlannerOp = false;
	IUnitTask* task = militaryMgr->MakeTask(unit);
	if (task != nullptr) {
		militaryMgr->AssignTask(unit, task);
		if (task->GetType() == IUnitTask::Type::FIGHTER) {
			PassFledOn(unit, static_cast<IFighterTask*>(task), frame);
		}
	}
	++cntNewTask;
}

void CClusterPlanner::ReleaseAll(CCluster* cluster, int frame)
{
	const std::set<CCircuitUnit*> members = cluster->GetMembers();  // copy: releases change it
	for (CCircuitUnit* unit : members) {
		Release(unit, cluster, frame);
	}
}

void CClusterPlanner::EndCluster(CCluster* cluster)
{
	if (clusters.find(cluster) == clusters.end()) {
		return;
	}
	isPlannerOp = true;
	circuit->GetMilitaryManager()->AbortTask(cluster->GetTask());  // DequeueTask: OnTaskEnd ends the cluster
	isPlannerOp = false;
}

void CClusterPlanner::EndLoan(CCircuitUnit* unit)
{
	auto it = loans.find(unit);
	if (it == loans.end()) {
		return;
	}
	IFighterTask* prior = it->second.prior;
	loans.erase(it);
	if ((prior == nullptr) || prior->IsDead()) {
		return;
	}
	prior->RemoveLoan();
	// A dormant squad with nothing left to wait for ends (a guard slot just stays free)
	if (prior->GetAssignees().empty() && (prior->GetLoanCount() == 0)
		&& (prior->GetFightType() != IFighterTask::FightType::GUARD))
	{
		CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
		militaryMgr->WakeDormant(prior);
		militaryMgr->AbortTask(prior);
	}
}

void CClusterPlanner::RecordFlee(const std::vector<size_t>& members, const SJudge& j, int frame)
{
	// Flee memory: what each member fled from, and when; it moves with the unit and lapses after the horizon
	for (size_t i : members) {
		SFled& f = fled[mates[i].unit->GetId()];
		f.enemies = j.reach;
		f.frame = frame;
	}
}

void CClusterPlanner::PassFledOn(CCircuitUnit* unit, IFighterTask* task, int frame)
{
	// At release: its squad holds what it fled from, with its own durations (never raid defence)
	auto it = fled.find(unit->GetId());
	if ((it == fled.end()) || (frame - it->second.frame > GetHorizonFrames())) {
		return;
	}
	switch (task->GetFightType()) {
		case IFighterTask::FightType::RAID: {
			for (ICoreUnit::Id id : it->second.enemies) {
				static_cast<CRaidTask*>(task)->HoldTarget(id, frame + RAID_HELD_FRAMES);
			}
		} break;
		case IFighterTask::FightType::SCOUT: {
			for (ICoreUnit::Id id : it->second.enemies) {
				static_cast<CScoutTask*>(task)->HoldTarget(id, frame + RAID_HELD_FRAMES);
			}
		} break;
		case IFighterTask::FightType::ATTACK: {
			for (ICoreUnit::Id id : it->second.enemies) {
				CEnemyInfo* enemy = circuit->GetEnemyInfo(id);
				if (enemy != nullptr) {
					static_cast<CAttackTask*>(task)->HoldTarget(enemy, frame);
				}
			}
		} break;
		default: break;
	}
}

/*
 * Walking in: a squad that lent units to a cluster fighting or falling back within the horizon walks its remaining
 * units to it, ordered here; they are pulled in at the join time. The walk ends with the cluster
 */

void CClusterPlanner::UpdateWalkIns(int frame)
{
	std::map<const IFighterTask*, CCluster*> wanted;
	std::map<const IFighterTask*, float> wantedSec;
	for (const auto& kv : loans) {
		IFighterTask* prior = kv.second.prior;
		if ((prior == nullptr) || prior->IsDead() || prior->IsDormant()) {
			continue;
		}
		switch (prior->GetFightType()) {
			case IFighterTask::FightType::RAID:
			case IFighterTask::FightType::RAID_DEFEND:
			case IFighterTask::FightType::ATTACK:
			case IFighterTask::FightType::DEFEND:
				break;
			default:
				continue;
		}
		CCluster* cluster = ClusterOf(kv.first->GetTask());
		if (cluster == nullptr) {
			continue;
		}
		const CCluster::SView& view = cluster->GetView();
		if ((view.verdict == Verdict::HOLD) || (cluster->IsRaidMode() && cluster->GetRaid()->IsEscaping(frame))) {
			continue;  // nothing to join, or a raid group running from its fight
		}
		const ISquadTask* squad = static_cast<const ISquadTask*>(prior);
		const AIFloat3& leaderPos = squad->GetLeaderPos(frame);
		if (!utils::is_valid(leaderPos)) {
			continue;
		}
		const float sec = leaderPos.distance2D(view.centre) / std::max(squad->GetLowestSpeed(), MIN_SPEED);
		if (sec > cfg.horizonSec) {
			continue;
		}
		auto wit = wantedSec.find(prior);
		if ((wit == wantedSec.end()) || (sec < wit->second)) {
			wanted[prior] = cluster;
			wantedSec[prior] = sec;
		}
	}
	// Walks that ended: the squad's own orders back now
	std::vector<IFighterTask*> ended;
	for (const auto& kv : walkIns) {
		if (wanted.find(kv.first) == wanted.end()) {
			ended.push_back(const_cast<IFighterTask*>(kv.first));
		}
	}
	for (IFighterTask* squad : ended) {
		StopWalk(squad, frame);
	}
	// Walks on: straight to the cluster's centre, sent again when it moves on or every WALK_RESEND
	for (const auto& kv : wanted) {
		const IFighterTask* squad = kv.first;
		if (squad->IsDead() || (clusters.find(kv.second) == clusters.end())) {
			continue;  // ended by a StopWalk's update above: OnTaskEnd already let it go
		}
		const AIFloat3& goal = kv.second->GetView().centre;
		auto wit = walkIns.find(squad);
		if (wit == walkIns.end()) {
			walkIns.emplace(squad, SWalk{kv.second, goal, frame});
		} else {
			SWalk& w = wit->second;
			const bool isSame = (w.cluster == kv.second);
			w.cluster = kv.second;
			if (isSame && (goal.SqDistance2D(w.goal) <= SQUARE(WALK_NEW_GOAL)) && (frame < w.frame + WALK_RESEND)) {
				continue;
			}
			w.goal = goal;
			w.frame = frame;
		}
		for (CCircuitUnit* unit : squad->GetAssignees()) {
			if ((unit->Blocker() != nullptr) || (unit->GetTravelAct() == nullptr)) {
				continue;
			}
			unit->GetTravelAct()->StateWait();
			TRY_UNIT(circuit, unit,
				unit->CmdMoveTo(goal, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, frame + FRAMES_PER_SEC * 60);
				unit->CmdWantedSpeed(NO_SPEED_LIMIT);
			)
		}
	}
}

void CClusterPlanner::StopWalk(IFighterTask* squad, int frame)
{
	walkIns.erase(squad);
	if (squad->IsDead() || squad->GetAssignees().empty()) {
		return;
	}
	for (CCircuitUnit* unit : squad->GetAssignees()) {
		ResumeSquadPath(unit);
		unit->ForceUpdate(frame);
	}
	squad->Update();  // its own orders in this pass
	if (!squad->IsDead()) {
		squad->LateUpdate();
	}
}

void CClusterPlanner::RunPending(int frame)
{
	for (int i = 0; (i < FIRST_ORDERS) && !pending.empty(); ++i) {
		CCluster* cluster = pending.front();
		pending.pop_front();
		if (clusters.find(cluster) == clusters.end()) {
			continue;
		}
		if (cluster->IsRaidMode()) {
			cluster->GetView().isUpdateDue = false;  // its raid group's first orders (no polls after)
		}
		IFighterTask* task = cluster->GetTask();
		if (task->GetAssignees().empty()) {
			continue;  // a death or retreat took its last unit: the planner ends it next pass
		}
		task->Update();
		if (!task->IsDead()) {
			task->LateUpdate();
		}
	}
}

/*
 * The debug view and the log
 */

void CClusterPlanner::Draw(CCluster* cluster, int frame, bool isForced)
{
	if (!cfg.isDraw || !circuit->IsDebugLog()) {
		return;
	}
	CCluster::SView& view = cluster->GetView();
	if (!isForced && (frame < view.drawFrame + DRAW_FRAMES)) {
		return;
	}
	view.drawFrame = frame;
	if (!utils::is_valid(view.centre)) {
		return;
	}
	CMap* map = circuit->GetMap();
	Figure* fig = circuit->GetDrawer()->GetFigure();
	if (view.figureId >= 0) {
		fig->Remove(view.figureId);
	}
	// One figure group per cluster, living just past the next redraw: a drawing goes within 0.5 s of its cluster's end
	const int life = DRAW_FRAMES + PASS_FRAMES;
	int group = 0;
	auto line = [&](AIFloat3 p0, AIFloat3 p1, float width) {
		p0.y = map->GetElevationAt(p0.x, p0.z) + 16.f;
		p1.y = map->GetElevationAt(p1.x, p1.z) + 16.f;
		const int id = fig->DrawLine(p0, p1, width, false, life, group);
		if (group == 0) {
			group = id;
		}
	};
	auto circle = [&](const AIFloat3& c, float r, int segments, float width) {
		AIFloat3 prev(c.x + r, c.y, c.z);
		for (int k = 1; k <= segments; ++k) {
			const float a = 2.f * static_cast<float>(M_PI) * k / segments;
			AIFloat3 p(c.x + r * cosf(a), c.y, c.z + r * sinf(a));
			line(prev, p, width);
			prev = p;
		}
	};
	circle(view.centre, view.radius + CIRCLE_MARGIN, CIRCLE_SEGMENTS, 8.f);
	if (utils::is_valid(view.fightPoint)) {
		const float s = 48.f;
		line(AIFloat3(view.fightPoint.x - s, 0.f, view.fightPoint.z - s), AIFloat3(view.fightPoint.x + s, 0.f, view.fightPoint.z + s), 6.f);
		line(AIFloat3(view.fightPoint.x - s, 0.f, view.fightPoint.z + s), AIFloat3(view.fightPoint.x + s, 0.f, view.fightPoint.z - s), 6.f);
	}
	if ((view.verdict == Verdict::FIGHT) && (cluster->GetTarget() != nullptr)) {
		line(view.centre, cluster->GetTarget()->GetPos(), 4.f);
	}
	if ((view.verdict == Verdict::FALL_BACK) && utils::is_valid(view.fallbackPos)) {
		line(view.centre, view.fallbackPos, 4.f);
		circle(view.fallbackPos, 48.f, 8, 4.f);
	}
	for (const auto& kv : walkIns) {
		if (kv.second.cluster != cluster) {
			continue;
		}
		const AIFloat3& from = static_cast<const ISquadTask*>(kv.first)->GetLeaderPos(frame);
		if (utils::is_valid(from)) {
			line(from, view.centre, 2.f);
		}
	}
	for (CCircuitUnit* unit : cluster->GetMembers()) {
		circle(unit->GetPos(frame), 24.f, 6, 2.f);
	}
	if (group != 0) {
		// Raid mode: blue (orange while its raid group escapes)
		const bool isRaidEscape = cluster->IsRaidMode() && cluster->GetRaid()->IsEscaping(frame);
		const AIColor color = cluster->IsRaidMode() ? (isRaidEscape ? AIColor(1.f, 0.6f, 0.1f) : AIColor(0.2f, 0.6f, 1.f))
				: (view.verdict == Verdict::FALL_BACK) ? AIColor(1.f, 0.2f, 0.2f) : AIColor(0.2f, 1.f, 0.2f);
		fig->SetColor(group, color, 255);
	}
	view.figureId = group;
	delete fig;

	// The label: replaced on a verdict change or every LABEL_FRAMES, the old one removed first
	if (isForced || (frame >= view.labelFrame + LABEL_FRAMES)) {
		view.labelFrame = frame;
		if (utils::is_valid(view.labelPos)) {
			circuit->GetDrawer()->DeletePointsAndLines(view.labelPos);
		}
		char text[200];
		snprintf(text, sizeof(text), "C%i %s %.1fx: ours %.0f (+%.0f arriving) / theirs %.0f, %i units from %i squads%s",
				view.id, cluster->IsRaidMode() ? (view.isRaidFallBack ? "RAID (fell back)" : "RAID")
				: CCluster::VerdictName(view.verdict), view.ratio,
				view.ours, view.arriving, view.theirs, static_cast<int>(cluster->GetMembers().size()), view.squadCount,
				(!cluster->IsRaidMode() && view.isCautious) ? ", cautious" : "");
		view.labelPos = view.centre;
		circuit->GetDrawer()->AddPoint(view.labelPos, text);
	}
}

void CClusterPlanner::ClearDraw(CCluster* cluster)
{
	if (!cfg.isDraw || !circuit->IsDebugLog()) {
		return;
	}
	CCluster::SView& view = cluster->GetView();
	if (view.figureId >= 0) {
		Figure* fig = circuit->GetDrawer()->GetFigure();
		fig->Remove(view.figureId);
		delete fig;
		view.figureId = -1;
	}
	if (utils::is_valid(view.labelPos)) {
		circuit->GetDrawer()->DeletePointsAndLines(view.labelPos);
		view.labelPos = -RgtVector;
	}
}

void CClusterPlanner::LogVerdict(const CCluster* cluster, const char* what, int frame) const
{
	if (!circuit->IsDebugLog()) {
		return;
	}
	const CCluster::SView& view = cluster->GetView();
	circuit->DLOG("CLUSTER C%i %s at frame %i: %s %.2fx (start %.2f%s, keep %.2f%s): ours %.0f (+%.0f arriving) /"
			" theirs %.0f, %i units from %i squads, %i enemies in reach, at (%.0f, %.0f)", view.id, what, frame,
			cluster->IsRaidMode() ? (view.isRaidFallBack ? "RAID GROUP (fell back)" : "RAID GROUP")
			: CCluster::VerdictName(view.verdict), view.ratio,
			view.startLine, view.isCautious ? " cautious" : "", view.keepLine, view.isRaidGround ? ", raid defence's" : "",
			view.ours, view.arriving, view.theirs, static_cast<int>(cluster->GetMembers().size()), view.squadCount,
			static_cast<int>(view.reach.size()), view.centre.x, view.centre.z);
}

void CClusterPlanner::LogHold(const SComp& comp, const SJudge& j, int frame, const char* what)
{
	if (!circuit->IsDebugLog()) {
		return;
	}
	// One line when a HOLD (or cornered) contact starts (per lead unit, at most every HOLD_LOG_FRAMES)
	const SMate& lead = mates[comp.mates.front()];
	int& last = holdLogFrames[lead.unit->GetId()];
	if ((last != 0) && (frame - last < HOLD_LOG_FRAMES)) {
		return;
	}
	last = frame;
	circuit->DLOG("CLUSTER %s at frame %i: %.2fx: ours %.0f / theirs %.0f, %i units, %i enemies in reach%s, at"
			" (%.0f, %.0f): nobody lent", what, frame, j.ratio, j.ours, j.theirs, static_cast<int>(comp.mates.size()),
			static_cast<int>(j.reach.size()), utils::is_valid(j.fightPoint) ? "" : " (no fight point)", j.centre.x,
			j.centre.z);
}

void CClusterPlanner::Log()
{
	if (circuit->IsDebugLog() && ((cntFormed > 0) || (cntHolds > 0) || !clusters.empty())) {
		circuit->DLOG("CLUSTER minute: %i formed, %i hold checks, %i fights, %i raid groups, %i fall backs, %i released"
				" falling back, %i cornered, %i clear, %i idle, %i no target, %i stuck, %i lent, %i returned, %i new tasks,"
				" %i merges, %i splits, %i commander joins, %i alive, %i loans",
				cntFormed, cntHolds, cntFights, cntRaid, cntFallBacks, cntFallRelease, cntCornered, cntClear, cntIdle,
				cntNoTarget, cntStuck, cntLent, cntReturned, cntNewTask, cntMerges, cntSplits, cntComm,
				static_cast<int>(clusters.size()), static_cast<int>(loans.size()));
	}
	cntFormed = cntHolds = cntFights = cntRaid = cntFallBacks = cntFallRelease = cntCornered = cntClear = cntIdle
			= cntNoTarget = cntStuck = cntLent = cntReturned = cntNewTask = cntMerges = cntSplits = cntComm = 0;
	// Old HOLD line marks
	const int frame = circuit->GetLastFrame();
	for (auto it = holdLogFrames.begin(); it != holdLogFrames.end();) {
		it = (frame - it->second > HOLD_LOG_FRAMES) ? holdLogFrames.erase(it) : std::next(it);
	}
}

} // namespace circuit
