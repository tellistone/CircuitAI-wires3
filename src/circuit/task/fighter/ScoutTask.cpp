/*
 * ScoutTask.cpp
 *
 *  Created on: Jan 28, 2015
 *      Author: rlcevg
 */

#include "task/fighter/ScoutTask.h"
#include "task/fighter/FleeReach.h"
#include "task/fighter/SquadTask.h"
#include "task/TaskManager.h"
#include "map/MapManager.h"
#include "map/ThreatMap.h"
#include "module/MilitaryManager.h"
#include "setup/SetupManager.h"
#include "terrain/TerrainManager.h"
#include "terrain/path/PathFinder.h"
#include "terrain/path/QueryPathSingle.h"
#include "terrain/path/QueryPathMulti.h"
#include "unit/action/MoveAction.h"
#include "unit/action/FightAction.h"
#include "unit/enemy/EnemyUnit.h"
#include "unit/CircuitUnit.h"
#include "CircuitAI.h"
#include "util/Utils.h"

#include <algorithm>
#include <limits>

#include "spring/SpringMap.h"

#include "AISCommands.h"
#include "Command.h"
//#include "Drawer.h"  // TraceRay

namespace circuit {

using namespace springai;

// A raid stint's gate: armed, on the ground
static bool IsRaidCapable(const CCircuitDef* cdef)
{
	return !cdef->IsAbleToFly() && cdef->IsAttacker();
}

CScoutTask::CScoutTask(ITaskManager* mgr, float powerMod)
		: IFighterTask(mgr, FightType::SCOUT, powerMod)
{
	isRaidView = true;  // CThreatMap raid layers
}

CScoutTask::~CScoutTask()
{
}

bool CScoutTask::CanAssignTo(CCircuitUnit* unit) const
{
	return units.empty() && unit->GetCircuitDef()->IsRoleScout();
}

void CScoutTask::AssignTo(CCircuitUnit* unit)
{
	IFighterTask::AssignTo(unit);

	int squareSize = manager->GetCircuit()->GetPathfinder()->GetSquareSize();
	CCircuitDef* cdef = unit->GetCircuitDef();
	ITravelAction* travelAction;
	if (cdef->IsAttrSiege()) {
		travelAction = new CFightAction(unit, squareSize);
	} else {
		travelAction = new CMoveAction(unit, squareSize);
	}
	unit->PushTravelAct(travelAction);
	travelAction->StateWait();
	unit->SetAllowedToJump(cdef->IsAbleToJump() && cdef->IsAttrJump());
}

void CScoutTask::RemoveAssignee(CCircuitUnit* unit)
{
	manager->GetCircuit()->GetMilitaryManager()->ReleaseScoutSpot(unit);  // other scouts may pick its spot now
	IFighterTask::RemoveAssignee(unit);
	if (units.empty()) {
		OnEmpty();  // ends, or waits dormant for its scout on loan to a cluster
	}
}

void CScoutTask::Start(CCircuitUnit* unit)
{
	Execute(unit, false);
}

void CScoutTask::Update()
{
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();

	if (isRaidPending || (preyDef != nullptr)) {
		const CCircuitDef* prey = preyDef;
		isRaidPending = false;
		preyDef = nullptr;
		if (!units.empty() && !IsFleeing(frame)) {
			CCircuitUnit* unit = *units.begin();
			if (prey != nullptr) {
				circuit->DLOG("SCOUT %s %i raids for good: %s %i undefended in its LOS",
						unit->GetCircuitDef()->GetDef()->GetName(), unit->GetId(), prey->GetDef()->GetName(), preyId);
				JoinRaid(unit);  // the unit leaves: this task aborts
			} else {
				StartRaidStint(unit);  // likewise
			}
			return;
		}
	}

	// Re-decide on every update (was every 2nd update and at most once per second).
	// Floor at the threat map refresh rate: re-deciding faster would only reuse the same threat data.
	if (frame >= lastTouched + THREAT_UPDATE_RATE) {
		lastTouched = frame;
		for (CCircuitUnit* unit : units) {
			// Safety net: a scout with an empty order queue and no travel path is standing still for no reason.
			// The engine sends UnitIdle only once when the queue empties, so re-decide from scratch here.
			bool isStalled = false;
			if ((frame >= lastStallCheck + FRAMES_PER_SEC * 2) && !unit->GetTravelAct()->IsActive() && IsQueryReady(unit)) {
				lastStallCheck = frame;
				auto commands = unit->GetUnit()->GetCurrentCommands();
				isStalled = commands.empty();
				utils::free_clear(commands);
			}
			if (isStalled) {
				position = -RgtVector;  // pick a fresh destination
				lastAttackId = -1;
			}
			if (!IsFleeing(frame)) {
				// Still working the area of its pick (on the way, or fighting there): others keep off its spot and
				// cluster (quota.scout_spot.mex) even after claim_time
				circuit->GetMilitaryManager()->HoldScoutSpot(unit);
			}
			Execute(unit, !isStalled);
		}
	} else {
		for (CCircuitUnit* unit : units) {
			if (unit->IsForceUpdate(frame)) {
				Execute(unit, true);
			}
		}
	}
}

void CScoutTask::OnUnitIdle(CCircuitUnit* unit)
{
	IFighterTask::OnUnitIdle(unit);
	const int frame = manager->GetCircuit()->GetLastFrame();
	if (IsFleeing(frame) || (frame < holdUntil)) {
		return;  // stopped on purpose (at the flee spot, or holding): scouting resumes from here
	}
	if (units.find(unit) != units.end()) {
		RemoveAssignee(unit);
	}
}

void CScoutTask::OnRearmStart(CCircuitUnit* unit)
{
	SetTarget(nullptr);
}

void CScoutTask::Execute(CCircuitUnit* unit, bool isUpdating)
{
	if (unit->Blocker() != nullptr) {
		return;  // Do not interrupt current action
	}

	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = unit->GetPos(frame);

	if (CheckFlee(unit, pos, frame)) {
		return;
	}

	const bool isTargetsFound = FindTarget(unit, pos);

	if (target != nullptr) {
		position = target->GetPos();
		CThreatMap* threatMap = circuit->GetThreatMap();
		const float fireRange = std::max(unit->GetCircuitDef()->GetMaxRange(), (float)threatMap->GetSquareSize());
		auto isSafeAt = [&](const AIFloat3& p) { return !IsInDanger(unit, p); };
		auto attackFrom = [&](const AIFloat3& firePos) {
			const bool wasTravel = unit->GetTravelAct()->IsActive();
			unit->GetTravelAct()->StateWait();
			// Re-issue only when something changed: avoids command spam at the faster update rate
			if (wasTravel || (lastAttackId != target->GetId()) || (frame >= lastAttackFrame + FRAMES_PER_SEC)) {
				lastAttackId = target->GetId();
				lastAttackFrame = frame;
				AttackTarget(unit, firePos, frame);
			}
		};
		const float sqDist = pos.SqDistance2D(position);
		// Only shoot from where we stand if it is in range and safe; otherwise approach along a threat-aware path
		if ((sqDist <= SQUARE(fireRange)) && isSafeAt(pos)) {
			attackFrom(pos);
			return;
		}
		// Just out of range: the approach path works on a coarse grid, so it can end (or count as arrived) a little
		// outside real weapon range, and a new path from here would be empty. If we stand safe and the spot inside
		// range towards the target is safe too, let the engine's attack order close the last stretch itself.
		const float closeRange = fireRange + circuit->GetPathfinder()->GetSquareSize() * 2;
		if ((sqDist > SQUARE(fireRange)) && (sqDist <= SQUARE(closeRange)) && isSafeAt(pos)) {
			const float dist = sqrtf(sqDist);
			AIFloat3 firePos = position + (pos - position) * (fireRange * 0.9f / dist);
			firePos.y = circuit->GetMap()->GetElevationAt(firePos.x, firePos.z);
			if (isSafeAt(firePos)) {
				attackFrom(firePos);
				return;
			}
		}
		lastAttackId = -1;
		if (!IsQueryReady(unit) || !NeedRepath(unit, target->GetId())) {
			return;
		}
		ApproachTarget(unit, pos, fireRange, isUpdating);
		return;
	}

	lastAttackId = -1;
	if ((frame < holdUntil) || !IsQueryReady(unit) || !NeedRepath(unit, -1)) {
		return;
	}

	if (!isTargetsFound) {  // enemyPositions.empty()
		FallbackScout(unit, isUpdating);
		return;
	}

	CCircuitDef* cdef = unit->GetCircuitDef();
	CThreatMap* threatMap = circuit->GetThreatMap();
	const float range = std::max(unit->GetUnit()->GetMaxRange() + threatMap->GetSquareSize() * 2,
								 /*unit->IsUnderWater(frame) ? cdef->GetSonarRadius() : */cdef->GetLosRadius());

	float goalMod = 1.f;
	for (const AIFloat3& ePos : enemyPositions) {
		goalMod = std::max(goalMod, GetThrDistModAt(ePos));
	}
	CPathFinder* pathfinder = circuit->GetPathfinder();
	std::shared_ptr<IPathQuery> query = pathfinder->CreatePathMultiQuery(
			unit, threatMap, frame,
			pos, range * 0.5f, enemyPositions, nullptr, GetPathThreatCap(unit, goalMod));
	pathQueries[unit] = query;
	query->HoldTask(this);

	pathfinder->RunQuery(query, [this, isUpdating](const IPathQuery* query) {
		if (this->IsQueryAlive(query)) {
			this->ApplyTargetPath(static_cast<const CQueryPathMulti*>(query), isUpdating);
		}
	});
}

bool CScoutTask::FindTarget(CCircuitUnit* unit, const AIFloat3& pos)
{
	CCircuitAI* circuit = manager->GetCircuit();
	CMap* map = circuit->GetMap();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	CThreatMap* threatMap = circuit->GetThreatMap();
	STerrainMapArea* area = unit->GetArea();
	CCircuitDef* cdef = unit->GetCircuitDef();
	const bool isAntiStatic = cdef->IsAttrAntiStat();
	const bool notAW = !cdef->HasAntiWater();
	const bool notAA = !cdef->HasAntiAir();
	const float speed = SQUARE(cdef->GetSpeed() * 0.8f / FRAMES_PER_SEC);
	const float maxPower = GetSafeThreat(unit);  // divided by the thr_mod.distance curve at each enemy's spot
	const float weaponRange = cdef->GetMaxRange();
	const int canTargetCat = cdef->GetTargetCategory();
	const int noChaseCat = cdef->GetNoChaseCategory();
	const float range = std::max(unit->GetUnit()->GetMaxRange() + threatMap->GetSquareSize() * 2,
								 /*unit->IsUnderWater(frame) ? cdef->GetSonarRadius() : */cdef->GetLosRadius());
	// quota.scout_to_raid: any scout that can raid (a raid stint's gate)
	const bool isToRaid = circuit->GetMilitaryManager()->IsScoutToRaid() && IsRaidCapable(cdef);
	const float sqLosRadius = SQUARE(cdef->GetLosRadius());
	float minSqDist = SQUARE(range);
	float maxThreat = 0.f;
	float minPower = maxPower;

	const int frame = circuit->GetLastFrame();
	for (auto it = badTargets.begin(); it != badTargets.end();) {
		it = (it->second <= frame) ? badTargets.erase(it) : std::next(it);
	}
	for (auto it = heldTargets.begin(); it != heldTargets.end();) {
		it = (it->second <= frame) ? heldTargets.erase(it) : std::next(it);
	}

	SetTarget(nullptr);  // make adequate enemy->GetTasks().size()
	CEnemyInfo* bestTarget = nullptr;
	CEnemyInfo* worstTarget = nullptr;
	enemyPositions.clear();
	threatMap->SetThreatType(unit);  // shared state for other readers: on the plain layers, as always
	const CCircuitAI::EnemyInfos& enemies = circuit->GetEnemyInfos();
	for (auto& kv : enemies) {
		CEnemyInfo* enemy = kv.second;
		if (enemy->IsHidden() || (enemy->GetTasks().size() > 2)
			|| (!heldTargets.empty() && (heldTargets.find(enemy->GetId()) != heldTargets.end())))  // quota.cluster
		{
			continue;
		}
		const bool isBadTarget = (badTargets.find(enemy->GetId()) != badTargets.end());  // no safe approach found recently
		const AIFloat3& ePos = enemy->GetPos();
		// The raid view, as the scout's other reads; without the enemies by our factory (thr_mod 0 for target picks)
		const float power = std::max(0.f, threatMap->GetThreatAt(unit, ePos) - GetFreeThreatAt(unit, ePos));
		if ((maxPower / GetThrDistModAt(ePos) <= power)
			|| !terrainMgr->CanMoveToPos(area, ePos)
			|| (enemy->GetVel().SqLength2D() >= speed))
		{
			continue;
		}

		int targetCat;
		float defThreat;
		bool isBuilder;
		CCircuitDef* edef = enemy->GetCircuitDef();
		if (edef != nullptr) {
			if (isAntiStatic && edef->IsMobile()) {
				continue;
			}
			targetCat = edef->GetCategory();
			if (((targetCat & canTargetCat) == 0)
				|| (edef->IsAbleToFly() && notAA))
			{
				continue;
			}
			float elevation = map->GetElevationAt(ePos.x, ePos.z);
			if ((notAW && !edef->IsYTargetable(elevation, ePos.y))
				|| (ePos.y - elevation > weaponRange))
			{
				continue;
			}
			defThreat = edef->GetPower();
			isBuilder = edef->IsEnemyRoleAny(CCircuitDef::RoleMask::BUILDER);
		} else {
			if (notAW && (ePos.y < -SQUARE_SIZE * 5)) {
				continue;
			}
			targetCat = UNKNOWN_CATEGORY;
			defThreat = enemy->GetThreat();
			isBuilder = false;
		}

		float sqDist = pos.SqDistance2D(ePos);
		if (isBadTarget) {
			continue;
		}
		// An enemy building in our own sight that we can hit and no armed enemy reaches: raid for good (Update). The
		// plain view: the raid view hides some defenders (raid_thr_mod 0 or 0.1), and a raid group of ours must find
		// it safe too (any threat may already be too much for one weak unit far out)
		if (isToRaid && (edef != nullptr) && !edef->IsMobile() && enemy->IsInLOS() && (sqDist <= sqLosRadius)
			&& (threatMap->GetPlainThreatAt(unit, ePos) <= 0.f))
		{
			preyDef = edef;
			preyId = enemy->GetId();
		}
		if ((minPower > power) && (minSqDist > sqDist)) {
			if (enemy->IsInRadarOrLOS()) {
//				AIFloat3 dir = enemy->GetPos() - pos;
//				float rayRange = dir.LengthNormalize();
//				CUnit::Id hitUID = circuit->GetDrawer()->TraceRay(pos, dir, rayRange, u, 0);
//				if (hitUID == enemy->GetId()) {
					if (((targetCat & noChaseCat) == 0) && !enemy->IsBeingBuilt()) {
						if (isBuilder) {
							bestTarget = enemy;
							minSqDist = sqDist;
							maxThreat = std::numeric_limits<float>::max();
						} else if (maxThreat <= defThreat) {
							bestTarget = enemy;
							minSqDist = sqDist;
							maxThreat = defThreat;
						}
						minPower = power;
					} else if (bestTarget == nullptr) {
						worstTarget = enemy;
					}
//				}
			}
			continue;
		}
		if (sqDist < SQUARE(1000.f)) {  // maxSqDist
			enemyPositions.push_back(ePos);
		}
	}
	if (bestTarget == nullptr) {
		bestTarget = worstTarget;
	}

	if (bestTarget != nullptr) {
		SetTarget(bestTarget);
		return true;
	}
	if (enemyPositions.empty()) {
		return false;
	}

	return true;
	// Return: target=bestTarget, startPos=pos, enemyPositions
}

void CScoutTask::ApplyTargetPath(const CQueryPathMulti* query, bool isUpdating)
{
	const std::shared_ptr<PathInfo>& pPath = query->GetPathInfo();
	CCircuitUnit* unit = query->GetUnit();

	if (!pPath->posPath.empty()) {
		position = pPath->posPath.back();
		ActivatePath(unit, pPath, -1, (GetPathThreatCap(unit) < std::numeric_limits<float>::max()));
	} else {
		FallbackScout(unit, isUpdating);
	}
}

void CScoutTask::FallbackScout(CCircuitUnit* unit, bool isUpdating)
{
	const AIFloat3& pos = unit->GetPos(manager->GetCircuit()->GetLastFrame());
	const AIFloat3& threatPos = unit->GetTravelAct()->IsActive() ? position : pos;
	// NOTE: GetSafeThreat uses max(unit_threat, THREAT_MIN) for no-weapon scouts
	const bool proceed = isUpdating && utils::is_valid(position) && !IsInDanger(unit, threatPos);
	if (!proceed) {
		if (isUpdating && utils::is_valid(position)) {
			// Destination turned dangerous (e.g. an army sits there): don't re-pick it straight away
			manager->GetCircuit()->GetMilitaryManager()->BlockScoutSpot(position, FRAMES_PER_SEC * 10);
		}
		position = PickScoutPosition(unit);
		if (!utils::is_valid(position)) {
			OnNoSafeRoute(unit);
			return;
		}
	}

	RunScoutQuery(unit);
}

void CScoutTask::RunScoutQuery(CCircuitUnit* unit)
{
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = unit->GetPos(frame);

	CPathFinder* pathfinder = circuit->GetPathfinder();
	std::shared_ptr<IPathQuery> query = pathfinder->CreatePathSingleQuery(
			unit, circuit->GetThreatMap(), frame,
			pos, position, pathfinder->GetSquareSize(), nullptr, GetPathThreatCap(unit, GetThrDistModAt(position)));
	pathQueries[unit] = query;
	query->HoldTask(this);

	pathfinder->RunQuery(query, [this](const IPathQuery* query) {
		if (this->IsQueryAlive(query)) {
			this->ApplyScoutPath(static_cast<const CQueryPathSingle*>(query));
		}
	});
}

void CScoutTask::ApplyScoutPath(const CQueryPathSingle* query)
{
	const std::shared_ptr<PathInfo>& pPath = query->GetPathInfo();
	CCircuitUnit* unit = query->GetUnit();
	CCircuitAI* circuit = manager->GetCircuit();
	const bool hasCap = (GetPathThreatCap(unit) < std::numeric_limits<float>::max());

	if (pPath->path.size() > 2) {
		ActivatePath(unit, pPath, -1, hasCap);
		return;
	}

	// The pathfinder checks the cap on every cell next to the start: a scout standing in danger gets no capped
	// route to anywhere. That's the scout's spot, not the destination's fault: flee instead of blocking spots
	const int frame = circuit->GetLastFrame();
	if (CheckFlee(unit, unit->GetPos(frame), frame)) {
		return;
	}

	// The spot is right here (or, on an uncapped cloak route, no route: e.g. still inside the factory): plain move to
	// it if it is safe
	if (utils::is_valid(position) && (!pPath->path.empty() || !hasCap) && !IsInDanger(unit, position)) {
		// NOTE: This runs in a pathfinder callback, which can run inside an allied AI's engine event (shared
		//       pathfinder), where orders are rejected by the server. A one-point path goes through ActivatePath.
		std::shared_ptr<PathInfo> pMove = std::make_shared<PathInfo>();
		pMove->posPath.push_back(position);
		ActivatePath(unit, pMove, -1, false);
		return;
	}

	// No safe route to the spot (danger in the way, e.g. we fled into a pocket), or it turned dangerous: keep scouts
	// off it for a while and scout whatever we can safely reach from here instead. Scouts never head home.
	if (utils::is_valid(position)) {
		circuit->GetMilitaryManager()->BlockScoutSpot(position, FRAMES_PER_SEC * 10);
	}
	OnNoSafeRoute(unit);
}

void CScoutTask::DelayRaidStint()
{
	raidAllowedFrame = manager->GetCircuit()->GetLastFrame() + RAID_DELAY_FRAMES;
}

void CScoutTask::OnNoSafeRoute(CCircuitUnit* unit)
{
	if (IsRaidCapable(unit->GetCircuitDef()) && (manager->GetCircuit()->GetLastFrame() >= raidAllowedFrame)) {
		isRaidPending = true;
		return;
	}
	ExploreNear(unit);
}

CCircuitUnit* CScoutTask::GetSetPieceUnit(int frame) const
{
	CCircuitUnit* unit = units.empty() ? nullptr : *units.begin();
	return ((unit != nullptr) && IsRaidCapable(unit->GetCircuitDef()) && !IsFleeing(frame) && (frame >= raidAllowedFrame))
			? unit : nullptr;
}

ISquadTask* CScoutTask::JoinRaid(CCircuitUnit* unit)
{
	// A raid group of its own, which may merge, rally and take joiners as any
	ISquadTask* task = static_cast<ISquadTask*>(manager->GetCircuit()->GetMilitaryManager()->EnqueueTask(FightType::RAID));
	manager->AssignTask(unit, task);  // the unit leaves: this task aborts
	return task;
}

ISquadTask* CScoutTask::StartRaidStint(CCircuitUnit* unit)
{
	// Until it looks again: its raid group hands the unit back to a new scout task, which picks a spot (the one we
	// just gave up on is blocked for a while)
	ISquadTask* task = JoinRaid(unit);
	CCircuitAI* circuit = manager->GetCircuit();
	circuit->GetMilitaryManager()->SetScoutStint(unit, circuit->GetLastFrame() + RAID_STINT_FRAMES);
	return task;
}

float CScoutTask::GetSafeThreat(CCircuitUnit* unit) const
{
	// The thr_mod.distance curve is applied per judged spot (GetThrDistModAt), not here
	return std::max(manager->GetCircuit()->GetThreatMap()->GetUnitThreat(unit), THREAT_MIN) * powerMod;
}

float CScoutTask::GetPathThreatCap(CCircuitUnit* unit, float goalMod) const
{
	// NOTE: The pathfinder uses the decloak-range array for cloaked units, which is a different scale
	if (IsCloakRoute(unit)) {
		return std::numeric_limits<float>::max();
	}
	// The cap is uniform along the path: use the stricter of start and goal, so a path planned near home
	// doesn't get the bold near-home cap all the way into enemy land (and then trip the look-ahead check)
	CCircuitAI* circuit = manager->GetCircuit();
	return GetSafeThreat(unit) / std::max(GetThrDistModAt(unit->GetPos(circuit->GetLastFrame())), goalMod);
}

void CScoutTask::AttackTarget(CCircuitUnit* unit, const AIFloat3& firePos, int frame)
{
	CCircuitAI* circuit = manager->GetCircuit();
	const int timeout = frame + FRAMES_PER_SEC * 60;
	if (target->GetUnit()->IsCloaked()) {
		TRY_UNIT(circuit, unit,
			unit->CmdAttackGround(position, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, timeout);
		)
	} else if (unit->GetCircuitDef()->IsAttrMelee() || IsCloseIn(unit, target)) {
		unit->Attack(target, timeout, true);  // melee units have to close in anyway, shield divers and always_melee too
	} else {
		TRY_UNIT(circuit, unit,
			unit->GetUnit()->Attack(target->GetUnit(), UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, timeout);
			// Once the target is gone, return to the checked firing spot instead of attack-moving onwards
			unit->CmdMoveTo(firePos, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY | UNIT_COMMAND_OPTION_SHIFT_KEY, timeout);
			unit->CmdWantedSpeed(NO_SPEED_LIMIT);
			unit->CmdSetTarget(target);
		)
	}
}

void CScoutTask::ApproachTarget(CCircuitUnit* unit, const AIFloat3& pos, float fireRange, bool isUpdating)
{
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	CThreatMap* threatMap = circuit->GetThreatMap();
	CPathFinder* pathfinder = circuit->GetPathfinder();
	// End the path inside weapon range; capped so neither the route nor the firing spot is too dangerous
	const float pathRange = std::max(fireRange * 0.9f, (float)pathfinder->GetSquareSize());
	std::shared_ptr<IPathQuery> query = pathfinder->CreatePathSingleQuery(
			unit, threatMap, frame,
			pos, position, pathRange, nullptr, GetPathThreatCap(unit, GetThrDistModAt(position)));
	pathQueries[unit] = query;
	query->HoldTask(this);

	const ICoreUnit::Id targetId = target->GetId();
	pathfinder->RunQuery(query, [this, targetId, isUpdating](const IPathQuery* query) {
		if (this->IsQueryAlive(query)) {
			this->ApplyApproachPath(static_cast<const CQueryPathSingle*>(query), targetId, isUpdating);
		}
	});
}

void CScoutTask::ApplyApproachPath(const CQueryPathSingle* query, ICoreUnit::Id targetId, bool isUpdating)
{
	const std::shared_ptr<PathInfo>& pPath = query->GetPathInfo();
	CCircuitUnit* unit = query->GetUnit();

	if (!pPath->posPath.empty()) {
		ActivatePath(unit, pPath, targetId, (GetPathThreatCap(unit) < std::numeric_limits<float>::max()));
		return;
	}

	// No safe way to get this target: skip it for a while and scout instead
	badTargets[targetId] = manager->GetCircuit()->GetLastFrame() + FRAMES_PER_SEC * 3;
	if ((target != nullptr) && (target->GetId() == targetId)) {
		SetTarget(nullptr);
	}
	FallbackScout(unit, isUpdating);
}

AIFloat3 CScoutTask::PickScoutPosition(CCircuitUnit* unit)
{
	CCircuitAI* circuit = manager->GetCircuit();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();

	// Best-scored mex spot: near the enemy, unseen for longest, not defended by known static enemies
	const AIFloat3 spot = circuit->GetMilitaryManager()->PickScoutSpot(unit, GetSafeThreat(unit));
	if (utils::is_valid(spot)) {
		return spot;
	}
	// Random safe spot, no nearer our base than the scout: never back towards home
	const AIFloat3& pos = unit->GetPos(circuit->GetLastFrame());
	const AIFloat3& basePos = circuit->GetSetupManager()->GetBasePos();
	const float sqBaseDist = pos.SqDistance2D(basePos);
	for (int i = 0; i < 8; ++i) {
		float x = rand() % terrainMgr->GetTerrainWidth();
		float z = rand() % terrainMgr->GetTerrainHeight();
		AIFloat3 rndPos(x, circuit->GetMap()->GetElevationAt(x, z), z);
		rndPos = terrainMgr->GetMovePosition(unit->GetArea(), rndPos);
		if (utils::is_valid(rndPos) && (rndPos.SqDistance2D(basePos) >= sqBaseDist) && !IsInDanger(unit, rndPos)) {
			return rndPos;
		}
	}
	// Last resort: the nearest safe defence point of our frontline cluster; else the caller explores nearby
	const F3Vec& frontPositions = GetSafeFrontPos(unit);
	AIFloat3 frontPos = -RgtVector;
	float minSqDist = std::numeric_limits<float>::max();
	for (const AIFloat3& p : frontPositions) {
		const float sqDist = pos.SqDistance2D(p);
		if (sqDist < minSqDist) {
			minSqDist = sqDist;
			frontPos = p;
		}
	}
	return frontPos;
}

const F3Vec& CScoutTask::GetSafeFrontPos(CCircuitUnit* unit)
{
	// Defence points of our frontline cluster (the one we hold nearest the enemy's lane): safe ones we don't stand at
	static F3Vec frontPositions;  // NOTE: micro-opt
	manager->GetCircuit()->GetMilitaryManager()->FillFrontPos(unit, frontPositions);
	const AIFloat3& pos = unit->GetPos(manager->GetCircuit()->GetLastFrame());
	frontPositions.erase(std::remove_if(frontPositions.begin(), frontPositions.end(), [&](const AIFloat3& p) {
		return (pos.SqDistance2D(p) < SQUARE(FRONT_ARRIVE_DIST)) || IsInDanger(unit, p);
	}), frontPositions.end());
	return frontPositions;
}

const F3Vec& CScoutTask::GetRingSpots(CCircuitUnit* unit, const AIFloat3& pos, bool isOnMap) const
{
	CTerrainManager* terrainMgr = manager->GetCircuit()->GetTerrainManager();
	STerrainMapArea* area = unit->GetArea();
	const float width = terrainMgr->GetTerrainWidth();
	const float height = terrainMgr->GetTerrainHeight();
	static F3Vec spots;  // NOTE: micro-opt
	spots.clear();
	constexpr int DIRS = 16;
	int ring = 0;
	for (float radius = 250.f; radius <= 3000.f; radius += 250.f, ++ring) {
		const float offset = (ring % 2) * 0.5f;  // stagger the rings
		for (int i = 0; i < DIRS; ++i) {
			const float angle = 2.f * static_cast<float>(M_PI) * (i + offset) / DIRS;
			const float x = pos.x + radius * cosf(angle);
			const float z = pos.z + radius * sinf(angle);
			if (isOnMap && ((x < 1.f) || (x > width - 1.f) || (z < 1.f) || (z > height - 1.f))) {
				continue;
			}
			AIFloat3 p(utils::clamp(x, 1.f, width - 1.f), pos.y, utils::clamp(z, 1.f, height - 1.f));
			p = terrainMgr->GetMovePosition(area, p);
			if (utils::is_valid(p) && terrainMgr->CanMoveToPos(area, p)) {
				spots.push_back(p);
			}
		}
	}
	return spots;
}

void CScoutTask::ExploreNear(CCircuitUnit* unit)
{
	// Targets: unseen safe spots around us and our safe frontline spots. One capped query to all of them finds the
	// nearest we can reach without crossing danger, wherever the danger cut us off (picking spot by spot can't)
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = unit->GetPos(frame);
	CMapManager* mapMgr = circuit->GetMapManager();
	static F3Vec targets;  // NOTE: micro-opt
	targets = GetSafeFrontPos(unit);
	for (const AIFloat3& p : GetRingSpots(unit, pos)) {
		if (!mapMgr->IsInLOS(p) && !IsInDanger(unit, p)) {
			targets.push_back(p);
		}
	}
	if (targets.empty()) {
		HoldScout(unit, EXPLORE_HOLD_FRAMES);  // nothing unseen and safe within reach
		return;
	}
	float goalMod = 1.f;
	for (const AIFloat3& p : targets) {
		goalMod = std::max(goalMod, GetThrDistModAt(p));
	}

	CPathFinder* pathfinder = circuit->GetPathfinder();
	std::shared_ptr<IPathQuery> query = pathfinder->CreatePathMultiQuery(
			unit, circuit->GetThreatMap(), frame,
			pos, pathfinder->GetSquareSize(), targets, nullptr, GetPathThreatCap(unit, goalMod));
	pathQueries[unit] = query;
	query->HoldTask(this);

	pathfinder->RunQuery(query, [this](const IPathQuery* query) {
		if (this->IsQueryAlive(query)) {
			CCircuitUnit* unit = query->GetUnit();
			const std::shared_ptr<PathInfo>& pPath = static_cast<const CQueryPathMulti*>(query)->GetPathInfo();
			if (!pPath->posPath.empty()) {
				position = pPath->posPath.back();
				this->ActivatePath(unit, pPath, -1, (GetPathThreatCap(unit) < std::numeric_limits<float>::max()));
			} else {
				this->HoldScout(unit, EXPLORE_HOLD_FRAMES);  // boxed in: everything unseen is behind danger
			}
		}
	});
}

void CScoutTask::ActivatePath(CCircuitUnit* unit, const std::shared_ptr<PathInfo>& pPath, ICoreUnit::Id pathTargetId, bool isCapped)
{
	CCircuitAI* circuit = manager->GetCircuit();
	ITravelAction* travelAct = unit->GetTravelAct();
	travelAct->SetPath(pPath);
	travelAct->StateActivate();
	lastPathFrame = circuit->GetLastFrame();
	lastPathTargetId = pathTargetId;
	isPathCapped = isCapped;
	// Unit actions are only updated every ACTION_UPDATE_RATE frames (staggered) and move actions
	// at most once per second, so a new path could take ~2s to reach the unit. Issue it now.
	travelAct->ResetUpdateTimer();
	// (Path callbacks always run in our own engine event: CPathFinder::DeliverToOwner)
	unit->Update(circuit);
}

bool CScoutTask::NeedRepath(CCircuitUnit* unit, ICoreUnit::Id targetId) const
{
	const int frame = manager->GetCircuit()->GetLastFrame();
	return !unit->GetTravelAct()->IsActive()
		|| (targetId != lastPathTargetId)
		|| (frame >= lastPathFrame + FRAMES_PER_SEC)
		// An uncapped (least-threat) path crosses danger on purpose: don't re-plan it on every update
		|| (isPathCapped && IsPathUnsafe(unit));
}

bool CScoutTask::IsPathUnsafe(CCircuitUnit* unit) const
{
	// (Standing in danger is CheckFlee's: it runs first)
	const std::shared_ptr<PathInfo>& pPath = unit->GetTravelAct()->GetPath();
	if (pPath == nullptr) {
		return false;
	}
	// Check the stretch of path the scout will cover in the next ~2s
	const AIFloat3& pos = unit->GetPos(manager->GetCircuit()->GetLastFrame());
	const float lookAhead = std::max(unit->GetCircuitDef()->GetSpeed() * 2.f, 200.f);
	const float sqLookAhead = SQUARE(lookAhead);
	for (const AIFloat3& p : pPath->posPath) {
		if ((p.SqDistance2D(pos) < sqLookAhead) && IsInDanger(unit, p)) {
			return true;
		}
	}
	return false;
}

float CScoutTask::GetDangerRatio(CCircuitUnit* unit, const AIFloat3& p) const
{
	// The thr_mod.distance curve at the spot is applied here, not in GetSafeThreat
	return manager->GetCircuit()->GetThreatMap()->GetThreatAt(unit, p) * GetThrDistModAt(p) / GetSafeThreat(unit);
}

bool CScoutTask::CheckFlee(CCircuitUnit* unit, const AIFloat3& pos, int frame)
{
	// A cloaked route ignores the plain threat on purpose: cloaked scouts sneak through it
	if (!IsCloakRoute(unit) && IsFleeDanger(unit, pos, frame)) {
		if (!IsFleeing(frame)) {
			CFleeReach* fleeReach = GetActiveFleeReach();
			if ((fleeReach != nullptr) && fleeReach->IsOn() && fleeState->isLapsed) {
				// A held discount lapsed: our reaction time counted on moving now, along the cone's way out
				const AIFloat3 dest = fleeReach->GetEscapePos(*fleeState, pos);
				if (utils::is_valid(dest) && (unit->Blocker() == nullptr)) {
					unit->GetTravelAct()->StateWait();
					TRY_UNIT(manager->GetCircuit(), unit,
						unit->CmdMoveTo(dest, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, frame + FRAMES_PER_SEC * 60);
						unit->CmdWantedSpeed(NO_SPEED_LIMIT);
					)
				}
			}
			DropGoal(unit);
			lastFleeFrame = -FRAMES_PER_SEC;  // plan the run now
		}
		fleeUntil = frame + FLEE_CLEAR_FRAMES;
		// Re-plan twice a second (the danger moves, a turret comes into view), sooner when the run ended
		if (IsQueryReady(unit)
			&& (frame >= lastFleeFrame + (unit->GetTravelAct()->IsActive() ? FRAMES_PER_SEC / 2 : THREAT_UPDATE_RATE)))
		{
			Flee(unit, pos, frame);
		}
		return true;
	}
	if (fleeUntil < 0) {
		return false;
	}
	if ((frame < fleeUntil) && unit->GetTravelAct()->IsActive()) {
		return true;  // keep running along the flee path until clear for long enough, or to its end: a scout never waits
	}
	// Clear: resume scouting from here (position was dropped at the start, so a fresh spot is picked)
	fleeUntil = -1;
	pathQueries.erase(unit);  // a flee path still in flight must not send the scout off afterwards
	return false;
}

void CScoutTask::DropGoal(CCircuitUnit* unit)
{
	// Don't come straight back: the spot picker ignores the mobile enemies that made us run
	if (utils::is_valid(position)) {
		manager->GetCircuit()->GetMilitaryManager()->BlockScoutSpot(position, FRAMES_PER_SEC * 10);
	}
	position = -RgtVector;
	SetTarget(nullptr);
	lastAttackId = -1;
	holdUntil = -1;
	fleePos = -RgtVector;
	pathQueries.erase(unit);  // drop a scouting path still in flight
}

bool CScoutTask::PollFlee(int frame)
{
	CFleeReach* fleeReach = GetActiveFleeReach();
	if ((fleeReach == nullptr) || units.empty()) {
		return false;
	}
	CCircuitUnit* unit = *units.begin();
	if (unit->IsForceUpdate(frame)) {  // OnSuddenThreat: it stands waiting for this
		lastTouched = -THREAT_UPDATE_RATE;
		return true;
	}
	SFleeState& fs = UseFleeState();
	if (!fs.isForce && (frame < fs.pollFrame + fleeReach->GetConfig().pollFrames)) {
		return false;
	}
	fs.pollFrame = frame;
	fleeReach->AddPoll();
	if ((unit->Blocker() != nullptr) || IsCloakRoute(unit)) {
		return false;  // as Execute and CheckFlee
	}
	const AIFloat3& pos = unit->GetPos(frame);
	if (IsFleeDanger(unit, pos, frame)) {
		CheckFlee(unit, pos, frame);  // the same check again (cached this frame): starts the flee, or keeps it on course
		return false;  // no Update needed
	}
	return !IsFleeing(frame) && isPathCapped && unit->GetTravelAct()->IsActive() && IsPathUnsafe(unit);  // NeedRepath
}

void CScoutTask::OnSuddenThreat(const CEnemyInfo* turret, int frame)
{
	CCircuitUnit* unit = units.empty() ? nullptr : *units.begin();
	if ((unit == nullptr) || (unit->Blocker() != nullptr) || IsCloakRoute(unit) || unit->GetCircuitDef()->IsAbleToFly()
		|| (turret->GetThreat() < GetSafeThreat(unit)))  // no danger to it, or barely started
	{
		return;
	}
	const AIFloat3& pos = turret->GetPos();
	const AIFloat3& unitPos = unit->GetPos(frame);
	const float range = turret->GetCircuitDef()->GetGroundRange();
	if (IsFleeing(frame) || (unitPos.SqDistance2D(pos) < SQUARE(range))) {
		// Pursued, or under its fire already: never stop, run (its place is known at once, CFleeChasers)
		if (!IsFleeing(frame)) {
			DropGoal(unit);
		}
		fleeUntil = frame + FLEE_CLEAR_FRAMES;
		Flee(unit, unitPos, frame);
		return;
	}
	auto isReached = [&pos, sqReach = SQUARE(range + DEFAULT_SLACK)](const AIFloat3& p) {
		return utils::is_valid(p) && (p.SqDistance2D(pos) < sqReach);
	};
	ITravelAction* travelAct = unit->GetTravelAct();
	const std::shared_ptr<PathInfo>& pPath = travelAct->GetPath();
	const bool isGoal = isReached(position);
	const bool isPath = travelAct->IsActive() && (pPath != nullptr)
			&& std::any_of(pPath->posPath.begin(), pPath->posPath.end(), isReached);
	if (!isGoal && !isPath) {
		return;
	}
	if (isGoal) {
		DropGoal(unit);
	}
	pathQueries.erase(unit);  // a path in flight doesn't know of it either
	travelAct->StateWait();
	TRY_UNIT(manager->GetCircuit(), unit,
		unit->GetUnit()->Stop();
	)
	holdUntil = frame + THREAT_UPDATE_RATE;  // once it is on the threat map
	unit->ForceUpdate(holdUntil);
	manager->GetCircuit()->DLOG("SCOUT %s %i stops: %s seen in its way", unit->GetCircuitDef()->GetDef()->GetName(),
			unit->GetId(), turret->GetCircuitDef()->GetDef()->GetName());
}

bool CScoutTask::IsFleeDanger(CCircuitUnit* unit, const AIFloat3& pos, int frame)
{
	const float ratio = GetDangerRatio(unit, pos);
	CFleeReach* fleeReach = GetActiveFleeReach();
	if (fleeReach == nullptr) {
		return ratio >= 1.f;
	}
	SFleeState& fs = UseFleeState();
	if (ratio < 1.f) {
		fs.excluded.clear();
		fs.wasHolding = false;
		fs.isForce = false;
		fleeReach->OnDangerCheck(fs, units, false, false, frame);
		return false;
	}
	CCircuitAI* circuit = manager->GetCircuit();
	if (frame >= fs.havenFrame + FRAMES_PER_SEC) {
		fs.haven = circuit->GetMilitaryManager()->GetFleeRefuge(unit, circuit->GetThreatMap()->GetThreatAt(unit, pos), this);
		fs.havenFrame = frame;
	}
	fleeReach->Evaluate(fs, units, position, fs.haven, fleeReach->GetConfig().pollFrames, frame);
	if (!fs.IsHolding()) {
		fleeReach->OnDangerCheck(fs, units, true, true, frame);
		return true;
	}
	const float excl = fleeReach->GetExclThreatAt(fs, unit, pos, false);
	const float threat = std::max(0.f, circuit->GetThreatMap()->GetThreatAt(unit, pos) - excl);
	const bool isDanger = threat * GetThrDistModAt(pos) / GetSafeThreat(unit) >= 1.f;
	fleeReach->OnDangerCheck(fs, units, true, isDanger, frame);
	return fleeReach->IsOn() ? isDanger : true;
}

void CScoutTask::Flee(CCircuitUnit* unit, const AIFloat3& pos, int frame)
{
	lastFleeFrame = frame;
	CCircuitAI* circuit = manager->GetCircuit();

	// Run to an undefended enemy mex (GetFleeMex), else towards a refuge: the nearest of our groups and turrets stronger
	// than the threat here, if nearer than the closest haven, else that haven, else our base. Spots on the map (an edge
	// spot is a corner to be caught in), well clear of the threat (under half the safe level), a real run away (MIN_RUN),
	// that no enemy in sight gets us on the way to (GetLead: never past the enemy, toward a refuge behind it) and no
	// farther from the refuge than we are; else any such spot; else the clear one with the most lead; else the least
	// dangerous spot around
	const float pursuit = circuit->GetThreatMap()->GetThreatAt(unit, pos);
	const AIFloat3 refuge = circuit->GetMilitaryManager()->GetFleeRefuge(unit, pursuit, this);
	const float sqRefugeDist = pos.SqDistance2D(refuge);
	static F3Vec clearSpots;  // NOTE: micro-opt
	static F3Vec awaySpots;  // NOTE: micro-opt
	clearSpots.clear();
	awaySpots.clear();
	AIFloat3 leastSpot = -RgtVector;
	float leastRatio = std::numeric_limits<float>::max();
	// quota.flee_reach.scout_ring: a spot leaves out the enemies the discount leaves out that can't fire on it before
	// we get there (and react)
	const CFleeReach* fleeReach = GetActiveFleeReach();
	const bool isRingExcl = (fleeReach != nullptr) && fleeReach->IsOn() && fleeReach->GetConfig().isScoutRing
			&& (fleeState != nullptr) && fleeState->IsHolding();
	const float speed = std::max(unit->GetCircuitDef()->GetSpeed(), 1.f);
	const CFleeChasers chasers(circuit, pos, speed);
	// Keep to the run while its end is still good: a new one each time makes the scout weave
	if (utils::is_valid(fleePos) && unit->GetTravelAct()->IsActive()
		&& (pos.SqDistance2D(fleePos) >= SQUARE(CFleeChasers::MIN_RUN * 0.5f))
		&& (GetDangerRatio(unit, fleePos) < 0.5f) && (chasers.GetLead(fleePos) > 0.f))
	{
		unit->GetTravelAct()->ResetUpdateTimer();  // its next steps now, as in ActivatePath
		unit->Update(circuit);
		return;
	}
	AIFloat3 leadSpot = -RgtVector;
	float bestLead = std::numeric_limits<float>::lowest();
	for (const AIFloat3& p : GetRingSpots(unit, pos, /*isOnMap*/ true)) {
		float ratio = GetDangerRatio(unit, p);
		if (isRingExcl && (ratio > 0.f)) {
			const float excl = fleeReach->GetExclThreatAtSpot(*fleeState, unit, p, p,
					pos.distance2D(p) / speed + fleeState->tau, false);
			const float threat = circuit->GetThreatMap()->GetThreatAt(unit, p);
			ratio = (threat > 0.f) ? ratio * std::max(0.f, threat - excl) / threat : ratio;
		}
		if ((ratio < 0.5f) && (pos.SqDistance2D(p) >= SQUARE(CFleeChasers::MIN_RUN))) {
			const float lead = chasers.GetLead(p);
			if (lead > bestLead) {
				bestLead = lead;
				leadSpot = p;
			}
			if (lead > 0.f) {
				(p.SqDistance2D(refuge) <= sqRefugeDist ? clearSpots : awaySpots).push_back(p);
			}
		} else if (ratio < leastRatio) {
			leastRatio = ratio;
			leastSpot = p;
		}
	}
	const AIFloat3 mexPos = circuit->GetMilitaryManager()->GetFleeMex(unit, speed);
	if (utils::is_valid(mexPos)) {
		clearSpots.assign(1, mexPos);  // quota.flee_to_mex: the best run is the next raid
	}
	if (clearSpots.empty()) {
		clearSpots.swap(awaySpots);
	}
	if (clearSpots.empty() && utils::is_valid(leadSpot)) {
		clearSpots.push_back(leadSpot);
	}
	if (clearSpots.empty()) {
		if (!utils::is_valid(leastSpot)) {
			return;  // nowhere to go (e.g. still inside the factory): try again shortly
		}
		clearSpots.push_back(leastSpot);
	}

	// Least-threat route (no cap: we stand in danger, every route starts in it) to whichever spot is cheapest to reach.
	// No route (unreachable): nothing to do, the next re-plan tries again
	CPathFinder* pathfinder = circuit->GetPathfinder();
	std::shared_ptr<IPathQuery> query = pathfinder->CreatePathMultiQuery(
			unit, circuit->GetThreatMap(), frame,
			pos, pathfinder->GetSquareSize(), clearSpots);
	pathQueries[unit] = query;
	query->HoldTask(this);

	pathfinder->RunQuery(query, [this](const IPathQuery* query) {
		if (this->IsQueryAlive(query)) {
			const std::shared_ptr<PathInfo>& pPath = static_cast<const CQueryPathMulti*>(query)->GetPathInfo();
			if (!pPath->posPath.empty()) {
				this->ActivatePath(query->GetUnit(), pPath, -1, false);
				fleePos = pPath->posPath.back();
			}
		}
	});
}

void CScoutTask::HoldScout(CCircuitUnit* unit, int frames)
{
	// A standing scout is an easy kill: run to a random safe spot nearby, and look again on arrival. The order also
	// drops the waypoints the engine still holds towards the spot we just gave up. OnUnitIdle keeps the scout
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = unit->GetPos(frame);
	static F3Vec spots;  // NOTE: micro-opt
	spots.clear();
	for (const AIFloat3& p : GetRingSpots(unit, pos, /*isOnMap*/ true)) {
		if ((pos.SqDistance2D(p) <= SQUARE(CFleeChasers::MIN_RUN * 1.1f)) && !IsInDanger(unit, p)
			&& !IsInDanger(unit, (pos + p) * 0.5f))
		{
			spots.push_back(p);
		}
	}
	position = -RgtVector;  // a fresh pick when the hold ends
	unit->GetTravelAct()->StateWait();
	if (spots.empty()) {
		holdUntil = frame + frames;
		TRY_UNIT(circuit, unit,
			unit->GetUnit()->Stop();
		)
		return;
	}
	const AIFloat3 dest = spots[rand() % spots.size()];
	const float speed = std::max(unit->GetCircuitDef()->GetSpeed(), 1.f);
	holdUntil = frame + std::min(frames, static_cast<int>(pos.distance2D(dest) / speed * FRAMES_PER_SEC));
	TRY_UNIT(circuit, unit,
		unit->CmdMoveTo(dest, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, frame + FRAMES_PER_SEC * 60);
		unit->CmdWantedSpeed(NO_SPEED_LIMIT);
	)
}

} // namespace circuit
