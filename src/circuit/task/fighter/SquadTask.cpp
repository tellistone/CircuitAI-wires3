/*
 * SquadTask.cpp
 *
 *  Created on: Jan 23, 2016
 *      Author: rlcevg
 */

#include "task/fighter/SquadTask.h"
#include "task/TaskManager.h"
#include "map/InfluenceMap.h"
#include "map/ThreatMap.h"
#include "module/BuilderManager.h"
#include "module/MilitaryManager.h"
#include "module/Protect.h"
#include "module/SetPiece.h"
#include "setup/SetupManager.h"
#include "task/fighter/FleeReach.h"
#include "task/fighter/FleeMath.h"
#include "terrain/TerrainManager.h"
#include "terrain/path/PathFinder.h"
#include "terrain/path/QueryLineMap.h"
#include "terrain/path/QueryPathSingle.h"
#include "terrain/path/QueryPathMulti.h"
#include "unit/action/TravelAction.h"
#include "unit/enemy/EnemyUnit.h"
#include "unit/CircuitUnit.h"
#include "CircuitAI.h"
#include "util/Utils.h"

#include "spring/SpringMap.h"

#include "AISCommands.h"

namespace circuit {

using namespace springai;

ISquadTask::ISquadTask(ITaskManager* mgr, FightType type, float powerMod)
		: IFighterTask(mgr, type, powerMod)
		, lowestRange(std::numeric_limits<float>::max())
		, highestRange(.0f)
		, lowestSpeed(std::numeric_limits<float>::max())
		, highestSpeed(.0f)
		, leader(nullptr)
		, groupPos(-RgtVector)
		, prevGroupPos(-RgtVector)
		, pPath(std::make_shared<PathInfo>())
		, groupFrame(0)
		, formation(this)
{
	// Squads weigh their own power with the group size bonus (GetCountPowerMod), so they judge threat with the
	// same bonus on the enemy side (IsSquadThreat)
	isSquad = true;
}

ISquadTask::~ISquadTask()
{
}

void ISquadTask::AssignTo(CCircuitUnit* unit)
{
	IFighterTask::AssignTo(unit);
	if (isNewcomerOn && (leader != nullptr)) {
		joinFrames[unit] = manager->GetCircuit()->GetLastFrame();  // joins a group that has units already
	}

	if (leader == nullptr) {
		lowestRange  = unit->GetCircuitDef()->GetMaxRange();
		highestRange = unit->GetCircuitDef()->GetMaxRange();
		lowestSpeed  = unit->GetCircuitDef()->GetSpeed();
		highestSpeed = unit->GetCircuitDef()->GetSpeed();
		leader = unit;
	} else {
		lowestRange  = std::min(lowestRange,  unit->GetCircuitDef()->GetMaxRange());
		highestRange = std::max(highestRange, unit->GetCircuitDef()->GetMaxRange());
		lowestSpeed  = std::min(lowestSpeed,  unit->GetCircuitDef()->GetSpeed());
		highestSpeed = std::max(highestSpeed, unit->GetCircuitDef()->GetSpeed());
		if (IsBetterLeader(unit, leader)) {
			leader = unit;
		}
	}
}

void ISquadTask::RemoveAssignee(CCircuitUnit* unit)
{
	IFighterTask::RemoveAssignee(unit);
	formation.Remove(unit);
	joinFrames.erase(unit);
	if (scoots.erase(unit) > 0) {
		SetScootHold(unit, false);  // leaves the squad mid-scoot (retreat, reassign): its move state back
	}
	leader = nullptr;
	lowestRange = lowestSpeed = std::numeric_limits<float>::max();
	highestRange = highestSpeed = .0f;
	if (units.empty()) {
		return;
	}

	FindLeader(units.begin(), units.end());
}

void ISquadTask::Stop(bool done)
{
	for (const auto& kv : scoots) {
		SetScootHold(kv.first, false);
	}
	scoots.clear();
	IFighterTask::Stop(done);
}

void ISquadTask::OnUnitDestroyed(CCircuitUnit* unit, CEnemyInfo* attacker)
{
	scoots.erase(unit);
	joinFrames.erase(unit);
	IFighterTask::OnUnitDestroyed(unit, attacker);
}

void ISquadTask::Merge(ISquadTask* task)
{
	const std::set<CCircuitUnit*>& rookies = task->GetAssignees();
	IAction::State state = leader->GetTravelAct()->GetState();
	const std::shared_ptr<PathInfo>& lPath = leader->GetTravelAct()->GetPath();
	const int frame = manager->GetCircuit()->GetLastFrame();
	for (CCircuitUnit* unit : rookies) {
		unit->SetTask(this);
		if (isNewcomerOn) {
			joinFrames[unit] = frame;
		}
		unit->GetTravelAct()->SetPath(lPath);
		unit->GetTravelAct()->SetState(state);
	}
	units.insert(rookies.begin(), rookies.end());
	scoots.insert(task->scoots.begin(), task->scoots.end());  // still on hold position: ended (and released) here
	task->scoots.clear();
	attackPower += task->GetAttackPower();
	areaPower += task->GetAreaPower();
	suddenFrame = std::max(suddenFrame, task->suddenFrame);  // a turret it just saw counts for us too
	const std::set<CCircuitUnit*>& sh = task->GetShields();
	shields.insert(sh.begin(), sh.end());

	FindLeader(rookies.begin(), rookies.end());
	task->leader = nullptr;  // its units are ours now, and it is aborted: no pointer left to one that may die first
	manager->GetCircuit()->GetMilitaryManager()->GetProtect()->Transfer(task, this);  // quota.protect: its commit too
}

bool ISquadTask::IsProtecting() const
{
	return static_cast<CMilitaryManager*>(manager)->GetProtect()->IsActing(this);
}

bool ISquadTask::IsInSetPiece() const
{
	return static_cast<CMilitaryManager*>(manager)->GetSetPiece()->Has(this);
}

float ISquadTask::GetHoldSafeThreat() const
{
	return GetSafeThreat() * static_cast<CMilitaryManager*>(manager)->GetSetPiece()->GetHoldMod(this);
}

AIFloat3 ISquadTask::GetWaitPos() const
{
	return static_cast<CMilitaryManager*>(manager)->GetSetPiece()->GetWait(this);
}

AIFloat3 ISquadTask::GetCommitGoal() const
{
	const CMilitaryManager* militaryMgr = static_cast<CMilitaryManager*>(manager);
	const CSetPiece* setPiece = militaryMgr->GetSetPiece();
	return setPiece->Has(this) ? setPiece->GetGoal(this) : militaryMgr->GetProtect()->GetGoal(this);
}

bool ISquadTask::IsRejectedAt(const AIFloat3& pos, float strength) const
{
	manager->GetCircuit()->GetThreatMap()->SetThreatType(leader);  // shared threat-map state: set on every judge
	return IsDangerAt(leader, pos, strength);
}

const AIFloat3& ISquadTask::GetLeaderPos(int frame) const
{
	return (leader != nullptr) ? leader->GetPos(frame) : GetPosition();
}

bool ISquadTask::IsClaimedByNearer(const CEnemyInfo* enemy, const AIFloat3& pos, float sqFreeDist,
		bool isRaidClaim, bool isAttackClaim, int frame) const
{
	static constexpr float CLAIM_NEARER = 0.8f;  // the other group must be under 0.8x our distance to the enemy
	const AIFloat3& ePos = enemy->GetPos();
	const float sqDist = pos.SqDistance2D(ePos);
	if ((sqDist < sqFreeDist) || enemy->GetTasks().empty()) {
		return false;
	}
	// Never inside the base defence radius: there every group in reach defends
	CCircuitAI* circuit = manager->GetCircuit();
	const float baseRange = circuit->GetMilitaryManager()->GetBaseDefRange();
	if ((baseRange > 0.f) && (ePos.SqDistance2D(circuit->GetSetupManager()->GetBasePos()) < SQUARE(baseRange))) {
		return false;
	}
	const float sqClaimDist = sqDist * SQUARE(CLAIM_NEARER);
	for (const IFighterTask* t : enemy->GetTasks()) {
		// Raid claims: raid and raid defence groups alike (CRaidDefendTask is a raid group)
		const FightType ft = t->GetFightType();
		const bool isRaid = (ft == FightType::RAID) || (ft == FightType::RAID_DEFEND);
		if ((t == this) || t->IsDead() || !((isRaidClaim && isRaid) || (isAttackClaim && IsArmyType(ft))))
		{
			continue;
		}
		CCircuitUnit* other = static_cast<const ISquadTask*>(t)->GetLeader();
		if ((other != nullptr) && (other->GetPos(frame).SqDistance2D(ePos) < sqClaimDist)) {
			return true;
		}
	}
	return false;
}

bool ISquadTask::IsMoveCompatible(CCircuitUnit* unit, float speedRatio) const
{
	assert(leader != nullptr);

	CCircuitDef* ldef = leader->GetCircuitDef();
	CCircuitDef* udef = unit->GetCircuitDef();
	const float slower = std::min(ldef->GetSpeed(), udef->GetSpeed());
	const float faster = std::max(ldef->GetSpeed(), udef->GetSpeed());
	if (slower * speedRatio < faster) {
		return false;
	}
	const STerrainMapArea* ourArea = leader->GetArea();
	const STerrainMapArea* newArea = unit->GetArea();
	if ((newArea != nullptr) && ((ourArea == nullptr) || (newArea->percentOfMap < ourArea->percentOfMap))) {
		return false;
	}
	if (udef->IsAmphibious() && (ldef->IsAmphibious() || ldef->IsLander() || ldef->IsFloater())) {
		return true;
	}
	return (ldef->IsAbleToFly() && udef->IsAbleToFly())
		|| (ldef->IsLander() && udef->IsLander())
		|| (ldef->IsFloater() && udef->IsFloater());
}

float ISquadTask::GetLineStep() const
{
	return manager->GetCircuit()->GetThreatMap()->GetSquareSize();
}

float ISquadTask::GetLineThreatAt(AIFloat3& p) const
{
	CTerrainManager::CorrectPosition(p);
	return GetTaskThreatAt(leader, p);  // squad threat when the task judges by it
}

bool ISquadTask::IsBetterLeader(const CCircuitUnit* unit, const CCircuitUnit* current)
{
	// A non-support unit over a support unit (support units fight beside the core: quota.escort), and a group of only
	// support units still has a leader; then the worse mover (a smaller terrain area): the group goes where it can.
	// A leader with no area (aircraft) gives way to any unit of its kind
	const bool isSupport = unit->GetCircuitDef()->IsRoleSupport();
	const bool isCurSupport = current->GetCircuitDef()->IsRoleSupport();
	if (isSupport != isCurSupport) {
		return isCurSupport;
	}
	return (current->GetArea() == nullptr)
		|| ((unit->GetArea() != nullptr) && (unit->GetArea()->percentOfMap < current->GetArea()->percentOfMap));
}

void ISquadTask::FindLeader(decltype(units)::iterator itBegin, decltype(units)::iterator itEnd)
{
	for (; itBegin != itEnd; ++itBegin) {
		CCircuitUnit* ass = *itBegin;
		lowestRange  = std::min(lowestRange,  ass->GetCircuitDef()->GetMaxRange());
		highestRange = std::max(highestRange, ass->GetCircuitDef()->GetMaxRange());
		lowestSpeed  = std::min(lowestSpeed,  ass->GetCircuitDef()->GetSpeed());
		highestSpeed = std::max(highestSpeed, ass->GetCircuitDef()->GetSpeed());
		if ((leader == nullptr) || IsBetterLeader(ass, leader)) {
			leader = ass;
		}
	}
}

ISquadTask::SSpeedMix ISquadTask::GetSpeedMix(CCircuitUnit* unit)
{
	// The unit's own group if it leads an attack or gathering (defend) group: that group joins as a whole
	SSpeedMix mix;
	IUnitTask* task = unit->GetTask();
	if ((task != nullptr) && (task->GetType() == IUnitTask::Type::FIGHTER)) {
		const FightType type = static_cast<IFighterTask*>(task)->GetFightType();
		if (IsArmyType(type) || (type == FightType::DEFEND)) {
			const ISquadTask* squad = static_cast<ISquadTask*>(task);
			if (squad->GetLeader() == unit) {
				return squad->GetSpeedMix();
			}
		}
	}
	mix.Add(unit->GetCircuitDef());
	return mix;
}

ISquadTask::SSpeedMix ISquadTask::GetSpeedMix() const
{
	SSpeedMix mix;
	for (CCircuitUnit* unit : units) {
		mix.Add(unit->GetCircuitDef());
	}
	return mix;
}

void ISquadTask::SSpeedMix::Add(const CCircuitDef* cdef)
{
	if (IsUnarmedSupport(cdef)) {
		return;  // shields join through their walker (CSupportTask), which has its own speed test
	}
	float& slowest = cdef->IsRoleSupport() ? support : core;
	slowest = std::min(slowest, cdef->GetSpeed());
}

bool ISquadTask::IsKeptUpBy(const SSpeedMix& joiner, float speedMin) const
{
	// quota.escort.speed_min: the formation walks at its slowest unit's pace, so a host the joiner's support units keep
	// up with slows down by at most 1 - speedMin
	const float core = GetSpeedMix().core;
	const float none = std::numeric_limits<float>::max();
	return (core == none) || (joiner.support == none) || (joiner.support >= speedMin * core);
}

bool ISquadTask::IsMergeSafe() const
{
	CCircuitAI* circuit = manager->GetCircuit();
	const AIFloat3& pos = leader->GetPos(circuit->GetLastFrame());
	return (circuit->GetInflMap()->GetInfluenceAt(pos) > -INFL_EPS);
}

ISquadTask* ISquadTask::CheckMergeTask()
{
	if (leader == nullptr) {
		return nullptr;  // dormant (units on loan to a cluster) or emptied: nothing to merge
	}
	const ISquadTask* task = nullptr;

	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = leader->GetPos(frame);
	STerrainMapArea* area = leader->GetArea();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	const float sqMaxDistCost = SQUARE(MAX_TRAVEL_SEC * lowestSpeed);
	float metric = std::numeric_limits<float>::max();

	CMilitaryManager* militaryMgr = static_cast<CMilitaryManager*>(manager);
	// quota.set_piece: no merges into or out of its groups (each is committed and timed on its own)
	const CSetPiece* setPiece = militaryMgr->GetSetPiece();
	if (setPiece->Has(this) || (loanCount > 0)) {  // quota.cluster: no merges either way while units are on loan
		return nullptr;
	}
	// quota.protect: a group committed to the commander's fight joins only another committed one, or Merge would hand
	// the commit to a group that is busy elsewhere
	const CProtect* protect = militaryMgr->GetProtect();
	const bool isProtect = IsProtecting();
	const std::set<IFighterTask*>& tasks = militaryMgr->GetTasks(fightType);
	// Attack groups may also join a commander attack (CMilitaryManager::EnqueueCommAttack), off the group list
	static std::vector<const IFighterTask*> candidates;  // NOTE: micro-opt
	candidates.assign(tasks.begin(), tasks.end());
	if (fightType == FightType::ATTACK) {
		const std::set<IFighterTask*>& commAttacks = militaryMgr->GetCommAttacks();
		candidates.insert(candidates.end(), commAttacks.begin(), commAttacks.end());
	}
	for (const IFighterTask* candidate : candidates) {
		if ((candidate == this) || candidate->IsDead() || (candidate->GetLoanCount() > 0) ||
			(candidate->GetAttackPower() < attackPower) ||
			!candidate->CanAssignTo(leader) ||
			(isProtect && !protect->IsActing(candidate)) || setPiece->Has(candidate))
		{
			continue;
		}
		const ISquadTask* candy = static_cast<const ISquadTask*>(candidate);
		if (!candy->IsRoomFor(units.size())) {
			continue;  // anti-heavy: the merged squad would be over its unit type's limit
		}

		const AIFloat3& tp = candy->GetLeaderPos(frame);
		const AIFloat3& taskPos = utils::is_valid(tp) ? tp : pos;

		if (!terrainMgr->CanMoveToPos(area, taskPos)) {  // ensure that path always exists
			continue;
		}

		// Check time-distance to target
		float sqDistCost = pos.SqDistance2D(taskPos);
		if ((sqDistCost >= metric) || (sqDistCost >= sqMaxDistCost)) {
			continue;
		}

		if (!IsSafeMergeLine(candy)) {  // ensure safe passage
			continue;
		}
		task = candy;
		metric = sqDistCost;
	}

	return const_cast<ISquadTask*>(task);
}

bool ISquadTask::IsSafeMergeLine(const ISquadTask* host) const
{
	// Default: the straight line is walkable and has no threat at all
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = leader->GetPos(frame);
	const AIFloat3& tp = host->GetLeaderPos(frame);
	CPathFinder* pathfinder = circuit->GetPathfinder();
	std::shared_ptr<CQueryLineMap> query = std::static_pointer_cast<CQueryLineMap>(
			pathfinder->CreateLineMapQuery(leader, circuit->GetThreatMap(), frame));
	return query->IsSafeLine(pos, utils::is_valid(tp) ? tp : pos);
}

ISquadTask* ISquadTask::GetMergeTask(unsigned int period)
{
	if (updCount % period == 1) {
		return IsMergeSafe() ? CheckMergeTask() : nullptr;
	}
	return nullptr;
}

bool ISquadTask::IsMustRegroup()
{
	// Checked every 16 updates. A regroup in line (the line stands while units walk to their slots) is also looked at
	// on the updates between, only to end it early once the line is whole
	const bool isCheck = (updCount % 16 == 15);
	const bool isLineRegroup = (State::REGROUP == state) && formation.IsOn();
	if ((State::ENGAGE == state) || (!isCheck && !isLineRegroup)) {
		return false;
	}

	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	if (IsNewcomer(leader, frame)) {
		// The leader joined lately (the old one died or left): the old units would be "far" from it and walk to it
		state = State::ROAM;
		return false;
	}
	if (circuit->GetInflMap()->GetInfluenceAt(leader->GetPos(frame)) < -INFL_EPS) {
		state = State::ROAM;
		return false;
	}

	static std::vector<CCircuitUnit*> validUnits;  // NOTE: micro-opt
	static std::vector<CCircuitUnit*> stuckUnits;  // released after the loops over units
//	validUnits.reserve(units.size());
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();;
	// Units the line formation steers and that keep up don't count: the line waits for them, or they catch it up.
	// While it stands for a regroup, only those in their slots: one still walking to its slot counts
	for (CCircuitUnit* unit : units) {
		const bool isInLine = isLineRegroup ? formation.IsInSlot(unit) : formation.IsKeptUp(unit);
		if (!unit->GetCircuitDef()->IsPlane() && !IsRegroupExempt(unit) && !unit->IsPlanted() && !isInLine && !IsNewcomer(unit, frame) &&
			terrainMgr->CanMoveToPos(unit->GetArea(), unit->GetPos(frame)))
		{
			validUnits.push_back(unit);
		}
	}
	if (validUnits.empty()) {
		state = State::ROAM;
		return false;
	}
	// Far from the group: beyond this from groupPos
	const float sqMaxDist = SQUARE(std::max<float>(SQUARE_SIZE * 8 * validUnits.size(), highestRange));
	if (!isCheck) {
		// Between checks: whole once every unit the line steers stands in its slot and the others are near
		bool isWhole = true;
		for (CCircuitUnit* unit : validUnits) {
			if (formation.IsSteered(unit) || (groupPos.SqDistance2D(unit->GetPos(frame)) > sqMaxDist)) {
				isWhole = false;
				break;
			}
		}
		validUnits.clear();
		if (isWhole) {
			state = State::ROAM;
		}
		return !isWhole;
	}

	if (State::REGROUP != state) {
		groupPos = leader->GetPos(frame);
		groupFrame = frame;
	} else if (frame >= groupFrame + FRAMES_PER_SEC * 60) {
		// eliminate buggy units
		for (CCircuitUnit* unit : units) {
			if (unit->GetCircuitDef()->IsPlane() || IsRegroupExempt(unit) || unit->IsPlanted()) {  // planted: "plant", not stuck
				continue;
			}
			const AIFloat3& pos = unit->GetPos(frame);
			const float sqDist = groupPos.SqDistance2D(pos);
			if ((sqDist > sqMaxDist) &&
				((unit->GetTaskFrame() < groupFrame) || !terrainMgr->CanMoveToPos(unit->GetArea(), pos)))
			{
				stuckUnits.push_back(unit);
			}
		}

		validUnits.clear();
		state = State::ROAM;
		ReleaseStuck(stuckUnits);  // may leave leader == nullptr (task aborted): callers check
		return false;
	}

	bool wasRegroup = (State::REGROUP == state);
	state = State::ROAM;
	for (CCircuitUnit* unit : validUnits) {
		const float sqDist = groupPos.SqDistance2D(unit->GetPos(frame));
		if (sqDist > sqMaxDist) {
			state = State::REGROUP;
			break;
		}
	}

	if (!wasRegroup && (State::REGROUP == state)) {
		if (utils::is_equal_pos(prevGroupPos, groupPos) && !leader->IsPlanted()) {
			stuckUnits.push_back(leader);
		}
		prevGroupPos = groupPos;
	}

	validUnits.clear();
	ReleaseStuck(stuckUnits);  // may leave leader == nullptr (task aborted): callers check
	return (leader != nullptr) && (State::REGROUP == state);
}

void ISquadTask::ReleaseStuck(std::vector<CCircuitUnit*>& stuck)
{
	// A unit that looks stuck leaves the squad and goes back to the idle pool, which gives it a new task
	// like a fresh unit (it used to be dropped from the AI for good, left idle where it stood)
	CCircuitAI* circuit = manager->GetCircuit();
	for (CCircuitUnit* unit : stuck) {
		TRY_UNIT(circuit, unit,
			unit->GetUnit()->Stop();
		)
		RemoveAssignee(unit);  // to the idle task; a squad left without units aborts
	}
	stuck.clear();
}

void ISquadTask::LateUpdate()
{
	static std::vector<CCircuitUnit*> stuckUnits;  // NOTE: micro-opt
	const int frame = manager->GetCircuit()->GetLastFrame();
	UpdateNewcomers(frame);
	formation.Update(frame, IsFormationActive(frame), stuckUnits);
	ReleaseStuck(stuckUnits);  // may leave leader == nullptr (task aborted)
}

bool ISquadTask::IsFormationActive(int frame) const
{
	// REGROUP: the regroup in line (CAttackTask::Regroup) stands on a short path; a gather sets the travel to wait
	if (!manager->GetCircuit()->GetMilitaryManager()->GetFormationCfg().isEnable
		|| ((State::ROAM != state) && (State::REGROUP != state))
		|| (leader == nullptr) || !IsFormationAllowed(frame))
	{
		return false;
	}
	// The path the leader walks, not pPath: a short re-plan that the task doesn't walk (ApplyFrontPos) keeps the line.
	// A busy leader (blocker) keeps it too
	ITravelAction* travelAct = leader->GetTravelAct();
	const std::shared_ptr<PathInfo>& path = travelAct->GetPath();
	return travelAct->IsActive() && (path != nullptr) && !path->posPath.empty();
}

bool ISquadTask::IsIdleInLine(CCircuitUnit* unit) const
{
	return formation.IsOn()
		&& unit->GetTravelAct()->IsFormationMoveDone(unit->GetPos(manager->GetCircuit()->GetLastFrame()));
}

bool ISquadTask::IsNewcomer(const CCircuitUnit* unit, int frame) const
{
	auto it = joinFrames.find(const_cast<CCircuitUnit*>(unit));
	return (it != joinFrames.end()) && (frame < it->second + NEWCOMER_FRAMES);
}

void ISquadTask::UpdateNewcomers(int frame)
{
	if (joinFrames.empty() || (leader == nullptr)) {
		return;
	}
	// One that reached the group walks on at the leader's speed, on the leader's path: else it would run on ahead of
	// the group until the next route is sent. A newcomer leader stays one for its time (IsMustRegroup)
	const AIFloat3& leaderPos = leader->GetPos(frame);
	ITravelAction* leaderAct = leader->GetTravelAct();
	for (auto it = joinFrames.begin(); it != joinFrames.end();) {
		CCircuitUnit* unit = it->first;
		if (frame >= it->second + NEWCOMER_FRAMES) {
			it = joinFrames.erase(it);
		} else if ((unit != leader) && (unit->GetPos(frame).SqDistance2D(leaderPos) <= SQUARE(NEWCOMER_NEAR_DIST))) {
			ITravelAction* travelAct = unit->GetTravelAct();
			if ((travelAct != nullptr) && (leaderAct != nullptr) && (travelAct->GetPath() == leaderAct->GetPath())) {
				travelAct->SetSpeed(leaderAct->GetSpeed());
			}
			it = joinFrames.erase(it);
		} else {
			++it;
		}
	}
}

void ISquadTask::ActivePath(float speed)
{
	const int frame = manager->GetCircuit()->GetLastFrame();
	for (CCircuitUnit* unit : units) {
		unit->GetTravelAct()->SetPath(pPath, GetPathSpeed(unit, frame, speed));
		unit->GetTravelAct()->StateActivate();
	}
}

NSMicroPather::TestFunc ISquadTask::GetHitTest() const
{
	const float aimLift = leader->GetCircuitDef()->GetHeight() / 2;  // TODO: Use aim-pos of attacker and enemy
	return MakeHitTest(manager->GetCircuit()->GetTerrainManager(), aimLift);
}

NSMicroPather::TestFunc ISquadTask::MakeHitTest(CTerrainManager* terrainMgr, float aimLift, float targetLift)
{
	// Over the sectors' highest points: a route node knows only its sector (CTerrainManager::IsLineClear)
	const std::vector<STerrainMapSector>& sectors = terrainMgr->GetAreaData()->sector;
	const int sectorXSize = terrainMgr->GetSectorXSize();
	return [&sectors, sectorXSize, aimLift, targetLift](int2 start, int2 end) {  // losTest
		return CTerrainManager::IsLineClear(sectors, sectorXSize, start, end,
				sectors[start.y * sectorXSize + start.x].maxElevation + aimLift,
				sectors[end.y * sectorXSize + end.x].maxElevation + targetLift);
	};
}

bool ISquadTask::IsInDanger(int frame, float fleeShare)
{
	isPathAheadUnsafe = false;
	endangered.clear();
	const float safeThreat = GetEscapeSafeThreat();
	float dangerPower = 0.f;
	for (const SUnitStrength& s : GetUnitStrengths()) {
		const AIFloat3& pos = s.unit->GetPos(frame);
		// Cloaked: unseen, enemies in range can't shoot it (asked last: an engine call)
		if (IsFleeDangerAt(s.unit, pos, safeThreat) && !s.unit->GetUnit()->IsCloaked()) {
			endangered.push_back(s.unit);
			dangerPower += s.power;
		}
	}
	if (!endangered.empty() && (dangerPower >= fleeShare * GetStrengthSum())) {
		return true;
	}

	if (!leader->GetTravelAct()->IsActive()) {
		return false;
	}
	const std::shared_ptr<PathInfo>& path = leader->GetTravelAct()->GetPath();
	if (path == nullptr) {
		return false;
	}
	if (leader->GetUnit()->IsCloaked()) {
		return false;  // a cloaked leader walks through unseen
	}
	// The stretch of path ahead of the leader that the group covers in the next ~4 s: a turret seen after the route was
	// planned is caught before the group walks into its range. Ahead only, from the point nearest the leader on: ground
	// just walked out of doesn't ask for a re-plan
	const AIFloat3& pos = leader->GetPos(frame);
	const float sqLookAhead = SQUARE(GetLookAhead());
	const F3Vec& pts = path->posPath;
	auto it = std::min_element(pts.begin(), pts.end(), [&pos](const AIFloat3& a, const AIFloat3& b) {
		return a.SqDistance2D(pos) < b.SqDistance2D(pos);
	});
	// quota.flee_reach.path_ahead: an enemy the discount leaves out counts at a point only if it can be firing there by
	// the time we get there (and react)
	const bool isArrive = isFleeExclOn && IsFleePathAhead();
	const float speed = std::max(lowestSpeed, 1.f);
	float along = 0.f;
	AIFloat3 prev = pos;
	for (; (it != pts.end()) && (it->SqDistance2D(pos) < sqLookAhead) && !isPathAheadUnsafe; ++it) {
		along += prev.distance2D(*it);
		prev = *it;
		isPathAheadUnsafe = isArrive ? IsFleeDangerAt(leader, *it, safeThreat, along / speed)
				: IsDangerAt(leader, *it, safeThreat);
	}
	return false;
}

bool ISquadTask::IsFleeDanger(int frame, float fleeShare)
{
	isFleeExclOn = false;
	const bool isRawDanger = IsInDanger(frame, fleeShare);
	CFleeReach* fleeReach = GetActiveFleeReach();
	if (fleeReach == nullptr) {
		return isRawDanger;
	}
	SFleeState& fs = UseFleeState();
	if (!isRawDanger) {
		fs.excluded.clear();  // nothing to leave out
		fs.wasHolding = false;
		fs.isForce = false;  // a hit's re-check: nothing to check
		fleeReach->OnDangerCheck(fs, units, false, false, frame);
		return false;
	}
	if (frame >= fs.havenFrame + FRAMES_PER_SEC) {
		fs.haven = GetFleeHaven();
		fs.havenFrame = frame;
	}
	const AIFloat3& goal = (target != nullptr) ? target->GetPos() : position;
	fleeReach->Evaluate(fs, units, goal, fs.haven, fleeReach->GetConfig().pollFrames, frame,
			(fightType == FightType::ATTACK) && fleeReach->GetConfig().isAnySpeed);
	if (!fs.IsHolding()) {
		fleeReach->OnDangerCheck(fs, units, true, true, frame);
		return true;
	}
	isFleeExclOn = true;
	const bool isDanger = IsInDanger(frame, fleeShare);
	fleeReach->OnDangerCheck(fs, units, true, isDanger, frame);
	if (!fleeReach->IsOn()) {
		isFleeExclOn = false;  // log mode: counted, not applied
		IsInDanger(frame, fleeShare);  // endangered and the path ahead as without it
		return true;
	}
	return isDanger;
}

bool ISquadTask::IsFleePollDue(int frame)
{
	CFleeReach* fleeReach = GetActiveFleeReach();
	if ((fleeReach == nullptr) || (leader == nullptr) || units.empty()) {
		return false;
	}
	SFleeState& fs = UseFleeState();
	if (!fs.isForce && (frame < fs.pollFrame + fleeReach->GetConfig().pollFrames)) {
		return false;
	}
	fs.pollFrame = frame;
	fleeReach->AddPoll();
	return true;
}

float ISquadTask::GetFleeKeepExcl(const CEnemyInfo* enemy, const AIFloat3& ePos, bool isTargetPick) const
{
	if (!isFleeExclOn || (fleeState == nullptr) || !fleeState->IsHolding() || (leader == nullptr)) {
		return 0.f;
	}
	// Our firing spot: our range short of it on our way in. We hold it until the target dies at the group's dps
	CCircuitAI* circuit = manager->GetCircuit();
	const AIFloat3& pos = leader->GetPos(circuit->GetLastFrame());
	const float range = leader->GetCircuitDef()->GetMaxRange();
	const float dist = pos.distance2D(ePos);
	const AIFloat3 spot = (dist > range) ? AIFloat3(ePos + (pos - ePos) * (range / dist)) : pos;
	float dps = 0.f;
	for (CCircuitUnit* unit : units) {
		dps += unit->GetCircuitDef()->GetDps();
	}
	// Its health is read in LOS only: out of it, at least its type's full health (the last reading may be old)
	const CCircuitDef* edef = enemy->GetCircuitDef();
	if (!enemy->IsInLOS() && (edef == nullptr)) {
		return 0.f;
	}
	const float health = enemy->IsInLOS() ? enemy->GetHealth() : std::max(enemy->GetHealth(), edef->GetHealth());
	const float arrive = std::max(dist - range, 0.f) / std::max(fleeState->speed, 1.f);
	const float kill = (dps > 0.f) ? health / dps : fleemath::NEVER;
	return manager->GetCircuit()->GetMilitaryManager()->GetFleeReach()->GetExclThreatAtSpot(*fleeState, leader, ePos, spot,
			arrive + kill + fleeState->tau, isTargetPick);
}

bool ISquadTask::IsFleeLapse() const
{
	const CFleeReach* fleeReach = GetActiveFleeReach();
	return (fleeReach != nullptr) && fleeReach->IsOn() && (fleeState != nullptr) && fleeState->isLapsed;
}

void ISquadTask::MoveEscape(int frame)
{
	CCircuitAI* circuit = manager->GetCircuit();
	const AIFloat3 dest = manager->GetCircuit()->GetMilitaryManager()->GetFleeReach()->GetEscapePos(*fleeState, leader->GetPos(frame));
	if (!utils::is_valid(dest)) {
		return;
	}
	for (CCircuitUnit* unit : units) {
		if (unit->Blocker() != nullptr) {
			continue;
		}
		unit->GetTravelAct()->StateWait();
		TRY_UNIT(circuit, unit,
			unit->CmdMoveTo(dest, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, frame + FRAMES_PER_SEC * 60);
			unit->CmdWantedSpeed(NO_SPEED_LIMIT);
		)
	}
}

bool ISquadTask::IsMoving(const CEnemyInfo* enemy)
{
	static constexpr float MOVING_SPEED = 0.5f;
	return enemy->GetVel().SqLength2D() > SQUARE(MOVING_SPEED);
}

float ISquadTask::GetLookAhead() const
{
	return std::max(lowestSpeed * 4.f, 400.f);  // the slowest unit sets the group's pace
}

void ISquadTask::OnSuddenThreat(const CCircuitDef* edef, const AIFloat3& pos, int frame)
{
	static constexpr float SUDDEN_RANGE_MAX = 2000.f;  // long-range artillery isn't a turret beside the target
	if (leader == nullptr) {
		return;
	}
	const auto rangeType = leader->GetCircuitDef()->IsAbleToFly() ? CCircuitDef::RangeType::AIR : CCircuitDef::RangeType::LAND;
	const float range = std::min(edef->GetMaxRange(rangeType), SUDDEN_RANGE_MAX);
	if ((range <= 0.f) || (leader->GetPos(frame).SqDistance2D(pos) >= SQUARE(range + GetLookAhead()))) {
		return;
	}
	suddenFrame = frame;
	leader->ForceUpdate(frame + THREAT_UPDATE_RATE);  // once it is on the threat map; any unit re-plans the group
}

bool ISquadTask::IsInFleeGrace(int frame, bool isMismatch, int graceFrames, float fleeShare)
{
	static constexpr int SUDDEN_GRACE_WINDOW = FRAMES_PER_SEC * 3;
	if (!isMismatch || (graceFrames <= 0)) {
		return false;
	}
	if ((frame < suddenFrame + SUDDEN_GRACE_WINDOW) && (frame >= graceFrame + graceFrames)) {
		graceFrame = frame;
		suddenFrame = -SUDDEN_GRACE_WINDOW;  // one grace per turret seen: a dip in the danger doesn't start another
		return true;
	}
	if ((frame < graceFrame + graceFrames) && IsRespotHopeless(frame, fleeShare)) {
		graceFrame = frame - graceFrames;  // over now
	}
	return frame < graceFrame + graceFrames;
}

bool ISquadTask::IsRespotHopeless(int frame, float fleeShare) const
{
	// Endangered units sent to a RISKY spot (no safe one) stay in danger: the pull-back skips them
	float riskyPower = 0.f;
	for (const SUnitStrength& s : GetUnitStrengths()) {
		if (IsOnFreshSpot(s.unit, frame, true)
			&& (std::find(endangered.begin(), endangered.end(), s.unit) != endangered.end()))
		{
			riskyPower += s.power;
		}
	}
	return (riskyPower > 0.f) && (riskyPower >= fleeShare * GetStrengthSum());
}

void ISquadTask::SetRouteAllowance(IPathQuery* query, float strength, bool isDynamic, bool isMargin, float maxWeight) const
{
	CCircuitAI* circuit = manager->GetCircuit();
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	const float margin = (isMargin && !IsCloakRoute(leader)) ? militaryMgr->GetDangerMargin() : 1.f;
	if (!isDynamic && (margin >= 1.f)) {
		return;
	}
	// The allowance depends only on distance from our base (base bonus, distance curve, near-base scale): sampled here,
	// on this thread, at half-cell steps out to the map diagonal; the route runs on a worker thread
	CPathFinder* pathfinder = circuit->GetPathfinder();
	const AIFloat3& basePos = circuit->GetSetupManager()->GetBasePos();
	const float step = std::max(pathfinder->GetSquareSize() * 0.5f, 1.f);
	const float width = CTerrainManager::GetTerrainWidth();
	const float height = CTerrainManager::GetTerrainHeight();
	const int count = static_cast<int>(sqrtf(width * width + height * height) / step) + 2;
	std::vector<float> allowByDist(count);
	for (int i = 0; i < count; ++i) {
		allowByDist[i] = GetRadialAllowedThreatAt(basePos + AIFloat3((i + 0.5f) * step, 0.f, 0.f), strength);
	}
	query->SetThreatAllowance(std::move(allowByDist), step, basePos, pathfinder->GetPathMapXSize(),
			pathfinder->GetSquareSize(), isDynamic, maxWeight, margin, militaryMgr->GetDangerMarginMod());
}

void ISquadTask::PullBackEndangered(int frame, bool isKeepSpots)
{
	if (frame < pullFrame + FRAMES_PER_SEC) {
		return;
	}
	// Without RISKY spots (IsRiskySpotAllowed), a unit held on one goes too: it stands where nowhere was safe
	const bool isRiskyOut = !IsRiskySpotAllowed();
	auto isRiskyHeld = [&](CCircuitUnit* unit) {
		return isRiskyOut && IsOnFreshSpot(unit, frame, true);
	};
	std::vector<CCircuitUnit*> pulled;
	AIFloat3 safePos(ZeroVector);
	float safePower = 0.f;
	for (const SUnitStrength& s : GetUnitStrengths()) {
		if ((std::find(endangered.begin(), endangered.end(), s.unit) != endangered.end()) || isRiskyHeld(s.unit)) {
			pulled.push_back(s.unit);
			continue;
		}
		const float power = std::max(s.power, 1e-3f);
		safePos += s.unit->GetPos(frame) * power;
		safePower += power;
	}
	if (pulled.empty() || (safePower <= 0.f)) {
		return;  // nobody to pull, or nobody is safe (cloaked-only remainder etc.): nothing to fall back to
	}
	safePos /= safePower;
	CTerrainManager::CorrectPosition(safePos);
	pullFrame = frame;

	CCircuitAI* circuit = manager->GetCircuit();
	for (CCircuitUnit* unit : pulled) {
		if ((unit->Blocker() != nullptr) || (!isRiskyHeld(unit) && IsOnFreshSpot(unit, frame, !isKeepSpots))
			|| IsScooting(unit))
		{
			continue;  // busy, just sent to the least dangerous firing spot (don't bounce it back), or stepping back already
		}
		unit->GetTravelAct()->StateWait();  // re-activated with the group's next path
		TRY_UNIT(circuit, unit,
			unit->CmdMoveTo(safePos, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, frame + FRAMES_PER_SEC * 60);
			unit->CmdWantedSpeed(NO_SPEED_LIMIT);
		)
	}
}

/*
 * Shoot and scoot
 */

float ISquadTask::GetScootMargin(CCircuitUnit* unit) const
{
	CCircuitDef* cdef = unit->GetCircuitDef();
	if (!cdef->IsReloadScoot() || cdef->IsRoleMine() || cdef->IsAbleToFly()) {
		return -1.f;  // mines hide (cloak) instead; aircraft don't walk
	}
	return cdef->GetReloadScootMargin(DEFAULT_SCOOT_MARGIN);
}

bool ISquadTask::IsUnitReloading(CCircuitUnit* unit, int frame) const
{
	return unit->HasWeapon() && !unit->IsWeaponReloaded(frame, unit->GetCircuitDef()->GetReloadScoot());
}

void ISquadTask::OnScootEnd(CCircuitUnit* unit, int frame, bool isEngaged)
{
	unit->ClearTarget();  // IFighterTask::Attack re-orders a unit whose target differs
	if (isEngaged) {
		unit->ForceUpdate(frame);  // Attack now (defend squads only run it every 16 updates otherwise)
	} else {
		Start(unit);  // back on the squad's path; no forced re-plan (attack squads would drop their route)
	}
}

void ISquadTask::UpdateScoots(int frame)
{
	if ((State::ENGAGE != state) || (target == nullptr)) {
		// Fight over (target lost, flee, regroup...): nothing to step away from. End the scoots now, so no unit is
		// left behind on hold position while the squad walks off (a Lance would stay there ~20 s)
		while (!scoots.empty()) {
			EndScoot(scoots.begin(), frame, false);
		}
		return;
	}
	for (CCircuitUnit* unit : units) {  // NOTE: orders can't remove units here (TRY_UNIT defers to Garbage)
		const float margin = GetScootMargin(unit);
		const bool isReloading = (margin >= 0.f) && IsUnitReloading(unit, frame);
		auto it = scoots.find(unit);
		if (it == scoots.end()) {
			// A unit that just turned back doesn't start again: its walk out and back is longer than the walk back
			if (isReloading && (unit->Blocker() == nullptr)) {
				Scoot(unit, nullptr, frame, margin);
			}
			continue;
		}
		if (!isReloading) {
			EndScoot(it, frame, true);  // reloaded enough: back to the fight
			continue;
		}
		// Turn back once walking into fire range takes as long as the reload left, so the unit shoots again as soon
		// as it's ready (a slow unit far back would otherwise lose time on every cycle)
		const float walkBack = unit->GetPos(frame).distance2D(target->GetFightPos()) - GetFireRange(unit);
		if (IsWalkLongerThanReload(unit, frame, walkBack)) {
			EndScoot(it, frame, true);
			continue;
		}
		SScoot& scoot = it->second;
		if ((frame >= scoot.frame + FRAMES_PER_SEC) && (unit->Blocker() == nullptr)) {
			scoot.frame = frame;
			Scoot(unit, &scoot, frame, margin);
		}
	}
}

void ISquadTask::Scoot(CCircuitUnit* unit, SScoot* scoot, int frame, float margin)
{
	CCircuitAI* circuit = manager->GetCircuit();
	const AIFloat3& uPos = unit->GetPos(frame);
	// Out of the target's reach: no new scoot, the unit reloads where it stands. A scooting unit keeps its order (no
	// stop and go at the edge; the turn-back still brings it in on time)
	if (uPos.SqDistance2D(target->GetFightPos()) >= SQUARE(GetTargetGroundRange() + margin)) {
		return;
	}
	// Back can lead into other enemies (flanks, defences behind us): the spot must be no hotter than here, where the
	// target's own threat still counts. Else a new scoot doesn't start, and a running one keeps its order
	const AIFloat3 dest = GetScootSpot(unit, uPos, margin);
	if (GetTaskThreatAt(unit, dest) > GetTaskThreatAt(unit, uPos)) {
		return;
	}

	if (scoot == nullptr) {
		// Too slow to get there and back into fire range before the weapon is ready (short reload, slow unit): it
		// would only lose its spot. Fights on instead
		const float walk = uPos.distance2D(dest) + std::max(dest.distance2D(target->GetFightPos()) - GetFireRange(unit), 0.f);
		if (IsWalkLongerThanReload(unit, frame, walk)) {
			return;
		}
		scoot = &scoots[unit];
		SetScootHold(unit, true);
		OnScootStart(unit);
	} else if (!unit->GetTravelAct()->IsActive() && (scoot->dest.SqDistance2D(dest) < SQUARE(SQUARE_SIZE * 4))) {
		return;  // already sent there (target hasn't moved much): no new orders
	}
	*scoot = {frame, dest};
	unit->GetTravelAct()->StateWait();
	TRY_UNIT(circuit, unit,
		unit->CmdMoveTo(dest, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, frame + FRAMES_PER_SEC * 60);
		unit->CmdWantedSpeed(NO_SPEED_LIMIT);
	)
}

bool ISquadTask::IsRunningAway(CEnemyInfo* enemy, const AIFloat3& pos, float sqSpeed, float sqOutrangeSpeed,
		float ourRange, bool isNoChase)
{
	CCircuitDef* edef = enemy->GetCircuitDef();
	if (isNoChase && (edef != nullptr) && edef->IsEnemyRoleAny(CCircuitDef::RoleMask::RAIDER | CCircuitDef::RoleMask::SCOUT)
		&& (pos.SqDistance2D(enemy->GetPos()) > SQUARE(ourRange)))
	{
		sqSpeed *= SQUARE(NO_CHASE_SPEED_MOD);
		sqOutrangeSpeed = std::min(sqOutrangeSpeed, sqSpeed);
	}
	// A jumper in flight by its walk (GetGroundSpeed): it lands and walks on, so a jump away is no run
	const AIFloat3& eVel = enemy->GetVel();
	const float sqVel = SQUARE(enemy->GetGroundSpeed());
	if ((sqVel < sqOutrangeSpeed) || (eVel.dot2D(pos - enemy->GetPos()) >= 0.f)) {
		return false;  // slow, or not moving away
	}
	if (sqVel >= sqSpeed) {
		return true;
	}
	float eRange;
	return (edef != nullptr) && !edef->IsEnemyRoleAny(OUTRANGE_CHASED_ROLES) && IsGroundDangerDef(edef, false, eRange)
		&& (eRange > ourRange * OUTRANGE_MOD);
}

float ISquadTask::GetTargetGroundRange() const
{
	CCircuitDef* edef = target->GetCircuitDef();
	return (edef != nullptr) ? edef->GetGroundRange() : 0.f;
}

AIFloat3 ISquadTask::GetScootSpot(CCircuitUnit* unit, const AIFloat3& uPos, float margin) const
{
	CCircuitAI* circuit = manager->GetCircuit();
	const AIFloat3& tPos = target->GetFightPos();  // a jumper in flight: where it lands
	AIFloat3 dir = GetScootAnchor(unit, uPos) - tPos;
	dir.y = 0.f;
	if (dir.Length2D() < 1.f) {
		dir = circuit->GetSetupManager()->GetBasePos() - tPos;  // on top of it: towards our base
		dir.y = 0.f;
	}
	const float dirLen = dir.Length2D();
	AIFloat3 dest = uPos;
	if (dirLen > 1.f) {
		dest = tPos + dir * ((GetTargetGroundRange() + margin + 50.f) / dirLen);  // just outside its ground range + margin
	}
	CTerrainManager::CorrectPosition(dest);
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	if (!terrainMgr->CanMoveToPos(unit->GetArea(), dest)) {
		dest = terrainMgr->GetMovePosition(unit->GetArea(), dest);
	}
	return dest;
}

bool ISquadTask::IsWalkLongerThanReload(CCircuitUnit* unit, int frame, float dist) const
{
	const float speed = unit->GetCircuitDef()->GetSpeed() / FRAMES_PER_SEC;  // elmos per frame
	return (speed > 0.f) && (dist / speed >= unit->GetWeaponReloadLeft(frame));
}

void ISquadTask::SetScootHold(CCircuitUnit* unit, bool isHold)
{
	if (unit->IsPlanted()) {
		return;  // "plant" holds it; unplanting restores its move state
	}
	TRY_UNIT(manager->GetCircuit(), unit,
		unit->GetUnit()->SetMoveState(isHold ? 0 : GetMoveState(unit));
	)
}

void ISquadTask::EndScoot(Scoots::iterator it, int frame, bool isEngaged)
{
	CCircuitUnit* unit = it->first;
	scoots.erase(it);
	SetScootHold(unit, false);
	OnScootEnd(unit, frame, isEngaged);
}

/*
 * Threat-capped paths and the squad flee
 */

static constexpr float UNKNOWN_AIR_HEIGHT = 50.f;  // an unidentified blip this far above ground counts as a plane
static constexpr float BLIP_POS_ERROR = 96.f;  // engine default radar error size (ZK keeps it): sideways shift of a blip

bool ISquadTask::IsHighBlip(CMap* map, const AIFloat3& p)
{
	// The blip is shifted sideways by up to BLIP_POS_ERROR, so it must clear the highest ground around it, else a
	// ground unit near a cliff reads as flying. Each read can only make the answer "no", so stop at the first that
	// does: a blip near sea level needs no read, most ground blips one
	if (p.y < UNKNOWN_AIR_HEIGHT) {
		return false;  // not above the water surface: a ship or hover floats at 0 over a deep sea floor
	}
	const float maxX = CTerrainManager::GetTerrainWidth() - 1.f;
	const float maxZ = CTerrainManager::GetTerrainHeight() - 1.f;
	const float offsets[][2] = {{0.f, 0.f}, {1.f, 0.f}, {-1.f, 0.f}, {0.f, 1.f}, {0.f, -1.f},
								{0.7f, 0.7f}, {0.7f, -0.7f}, {-0.7f, 0.7f}, {-0.7f, -0.7f}};
	for (const auto& o : offsets) {
		const float x = std::min(std::max(p.x + o[0] * BLIP_POS_ERROR, 0.f), maxX);
		const float z = std::min(std::max(p.z + o[1] * BLIP_POS_ERROR, 0.f), maxZ);
		if (p.y - map->GetElevationAt(x, z) < UNKNOWN_AIR_HEIGHT) {
			return false;
		}
	}
	return true;
}

float ISquadTask::GetSafeThreat() const
{
	return std::max(GetStrengthSum(), THREAT_MIN) * powerMod * GetCountPowerMod();
}

float ISquadTask::GetPathThreatCap(CCircuitUnit* unit, const AIFloat3& startPos, const F3Vec& goals) const
{
	// The pathfinder skips cells hotter than this. Never below the threat where the unit stands, so a squad already
	// in danger can still walk out through ground no hotter than here
	const float cap = GetPathThreatAllowance(unit, startPos, goals);
	return std::max(cap, GetTaskThreatAt(unit, startPos) + THREAT_MIN);  // on the squad path layer (CPathFinder)
}

float ISquadTask::GetPathThreatAllowance(CCircuitUnit* unit, const AIFloat3& startPos, const F3Vec& goals) const
{
	// One value for the whole route: the squad's strength with the strictest thr_mod.distance and the loosest
	// base_bonus of start and goals (as attack groups do), times GetPathThreatMod
	const float capMod = GetPathThreatMod();
	if ((capMod < 0.f) || IsCloakRoute(unit)) {
		return std::numeric_limits<float>::max();  // off, or cloaked (IsCloakRoute): the pathfinder uses the decloak-range array, a different scale
	}
	CCircuitAI* circuit = manager->GetCircuit();
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	const AIFloat3& basePos = circuit->GetSetupManager()->GetBasePos();
	float curve = GetThrDistModAt(startPos);
	float bonus = militaryMgr->GetBaseThrBonus(basePos.SqDistance2D(startPos));
	for (const AIFloat3& g : goals) {
		curve = std::max(curve, GetThrDistModAt(g));
		bonus = std::max(bonus, militaryMgr->GetBaseThrBonus(basePos.SqDistance2D(g)));
	}
	return GetSafeThreat() * bonus / curve * capMod;
}

void ISquadTask::QueryPath(CCircuitUnit* unit, const AIFloat3& goal, float range, bool isCapped,
		std::function<void (const CQueryPathSingle*)>&& apply)
{
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	const AIFloat3& startPos = unit->GetPos(frame);
	const float maxThreat = isCapped ? GetPathThreatCap(unit, startPos, {goal}) : std::numeric_limits<float>::max();

	CPathFinder* pathfinder = circuit->GetPathfinder();
	std::shared_ptr<IPathQuery> query = pathfinder->CreatePathSingleQuery(
			unit, circuit->GetThreatMap(), frame, startPos, goal, range, nullptr, maxThreat);
	pathQueries[unit] = query;
	query->HoldTask(this);

	pathfinder->RunQuery(query, [this, apply = std::move(apply)](const IPathQuery* query) {
		if (this->IsQueryAlive(query)) {
			apply(static_cast<const CQueryPathSingle*>(query));
		}
	});
}

void ISquadTask::QueryPathMulti(const F3Vec& goals, float range, std::function<void (const CQueryPathMulti*)>&& apply)
{
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	const AIFloat3& startPos = leader->GetPos(frame);

	CPathFinder* pathfinder = circuit->GetPathfinder();
	std::shared_ptr<IPathQuery> query = pathfinder->CreatePathMultiQuery(
			leader, circuit->GetThreatMap(), frame, startPos, range, goals, nullptr,
			GetPathThreatCap(leader, startPos, goals));
	pathQueries[leader] = query;
	query->HoldTask(this);

	pathfinder->RunQuery(query, [this, apply = std::move(apply)](const IPathQuery* query) {
		if (this->IsQueryAlive(query)) {
			apply(static_cast<const CQueryPathMulti*>(query));
		}
	});
}

CEnemyInfo* ISquadTask::FindFleeDanger(float margin, bool isGunship, float& dangerThreat) const
{
	// An unidentified blip counts while it moves and sits low
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	const AIFloat3& leaderPos = leader->GetPos(frame);
	float squadRadius = 0.f;  // no unit is further than this from the leader
	for (CCircuitUnit* unit : units) {
		squadRadius = std::max(squadRadius, leaderPos.distance2D(unit->GetPos(frame)));
	}

	CEnemyInfo* danger = nullptr;
	float minSqDist = std::numeric_limits<float>::max();
	dangerThreat = 0.f;
	for (auto& kv : circuit->GetEnemyInfos()) {
		CEnemyInfo* enemy = kv.second;
		float range;  // its ground/water weapon range; 0 for an unidentified blip (the margin only)
		if (!IsGroundDanger(enemy, isGunship, range)) {
			continue;  // can't act or shoot the squad: enemy AA, aircraft, a parked blip, ...
		}
		const AIFloat3& ePos = enemy->GetPos();
		const float reach = range + GetDangerStart(enemy) + margin;
		if (leaderPos.SqDistance2D(ePos) > SQUARE(reach + squadRadius)) {
			continue;  // out of reach of every unit
		}
		float sqDist = std::numeric_limits<float>::max();  // to the nearest squad unit
		for (CCircuitUnit* unit : units) {
			sqDist = std::min(sqDist, unit->GetPos(frame).SqDistance2D(ePos));
		}
		if ((sqDist > SQUARE(reach)) || ((enemy->GetCircuitDef() == nullptr) && IsHighBlip(circuit->GetMap(), ePos))) {
			continue;  // out of reach, or a high blip: a plane
		}
		if (IsFleeIgnored(enemy)) {
			continue;
		}
		dangerThreat += GetFleeThreat(enemy);
		if (sqDist < minSqDist) {
			minSqDist = sqDist;
			danger = enemy;
		}
	}
	return danger;
}

float ISquadTask::GetFleeThreat(CEnemyInfo* enemy) const
{
	return enemy->GetThreat();
}

bool ISquadTask::IsFleeCovered(const AIFloat3& pos, float enemyThreat, float allyThreat, float allyRadius,
		CCircuitDef::RoleT ownRole) const
{
	// As CArtilleryTask::HasCover: each unit's power with its pwr_mod, scaled by sqrt(health %) as squad strength
	// is. When the army leaves or dies, or the enemy outgrows it, the cover goes.
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	// The list the influence map last refreshed (every few frames): a forced refresh would re-create every allied
	// unit's entry each time a squad looks. A unit that died since counts 0 (no health)
	const float sqRadius = SQUARE(allyRadius);
	float cover = 0.f;
	for (auto& kv : circuit->GetFriendlyUnits()) {
		CAllyUnit* ally = kv.second;
		CCircuitDef* adef = ally->GetCircuitDef();
		if ((adef == nullptr) || !adef->IsAttacker() || adef->IsAbleToFly()
			|| (adef->IsMobile() ? (adef->GetMainRole() == ownRole) : !IsStaticDefence(adef)))
		{
			continue;
		}
		const AIFloat3& allyPos = ally->GetPos(frame);
		if (utils::is_valid(allyPos) && (allyPos.SqDistance2D(pos) <= sqRadius)) {
			cover += GetCoverPower(ally);
			if (cover - enemyThreat >= allyThreat) {
				return true;
			}
		}
	}
	return false;
}

const AIFloat3* ISquadTask::FindFleeGoal(const AIFloat3& dangerPos)
{
	CCircuitAI* circuit = manager->GetCircuit();
	circuit->GetMilitaryManager()->FillSafePos(leader, fleeSpots);
	const AIFloat3& basePos = circuit->GetSetupManager()->GetBasePos();
	if (circuit->GetTerrainManager()->CanMoveToPos(leader->GetArea(), basePos)) {
		fleeSpots.push_back(basePos);
	}
	return PickFleeSpot(leader->GetPos(circuit->GetLastFrame()), dangerPos, fleeSpots);
}

bool ISquadTask::UpdateFlee(float margin, float endMargin, bool isGunship, float allyThreat, float allyRadius,
		CCircuitDef::RoleT ownRole)
{
	if (leader == nullptr) {
		return false;
	}
	CEnemyInfo* danger = nullptr;
	if (margin >= 0.f) {
		float dangerThreat;
		danger = FindFleeDanger(isFleeing ? endMargin : margin, isGunship, dangerThreat);
		// A running flee needs quota.attack_keep_threat x the threat covered to stop: no flip at the cover line
		const float keep = isFleeing ? manager->GetCircuit()->GetMilitaryManager()->GetAttackKeepThreat() : 1.f;
		if ((danger != nullptr) && (allyThreat >= 0.f) && IsFleeCovered(leader->GetPos(manager->GetCircuit()->GetLastFrame()),
				dangerThreat * keep, allyThreat, allyRadius, ownRole))
		{
			danger = nullptr;
		}
	}

	if (danger == nullptr) {
		if (isFleeing) {
			isFleeing = false;
			pathQueries.erase(leader);  // drop a flee path still in flight: it must not send the squad off afterwards
			OnFleeEnd();
			if (State::DISENGAGE == state) {
				state = State::ROAM;  // danger gone: back to normal work on this update
			}
		}
		return false;
	}

	const int frame = manager->GetCircuit()->GetLastFrame();
	if ((isFleeing && (frame < fleeReplanFrame)) || !IsQueryReady(leader)) {
		return true;  // already on the way
	}
	isFleeing = true;
	fleeReplanFrame = frame + FLEE_REPLAN_FRAMES;
	FleeFrom(danger->GetPos());  // not Flee: attack and raid tasks have their own Flee(int frame), which would hide it
	return true;
}

#ifdef DEBUG_VIS
void ISquadTask::Log()
{
	IFighterTask::Log();

	CCircuitAI* circuit = manager->GetCircuit();
	circuit->LOG("pPath: %i | size: %i | TravelAct: %i", pPath.get(), pPath ? pPath->posPath.size() : 0,
			leader->GetTravelAct()->GetState());
	formation.Log();
}
#endif

} // namespace circuit
