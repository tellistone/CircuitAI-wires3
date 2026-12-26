/*
 * DefendTask.cpp
 *
 *  Created on: Feb 12, 2016
 *      Author: rlcevg
 */

#include "task/fighter/DefendTask.h"
#include "task/TaskManager.h"
#include "map/InfluenceMap.h"
#include "map/ThreatMap.h"
#include "module/MilitaryManager.h"
#include "module/Protect.h"
#include "module/RaidDefence.h"
#include "setup/SetupManager.h"
#include "terrain/TerrainManager.h"
#include "terrain/path/PathFinder.h"
#include "terrain/path/QueryPathSingle.h"
#include "terrain/path/QueryPathMulti.h"
#include "unit/action/FightAction.h"
#include "unit/action/MoveAction.h"
#include "unit/enemy/EnemyUnit.h"
#include "unit/CircuitUnit.h"
#include "CircuitAI.h"
#include "util/Utils.h"

#include "spring/SpringMap.h"

#include "OOAICallback.h"
#include "AISCommands.h"

#include <algorithm>

namespace circuit {

using namespace springai;

static constexpr size_t PATROL_NEAREST = 4;  // solo hunters patrol among this many held cluster points nearest them

CDefendTask::CDefendTask(ITaskManager* mgr, const AIFloat3& position,
						 FightType check, FightType promote, float maxPower, float powerMod)
		: ISquadTask(mgr, FightType::DEFEND, powerMod)
		, check(check)
		, promote(promote)
		, maxPower(maxPower * powerMod)
{
	this->position = position;
}

CDefendTask::~CDefendTask()
{
}

bool CDefendTask::CanAssignTo(CCircuitUnit* unit) const
{
	if (isSolo || IsGathered() || (static_cast<CDefendTask*>(unit->GetTask())->GetPromote() != promote)) {
		return false;
	}
	const CCircuitDef* cdef = unit->GetCircuitDef();
	const CCircuitDef* ldef = leader->GetCircuitDef();
	return (promote != FightType::RAID) || (cdef == ldef)
			|| (std::max(cdef->GetSquadSize(), ldef->GetSquadSize()) <= 1);  // a squad is of one type, as a raid group is
}

bool CDefendTask::IsSquad() const
{
	return (promote != FightType::RAID) || (leader == nullptr)
			|| (units.size() >= leader->GetCircuitDef()->GetSquadSize());
}

void CDefendTask::AssignTo(CCircuitUnit* unit)
{
	ISquadTask::AssignTo(unit);
	CCircuitDef* cdef = unit->GetCircuitDef();
	attackCost += cdef->GetCostM();
	highestRange = std::max(highestRange, cdef->GetLosRadius());

	int squareSize = manager->GetCircuit()->GetPathfinder()->GetSquareSize();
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

void CDefendTask::RemoveAssignee(CCircuitUnit* unit)
{
	ISquadTask::RemoveAssignee(unit);
	attackCost = std::max(attackCost - unit->GetCircuitDef()->GetCostM(), 0.f);
	if (leader == nullptr) {
		OnEmpty();  // ends, or waits dormant for units on loan to a cluster
	}
}

void CDefendTask::Start(CCircuitUnit* unit)
{
	CCircuitAI* circuit = manager->GetCircuit();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	AIFloat3 pos = utils::get_radial_pos(position, SQUARE_SIZE * 32);
	CTerrainManager::CorrectPosition(pos);
	pos = terrainMgr->FindBuildSite(unit->GetCircuitDef(), pos, 300.0f, UNIT_COMMAND_BUILD_NO_FACING);

	TRY_UNIT(circuit, unit,
		unit->CmdFightTo(pos, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, circuit->GetLastFrame() + FRAMES_PER_SEC * 60);
		unit->CmdWantedSpeed(NO_SPEED_LIMIT);
	)
}

void CDefendTask::Update()
{
	++updCount;

	/*
	 * Promote task if possible
	 */
	CMilitaryManager* militaryMgr = static_cast<CMilitaryManager*>(manager);
	// quota.protect: committed to a fight, the gathering group leaves at once as a new group, which is committed instead
	CProtect* protect = militaryMgr->GetProtect();
	const bool isProtect = IsProtecting();
	if (isSolo) {
		CCircuitUnit* unit = leader;
		// quota.solo_hunt: the one-off switch is over, the unit joins the army as any attack-bound unit
		if (militaryMgr->IsSoloHuntOver()) {
			manager->AssignTask(unit, militaryMgr->EnqueueAttackBound(unit));  // RemoveAssignee aborts this task
			return;
		}
		// quota.protect committed it: it leaves as a one-unit attack group, which is committed instead and acts on the
		// protect as any; once that group no longer protects, the unit hunts alone again (UpdateSoloHunt)
		if (isProtect) {
			IFighterTask* task = militaryMgr->EnqueueTask(FightType::ATTACK);
			protect->Transfer(this, task);  // before the unit leaves: leaving ends this task
			militaryMgr->NoteSoloCommit(unit);
			manager->AssignTask(unit, task);
			return;
		}
	}
	if (!isSolo && (isProtect || (updCount % 32 == 1))) {
		IFighterTask* task = nullptr;
		if (isProtect) {
			task = militaryMgr->EnqueueTask(promote);
			protect->Transfer(this, task);  // before the units leave: the last one leaving ends this task
		} else if (IsGathered()) {
			task = militaryMgr->EnqueueTask(promote);  // big enough: leave as a new group
		} else if ((IsSquad() && !militaryMgr->GetTasks(check).empty())
			|| (IsArmyType(promote) && std::any_of(ARMY_TYPES.begin(), ARMY_TYPES.end(), [militaryMgr](FightType type) {
				return !militaryMgr->GetTasks(type).empty();  // the army is out, on the ground or in the air
			})))
		{
			// Attack-bound groups reinforce the nearest army they can join; with none, leave as a small group
			if (promote == FightType::ATTACK) {
				task = militaryMgr->EnqueueReinforce(leader, attackPower);
			} else if (promote == FightType::GUNSHIP) {
				task = militaryMgr->EnqueueGunshipReinforce(leader, attackPower);
			}
			if (task == nullptr) {
				task = militaryMgr->EnqueueTask(promote);
			}
		}
		if (task != nullptr) {
			decltype(units) tmpUnits = units;
			for (CCircuitUnit* unit : tmpUnits) {
				manager->AssignTask(unit, task);
			}
//			manager->DoneTask(this);  // NOTE: RemoveAssignee() will abort task
			return;
		}
	}

	/*
	 * Merge tasks if possible
	 */
	ISquadTask* task = isSolo ? nullptr : GetMergeTask();
	if (task != nullptr) {
		task->Merge(this);
		units.clear();
		manager->AbortTask(this);
		return;
	}

	/*
	 * No regroup
	 */
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	UpdateScoots(frame);  // reload_scoot: step out of reach right after a shot
	// A solo hunter quota.raid_defence anchors decides each second, as a raid group does (and at once when the plan
	// moves its spot); others every 16 updates
	const bool isAnchored = isSolo && (militaryMgr->GetRaidDefence()->FindAnchor(leader) != nullptr);
	bool isExecute = isAnchored ? (frame >= lastTouched + FRAMES_PER_SEC) : (updCount % 16 == 2);
	if (!isExecute) {
		for (CCircuitUnit* unit : units) {
			isExecute |= unit->IsForceUpdate(frame);
		}
		if (!isExecute) {
			return;
		}
	}
	lastTouched = frame;

	/*
	 * Update target
	 */
	const bool isTargetsFound = FindTarget();

	const AIFloat3& startPos = leader->GetPos(frame);
	state = State::ROAM;
	if ((target != nullptr) || isTargetsFound) {
		// FIXME: 300.f ~ slack. Defenders must not jiggle near base
		if (position.SqDistance2D(startPos) < SQUARE(highestRange + 300.f)) {
			state = State::ENGAGE;
			if (!LeadTarget(frame)) {
				Attack(frame);
			}
			return;
		}
	}

	if (!IsQueryReady(leader)) {
		return;
	}

	if (!isTargetsFound) {  // enemyPositions.empty()
		if (isSolo) {
			FallbackPatrol();
		} else {
			FallbackFrontPos();
		}
		return;
	}

	CThreatMap* threatMap = circuit->GetThreatMap();
	const float eps = threatMap->GetSquareSize() * 2.f;
	const float pathRange = std::max(highestRange - eps, eps);

	CPathFinder* pathfinder = circuit->GetPathfinder();
	std::shared_ptr<IPathQuery> query = pathfinder->CreatePathMultiQuery(
			leader, threatMap, frame,
			startPos, pathRange, enemyPositions);
	pathQueries[leader] = query;
	query->HoldTask(this);

	pathfinder->RunQuery(query, [this](const IPathQuery* query) {
		if (this->IsQueryAlive(query)) {
			this->ApplyTargetPath(static_cast<const CQueryPathMulti*>(query));
		}
	});
}

void CDefendTask::Merge(ISquadTask* task)
{
	const std::set<CCircuitUnit*>& rookies = task->GetAssignees();
	for (CCircuitUnit* unit : rookies) {
		unit->SetTask(this);
	}
	units.insert(rookies.begin(), rookies.end());
	CDefendTask* other = static_cast<CDefendTask*>(task);
	maxPower = std::max(maxPower, other->GetMaxPower());
	maxCost = std::max(maxCost, other->GetMaxCost());
	attackPower += task->GetAttackPower();
	attackCost += other->GetAttackCost();
	areaPower += task->GetAreaPower();
	const std::set<CCircuitUnit*>& sh = task->GetShields();
	shields.insert(sh.begin(), sh.end());
}

bool CDefendTask::FindTarget()
{
	CCircuitAI* circuit = manager->GetCircuit();
	CMap* map = circuit->GetMap();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	CThreatMap* threatMap = circuit->GetThreatMap();
	CInfluenceMap* inflMap = circuit->GetInflMap();
	const AIFloat3& pos = leader->GetPos(circuit->GetLastFrame());
	STerrainMapArea* area = leader->GetArea();
	CCircuitDef* cdef = leader->GetCircuitDef();
	const bool notAW = !cdef->HasAntiWater();
	const bool notAA = !cdef->HasAntiAir();
	const float maxPower = attackPower * powerMod * GetCountPowerMod();  // divided by the thr_mod.distance curve at each enemy's spot
	const float weaponRange = cdef->GetMaxRange();
	const int canTargetCat = cdef->GetTargetCategory();
	const int noChaseCat = cdef->GetNoChaseCategory();

	const AIFloat3& basePos = circuit->GetSetupManager()->GetBasePos();
	const float baseRange = circuit->GetMilitaryManager()->GetBaseDefRange();
	const float sqBaseRange = SQUARE(baseRange);
	// quota.raid_defence: an anchored solo hunter interposes, not chases: it hunts only within riot_leash x its range of
	// its spot
	const CRaidDefence* raidDefence = circuit->GetMilitaryManager()->GetRaidDefence();
	const CRaidDefence::SAnchor* anchor = isSolo ? raidDefence->FindAnchor(leader) : nullptr;
	const float sqLeash = SQUARE(weaponRange * raidDefence->GetConfig().riotLeash);

	CEnemyInfo* bestTarget = nullptr;
	float minSqDist = std::numeric_limits<float>::max();

	SetTarget(nullptr);  // make adequate enemy->GetTasks().size()
	enemyPositions.clear();
	threatMap->SetThreatType(leader);  // shared threat-map state: set on every pick
	const CCircuitAI::EnemyInfos& enemies = circuit->GetEnemyInfos();
	for (auto& kv : enemies) {
		CEnemyInfo* enemy = kv.second;
		if (enemy->IsHidden() || (enemy->GetTasks().size() > 2)) {
			continue;
		}

		const AIFloat3& ePos = enemy->GetPos();
		if ((inflMap->GetAllyDefendInflAt(ePos) < INFL_EPS)
			|| !terrainMgr->CanMoveToPos(area, ePos)
			|| ((anchor != nullptr) && (anchor->spot.SqDistance2D(ePos) > sqLeash)))
		{
			continue;
		}

		const float sqEBDist = basePos.SqDistance2D(ePos);
		float checkPower = maxPower / GetThrDistModAt(ePos);
		if (sqEBDist < sqBaseRange) {
			checkPower *= circuit->GetMilitaryManager()->GetBaseThrBonus(sqEBDist);  // quota.thr_mod.base_bonus near base
		}
		if (checkPower <= GetTargetThreatAt(leader, ePos)) {
			continue;
		}

		CCircuitDef* edef = enemy->GetCircuitDef();
		if (edef != nullptr) {
			if (((edef->GetCategory() & canTargetCat) == 0)
				|| ((edef->GetCategory() & noChaseCat) != 0)
				|| (edef->IsAbleToFly() && notAA))
			{
				continue;
			}
			float elevation = map->GetElevationAt(ePos.x, ePos.z);
			if ((notAW && !edef->IsYTargetable(elevation, ePos.y))
				|| (ePos.y - elevation > weaponRange)
				/*|| enemy->IsBeingBuilt()*/)
			{
				continue;
			}
		} else {
			if (notAW && (ePos.y < -SQUARE_SIZE * 5)) {
				continue;
			}
		}

		float sqDist = pos.SqDistance2D(ePos);
		if (minSqDist > sqDist) {
			minSqDist = sqDist;
			bestTarget = enemy;
		}
		enemyPositions.push_back(ePos);
	}

	if (bestTarget != nullptr) {
		SetTarget(bestTarget);
		position = target->GetPos();
	}
	if (enemyPositions.empty()) {
		return false;
	}

	return true;
	// Return: target, startPos=leader->pos, enemyPositions
}

void CDefendTask::ApplyTargetPath(const CQueryPathMulti* query)
{
	pPath = query->GetPathInfo();

	if (!pPath->posPath.empty()) {
		ActivePath(lowestSpeed);
	} else {
		Fallback();
	}
}

void CDefendTask::FallbackFrontPos()
{
	CCircuitAI* circuit = manager->GetCircuit();
	circuit->GetMilitaryManager()->FillFrontPos(leader, urgentPositions);
	if (urgentPositions.empty()) {
		FallbackBasePos();
		return;
	}

	const int frame = circuit->GetLastFrame();
	const AIFloat3& startPos = leader->GetPos(frame);
	const float pathRange = DEFAULT_SLACK * 4;

	CPathFinder* pathfinder = circuit->GetPathfinder();
	std::shared_ptr<IPathQuery> query = pathfinder->CreatePathMultiQuery(
			leader, circuit->GetThreatMap(), frame,
			startPos, pathRange, urgentPositions);
	pathQueries[leader] = query;
	query->HoldTask(this);

	pathfinder->RunQuery(query, [this](const IPathQuery* query) {
		if (this->IsQueryAlive(query)) {
			this->ApplyFrontPos(static_cast<const CQueryPathMulti*>(query));
		}
	});
}

void CDefendTask::ApplyFrontPos(const CQueryPathMulti* query)
{
	pPath = query->GetPathInfo();

	if (!pPath->path.empty()) {
		if (pPath->path.size() > 2) {
			ActivePath();
		}
	} else {
		FallbackBasePos();
	}
}

void CDefendTask::FallbackBasePos()
{
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	CSetupManager* setupMgr = circuit->GetSetupManager();

	const AIFloat3& startPos = leader->GetPos(frame);
	const AIFloat3& endPos = setupMgr->GetBasePos();
	const float pathRange = DEFAULT_SLACK * 4;

	CPathFinder* pathfinder = circuit->GetPathfinder();
	std::shared_ptr<IPathQuery> query = pathfinder->CreatePathSingleQuery(
			leader, circuit->GetThreatMap(), frame,
			startPos, endPos, pathRange);
	pathQueries[leader] = query;
	query->HoldTask(this);

	pathfinder->RunQuery(query, [this](const IPathQuery* query) {
		if (this->IsQueryAlive(query)) {
			this->ApplyBasePos(static_cast<const CQueryPathSingle*>(query));
		}
	});
}

bool CDefendTask::LeadTarget(int frame)
{
	// An anchored riot, out of range of a moving target: it fights its way to where it meets it (lead_sec), within its
	// range of its spot, instead of to a firing spot by where the target is now. false: not that
	CRaidDefence* raidDefence = manager->GetCircuit()->GetMilitaryManager()->GetRaidDefence();
	const CRaidDefence::SAnchor* anchor = isSolo ? raidDefence->FindAnchor(leader) : nullptr;
	const AIFloat3& pos = leader->GetPos(frame);
	if ((anchor == nullptr) || (target == nullptr) || !IsMoving(target)
		|| (pos.SqDistance2D(target->GetPos()) <= SQUARE(lowestRange)))
	{
		return false;
	}
	AIFloat3 spot = raidDefence->GetLeadPos(target, pos, lowestSpeed);
	const float leash = leader->GetCircuitDef()->GetMaxRange() * raidDefence->GetConfig().riotLeash;
	if (anchor->spot.SqDistance2D(spot) > SQUARE(leash)) {
		spot = utils::get_step_2d(anchor->spot, spot, leash);
	}
	for (CCircuitUnit* unit : units) {
		if (unit->Blocker() == nullptr) {
			unit->GetTravelAct()->StateWait();
			unit->Attack(spot, target, -1, frame + FRAMES_PER_SEC * 60);  // no tile: Attack's own orders once in range
		}
	}
	return true;
}

void CDefendTask::FallbackPatrol()
{
	// Solo hunters with no target wait where quota.raid_defence anchors them (on the spot). Not anchored (raid defence
	// off), each walks to a random cluster we hold, and picks another once there
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	const AIFloat3& startPos = leader->GetPos(frame);
	const float sqNear = SQUARE(DEFAULT_SLACK * 4);
	const CRaidDefence::SAnchor* anchor = circuit->GetMilitaryManager()->GetRaidDefence()->FindAnchor(leader);
	if (anchor != nullptr) {
		if (startPos.SqDistance2D(anchor->spot) < SQUARE(DEFAULT_SLACK)) {
			return;  // at its spot: wait for a target
		}
		// A new spot: straight toward halfway from its site to the raid at once, till the route there comes
		const bool isNewSpot = !utils::is_valid(patrolPos) || (patrolPos.SqDistance2D(anchor->spot) > 1.f);
		if (isNewSpot && circuit->GetMilitaryManager()->GetRaidDefence()->GetConfig().isMoveAtOnce
			&& utils::is_valid(anchor->dash))
		{
			for (CCircuitUnit* unit : units) {
				if (unit->Blocker() == nullptr) {
					unit->GetTravelAct()->StateWait();
					TRY_UNIT(circuit, unit,
						unit->CmdMoveTo(anchor->dash, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, frame + FRAMES_PER_SEC * 60);
					)
				}
			}
		}
		patrolPos = anchor->spot;
	} else if (!utils::is_valid(patrolPos) || (startPos.SqDistance2D(patrolPos) < sqNear)) {
		// A random one of the PATROL_NEAREST held cluster points nearest it, other than where it stands: it moves
		// round our ground near it, not across the map to an ally's far flank
		circuit->GetMilitaryManager()->FillFriendlyClusterPos(leader, urgentPositions);
		urgentPositions.erase(std::remove_if(urgentPositions.begin(), urgentPositions.end(),
				[&startPos, sqNear](const AIFloat3& p) { return startPos.SqDistance2D(p) < sqNear; }),
				urgentPositions.end());
		if (urgentPositions.empty()) {
			patrolPos = -RgtVector;
			FallbackBasePos();
			return;
		}
		const size_t count = std::min(urgentPositions.size(), PATROL_NEAREST);
		std::partial_sort(urgentPositions.begin(), urgentPositions.begin() + count, urgentPositions.end(),
				[&startPos](const AIFloat3& a, const AIFloat3& b) {
					return startPos.SqDistance2D(a) < startPos.SqDistance2D(b);
				});
		patrolPos = urgentPositions[rand() % count];
	}

	const float pathRange = DEFAULT_SLACK * 4;
	CPathFinder* pathfinder = circuit->GetPathfinder();
	std::shared_ptr<IPathQuery> query = pathfinder->CreatePathSingleQuery(
			leader, circuit->GetThreatMap(), frame,
			startPos, patrolPos, pathRange);
	pathQueries[leader] = query;
	query->HoldTask(this);

	pathfinder->RunQuery(query, [this](const IPathQuery* query) {
		if (this->IsQueryAlive(query)) {
			this->ApplyBasePos(static_cast<const CQueryPathSingle*>(query));
		}
	});
}

void CDefendTask::ApplyBasePos(const CQueryPathSingle* query)
{
	pPath = query->GetPathInfo();

	if (!pPath->path.empty()) {
		if (pPath->path.size() > 2) {
			ActivePath();
		}
	} else {
		Fallback();
	}
}

void CDefendTask::Fallback()
{
	// should never happen
	patrolPos = -RgtVector;  // solo: no route there, pick another cluster next time
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	for (CCircuitUnit* unit : units) {
		TRY_UNIT(circuit, unit,
			unit->CmdFightTo(position, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, frame + FRAMES_PER_SEC * 60);
			unit->CmdWantedSpeed(lowestSpeed);
		)
		unit->GetTravelAct()->StateWait();
	}
}

} // namespace circuit
