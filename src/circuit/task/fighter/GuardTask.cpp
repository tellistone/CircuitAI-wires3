/*
 * GuardTask.cpp
 *
 *  Created on: Jan 28, 2015
 *      Author: rlcevg
 */

#include "task/fighter/GuardTask.h"
#include "map/InfluenceMap.h"
#include "map/ThreatMap.h"
#include "module/BuilderManager.h"
#include "module/MilitaryManager.h"
#include "module/Protect.h"
#include "module/RaidDefence.h"
#include "module/SetPiece.h"
#include "task/builder/BuilderTask.h"
#include "task/fighter/AttackTask.h"
#include "task/fighter/GunshipTask.h"
#include "terrain/TerrainManager.h"
#include "unit/CircuitUnit.h"
#include "unit/enemy/EnemyManager.h"
#include "unit/enemy/EnemyUnit.h"
#include "CircuitAI.h"
#include "util/Utils.h"

#include "AISCommands.h"
#include "Log.h"

#include <set>

namespace circuit {

using namespace springai;

#define GUARD_DEATH_COOLDOWN	(FRAMES_PER_SEC * 10)
#define SLOW_GUARD_RANGE		600.f  // elmos: guard.summon takes a unit slower than the builder only this close
#define NEAR_VIP_DIST			600.f  // elmos: a guard this near its vip stays for it whatever fight is beside it

CFGuardTask::CFGuardTask(ITaskManager* mgr, CCircuitUnit* vip, float maxPower)
		: IFighterTask(mgr, FightType::GUARD, 1.f)
		, vipId(vip->GetId())
		, isGuardedVip(vip->GetCircuitDef()->IsAttrGuarded())
		, maxPower(maxPower)
		, isVipRetreat(false)
		, isVipSafe(false)
		, safeSince(-1)
		, cooldownUntil(-1)
		, lastAlly(0.f)
		, lastEnemy(0.f)
		, nextDebugFrame(0)
		, isInterposing(false)
		, interposeSpot(-RgtVector)
		, summonFrame(-1)
{
}

CFGuardTask::~CFGuardTask()
{
}

bool CFGuardTask::IsActive() const
{
	return !isVipRetreat && !isVipSafe && (manager->GetCircuit()->GetLastFrame() >= cooldownUntil);
}

bool CFGuardTask::CanAssignTo(CCircuitUnit* unit) const
{
	// One guard per slot, only while the builder needs one, only configured roles. Its guard on loan to a cluster
	// (quota.cluster) still holds the slot
	if (!units.empty() || (loanCount > 0) || !IsActive()) {
		return false;
	}
	CMilitaryManager* militaryMgr = static_cast<CMilitaryManager*>(manager);
	if (!militaryMgr->IsGuardRole(unit->GetCircuitDef()) || militaryMgr->IsGuardBanned(unit)) {
		return false;
	}
	CCircuitAI* circuit = manager->GetCircuit();
	CCircuitUnit* vip = circuit->GetTeamUnit(vipId);
	if (vip == nullptr) {
		return false;
	}
	const AIFloat3& vipPos = vip->GetPos(circuit->GetLastFrame());
	// pull_range limits assignment too, so a fresh unit isn't sent across the map
	const float range = militaryMgr->GetGuardCfg().pullRange;
	if ((range > 0.f) && (vipPos.SqDistance2D(unit->GetPos(circuit->GetLastFrame())) > SQUARE(range))) {
		return false;
	}
	// Don't send a unit (e.g. one just released by another slot's threat exit) to a builder under heavy threat
	// The cap check is O(army) and runs once per slot on every MakeTask, so it comes after the cheap checks
	return !IsOverThreat(unit, vipPos)
			&& !militaryMgr->IsGuardCapReached(unit->GetCircuitDef(), isGuardedVip)
			&& circuit->GetTerrainManager()->CanReachAt(unit, vipPos, unit->GetCircuitDef()->GetMaxRange());
}

void CFGuardTask::Start(CCircuitUnit* unit)
{
	CCircuitAI* circuit = manager->GetCircuit();
	CCircuitUnit* vip = circuit->GetTeamUnit(vipId);
	if (vip != nullptr) {
		interposeSpot = -RgtVector;  // a new guard: sent at once
		Interpose(unit, vip);
	} else {
		manager->AbortTask(this);
	}
}

void CFGuardTask::Update()
{
	CCircuitUnit* vip = manager->GetCircuit()->GetTeamUnit(vipId);
	if (vip == nullptr) {
		// Normally the builder's destroyed handler removes the slot first; if not, don't leave guards stuck
		manager->AbortTask(this);
		return;
	}
	CheckVip(vip);
	const int prevCooldown = cooldownUntil;
	CheckThreat();
	if (!IsActive()) {
		if (!units.empty()) {
			const char* reason = isVipRetreat ? "builder retreating"
					: isVipSafe ? "builder safe"
					: (cooldownUntil != prevCooldown) ? "guard in enemy threat"
					: "cooldown";
			DebugLog(vip, reason);
			Release();
		}
	} else if (!units.empty()) {
		// The builder may have moved where the guard can't follow (water, cliffs): free the guard, no ban
		CCircuitAI* circuit = manager->GetCircuit();
		const AIFloat3& vipPos = vip->GetPos(circuit->GetLastFrame());
		CTerrainManager* terrainMgr = circuit->GetTerrainManager();
		decltype(units) tmpUnits = units;
		for (CCircuitUnit* unit : tmpUnits) {
			if (!terrainMgr->CanReachAt(unit, vipPos, unit->GetCircuitDef()->GetMaxRange())) {
				DebugLog(vip, "vip unreachable");
				ReleaseUnit(unit);
				continue;
			}
			if (IsCalledAway(unit, vipPos)) {
				// Back to defending; banned for threat_cooldown so this slot or the next doesn't pull it straight back
				const CMilitaryManager::SGuardCfg& cfg = static_cast<CMilitaryManager*>(manager)->GetGuardCfg();
				static_cast<CMilitaryManager*>(manager)->BanGuard(unit,
						(cfg.threatCooldown >= 0) ? cfg.threatCooldown : FRAMES_PER_SEC * 10);
				DebugLog(vip, "guard called away");
				ReleaseUnit(unit);
				continue;
			}
			Interpose(unit, vip);
			// economy.opening.log: from the pull to the guard standing within its weapon range of the vip
			const int frame = circuit->GetLastFrame();
			if ((summonFrame >= 0) && (unit->GetPos(frame).SqDistance2D(vipPos) <= SQUARE(unit->GetCircuitDef()->GetMaxRange()))) {
				CBuilderManager::SOpeningStats* stats = circuit->GetBuilderManager()->GetOpeningStats(vip);
				if (stats != nullptr) {
					++stats->escorts;
					stats->escortWait += float(frame - summonFrame) / FRAMES_PER_SEC;
				}
				summonFrame = -1;
			}
		}
	} else {
		Pull(vip);
		if (!units.empty()) {
			summonFrame = manager->GetCircuit()->GetLastFrame();
			DebugLog(vip, "pulled guard");
		}
	}

	const int frame = manager->GetCircuit()->GetLastFrame();
	if (frame >= nextDebugFrame) {
		nextDebugFrame = frame + FRAMES_PER_SEC * 10;
		DebugLog(vip, "status");
	}
}

void CFGuardTask::OnUnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker)
{
	CMilitaryManager* militaryMgr = static_cast<CMilitaryManager*>(manager);
	const CMilitaryManager::SGuardCfg& cfg = militaryMgr->GetGuardCfg();
	if (!cfg.isDamageExit) {
		IFighterTask::OnUnitDamaged(unit, attacker);
		return;
	}
	// Exit 4: a damaged guard drops the job at once. Close the slot first so neither the retreat logic
	// nor MakeTask hands this slot straight back
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	// threat_cooldown -1 only turns off the threat exit; damage still needs a cooldown, or the slot
	// would pull the same unit straight back on its next update
	const int cooldown = (cfg.threatCooldown >= 0) ? cfg.threatCooldown : FRAMES_PER_SEC * 10;
	cooldownUntil = std::max(cooldownUntil, frame + cooldown);
	militaryMgr->BanGuard(unit, cooldown);  // and it shouldn't hop to the next builder's slot
	CCircuitUnit* vip = circuit->GetTeamUnit(vipId);
	if (vip != nullptr) {
		DebugLog(vip, "guard damaged");
	}

	IFighterTask::OnUnitDamaged(unit, attacker);  // may send it to retreat
	if (unit->GetTask() == this) {
		ReleaseUnit(unit);
	}
}

void CFGuardTask::OnUnitDestroyed(CCircuitUnit* unit, CEnemyInfo* attacker)
{
	// guard.summon: a slot whose guard died gets the next one GUARD_DEATH_COOLDOWN later at the soonest, so a builder
	// that walks into a fight doesn't feed it one unit at a time
	if (static_cast<CMilitaryManager*>(manager)->GetGuardCfg().isSummon) {
		cooldownUntil = std::max(cooldownUntil, manager->GetCircuit()->GetLastFrame() + GUARD_DEATH_COOLDOWN);
	}
	summonFrame = -1;
	IFighterTask::OnUnitDestroyed(unit, attacker);
}

void CFGuardTask::OnUnitIdle(CCircuitUnit* unit)
{
	CCircuitAI* circuit = manager->GetCircuit();
	CCircuitUnit* vip = circuit->GetTeamUnit(vipId);
	if (vip != nullptr) {
		// Its patrol ended (or a move failed): sent again on the next update, not at once, so a spot it can't
		// reach doesn't make an order and idle every frame
		interposeSpot = -RgtVector;
	} else {
		manager->AbortTask(this);
	}
}

void CFGuardTask::CheckVip(CCircuitUnit* vip)
{
	CCircuitAI* circuit = manager->GetCircuit();
	const CMilitaryManager::SGuardCfg& cfg = static_cast<CMilitaryManager*>(manager)->GetGuardCfg();

	// Exit 1: the builder is retreating
	isVipRetreat = (vip->GetTask() != nullptr) && (vip->GetTask()->GetType() == IUnitTask::Type::RETREAT);

	// Exit 2: the builder stands inside the allied threat bubble, and so does its job.
	// The guard's own contribution is subtracted, so the guard can't make the spot look safe by itself.
	// guard.summon (builders' slots): or on safe ground
	const bool isSummon = cfg.isSummon && !isGuardedVip;
	if ((cfg.safeAlly <= 0.f) && !isSummon) {
		isVipSafe = false;
		safeSince = -1;
		return;
	}
	CInfluenceMap* inflMap = circuit->GetInflMap();
	CMilitaryManager* militaryMgr = static_cast<CMilitaryManager*>(manager);
	auto isSafeAt = [&cfg, isSummon, militaryMgr](const AIFloat3& p, float allyInfl, float enemyInfl) {
		return ((cfg.safeAlly > 0.f) && (allyInfl >= cfg.safeAlly) && (enemyInfl <= cfg.safeEnemy))
			|| (isSummon && militaryMgr->IsSafeGround(p));
	};
	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = vip->GetPos(frame);
	// An armed vip (a "guarded" artillery, an armed commander) counts in the map too: take it out,
	// or it would call its own spot safe
	// The guard's real share is taken out too, not its full power (see GetExcludedInflAt)
	lastAlly = inflMap->GetAllyInflAt(pos) - GetExcludedInflAt(vip, pos);
	lastEnemy = inflMap->GetEnemyInflAt(pos);
	bool isSafe = isSafeAt(pos, lastAlly, lastEnemy);
	// The builder's job destination must be safe too: a builder at base that just took a far mex
	// keeps its slot open, so a guard can join (pull reaches units gathering at base) before it leaves
	const AIFloat3 dest = isSafe ? GetVipDestination(vip) : -RgtVector;
	if (utils::is_valid(dest)) {
		const float destAlly = inflMap->GetAllyInflAt(dest) - GetExcludedInflAt(vip, dest);
		isSafe = isSafeAt(dest, destAlly, inflMap->GetEnemyInflAt(dest));
	}

	if (isSafe) {
		if (safeSince < 0) {
			safeSince = frame;
		}
		// Debounce: an army walking past shouldn't send the guard away. Under guard.summon an empty slot shuts at once
		isVipSafe = (frame - safeSince >= cfg.safeFrames) || (isSummon && units.empty());
	} else {
		safeSince = -1;
		isVipSafe = false;
	}
}

AIFloat3 CFGuardTask::GetVipDestination(CCircuitUnit* vip) const
{
	IUnitTask* task = vip->GetTask();
	if ((task != nullptr) && (task->GetType() == IUnitTask::Type::FIGHTER)) {
		// A "guarded" army unit: its squad's attack/defend point, so artillery gathering at base
		// for an attack keeps its slot open and takes a guard along.
		// Fighter tasks also put the enemy they are shooting at in position (ArtilleryTask does it
		// without SetTarget). A point within weapon range is a target, not a destination: ignore it,
		// or artillery shelling from inside the turret bubble would never count as safe.
		const AIFloat3& dest = static_cast<IFighterTask*>(task)->GetPosition();  // -RgtVector when unset
		const AIFloat3& vipPos = vip->GetPos(manager->GetCircuit()->GetLastFrame());
		if (utils::is_valid(dest) && (vipPos.SqDistance2D(dest) <= SQUARE(vip->GetCircuitDef()->GetMaxRange()))) {
			return -RgtVector;
		}
		return dest;
	}
	if ((task == nullptr) || (task->GetType() != IUnitTask::Type::BUILDER)) {
		return -RgtVector;
	}
	IBuilderTask* bt = static_cast<IBuilderTask*>(task);
	if (bt->GetTarget() != nullptr) {  // repair, or assisting an existing structure
		return bt->GetTarget()->GetPos(manager->GetCircuit()->GetLastFrame());
	}
	return bt->GetPosition();  // -RgtVector when the job has no location
}

void CFGuardTask::CheckThreat()
{
	// Exit 3: a guard stands in enemy threat. Cancel the guard and keep this builder's slot closed for a while,
	// so the guard (or the next pulled unit) isn't fed into the same fight
	const CMilitaryManager::SGuardCfg& cfg = static_cast<CMilitaryManager*>(manager)->GetGuardCfg();
	if ((cfg.threatCooldown < 0) || units.empty()) {
		return;
	}
	const int frame = manager->GetCircuit()->GetLastFrame();
	for (CCircuitUnit* unit : units) {
		if (IsOverThreat(unit, unit->GetPos(frame))) {
			cooldownUntil = frame + cfg.threatCooldown;
			CMilitaryManager* militaryMgr = static_cast<CMilitaryManager*>(manager);
			for (CCircuitUnit* u : units) {
				militaryMgr->BanGuard(u, cfg.threatCooldown);
			}
			return;
		}
	}
}

bool CFGuardTask::IsOverThreat(CCircuitUnit* unit, const AIFloat3& pos) const
{
	// Light threat (below threat_ratio x the unit's own threat) doesn't count: the guard holds
	const CMilitaryManager::SGuardCfg& cfg = static_cast<CMilitaryManager*>(manager)->GetGuardCfg();
	if (cfg.threatCooldown < 0) {
		return false;
	}
	CThreatMap* threatMap = manager->GetCircuit()->GetThreatMap();
	const float maxThreat = std::max(THREAT_MIN, cfg.threatRatio * threatMap->GetUnitThreat(unit));
	return threatMap->GetThreatAt(unit, pos) > maxThreat;
}

void CFGuardTask::Pull(CCircuitUnit* vip)
{
	CMilitaryManager* militaryMgr = static_cast<CMilitaryManager*>(manager);
	const CMilitaryManager::SGuardCfg& cfg = militaryMgr->GetGuardCfg();
	if (cfg.pullRange <= 0.f) {
		return;
	}
	CCircuitAI* circuit = manager->GetCircuit();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = vip->GetPos(frame);
	// guard.summon (builders' slots): the unit that gets there first by straight line, one slower than the builder only
	// from close by (it would trail behind); a scout too while another one scouts on. Else the nearest, no scout
	const bool isSummon = cfg.isSummon && !isGuardedVip;
	const float vipSpeed = vip->GetCircuitDef()->GetSpeed();
	const CSetPiece* setPiece = militaryMgr->GetSetPiece();
	unsigned int scouts = 0;
	CCircuitUnit* best[2] = {nullptr, nullptr};  // [0]: not scouting, [1]: scouting (isSummon)
	float minRank[2] = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
	for (CCircuitUnit* unit : militaryMgr->GetArmy()) {
		const bool isScout = militaryMgr->IsScouting(unit);
		scouts += isScout ? 1 : 0;
		// Only units the AI controls that are idle, on a raid/defend task, or free to leave an attack group
		// (CAttackTask::IsGuardPullable). Under guard.summon a raid group gives up a unit only as an attack group
		// does: alone, or with from_groups while it isn't fighting and keeps quota.raid power and its squad without it.
		// Never retreating or player-controlled (not FIGHTER/IDLE), already guarding, defending while a raid is on
		// (quota.raid_defence: its groups and anchored riots; else guard slots win), in a set piece (groups and
		// artillery), or scouting (keeps the scout quota; under guard.summon, unless another one scouts on)
		IUnitTask* curTask = unit->GetTask();
		if ((curTask == nullptr)
			|| ((curTask->GetType() != IUnitTask::Type::FIGHTER) && (curTask->GetType() != IUnitTask::Type::IDLE))
			|| !militaryMgr->IsGuardRole(unit->GetCircuitDef())
			|| unit->GetCircuitDef()->IsRoleSupport()  // support units never take guard slots via MakeTask either
			|| militaryMgr->IsGuardBanned(unit)
			|| (isScout && !isSummon))
		{
			continue;
		}
		if (curTask->GetType() == IUnitTask::Type::FIGHTER) {
			const IFighterTask* fightTask = static_cast<IFighterTask*>(curTask);
			const FightType ft = fightTask->GetFightType();
			const bool isFromGroup = isSummon && cfg.isFromGroups;
			const CRaidDefence* raidDefence = militaryMgr->GetRaidDefence();
			if ((ft == FightType::GUARD)
				|| (ft == FightType::CLUSTER)  // quota.cluster: in a fight, on loan from its squad
				|| (raidDefence->IsRaidOn() && ((ft == FightType::RAID_DEFEND) || (raidDefence->FindAnchor(unit) != nullptr)))
				|| ((ft == FightType::ATTACK) && !static_cast<CAttackTask*>(curTask)->IsGuardPullable(unit, isFromGroup))
				|| ((ft == FightType::GUNSHIP) && !static_cast<CGunshipTask*>(curTask)->IsGuardPullable(unit, isFromGroup))
				|| (isSummon && (ft == FightType::RAID) && (fightTask->GetAssignees().size() > 1)
					&& !(cfg.isFromGroups && !fightTask->IsFighting()
						&& (fightTask->GetAssignees().size() > unit->GetCircuitDef()->GetSquadSize())
						&& (fightTask->GetAttackPower() - unit->GetCircuitDef()->GetPower() >= militaryMgr->GetRaidMinPower())))
				|| militaryMgr->GetProtect()->IsActing(fightTask)  // quota.protect
				|| setPiece->Has(fightTask) || setPiece->HasArty(fightTask))  // quota.set_piece
			{
				continue;
			}
		}
		const AIFloat3& unitPos = unit->GetPos(frame);
		const float sqDist = pos.SqDistance2D(unitPos);
		if ((sqDist >= SQUARE(cfg.pullRange)) || IsCalledAway(unit, pos)) {
			continue;
		}
		const float speed = unit->GetCircuitDef()->GetSpeed();
		if (isSummon && (speed < vipSpeed) && (sqDist > SQUARE(SLOW_GUARD_RANGE))) {
			continue;
		}
		const float rank = isSummon ? sqDist / SQUARE(std::max(speed, 1.f)) : sqDist;
		if (rank >= minRank[isScout]) {
			continue;
		}
		// Don't pull a unit the threat exit would cancel right away or on arrival (avoids a cooldown ping-pong)
		if (IsOverThreat(unit, pos) || IsOverThreat(unit, unitPos)) {
			continue;
		}
		if (!militaryMgr->IsGuardCapReached(unit->GetCircuitDef(), isGuardedVip)  // O(army): checked last, on nearby candidates only
			&& terrainMgr->CanReachAt(unit, pos, unit->GetCircuitDef()->GetMaxRange()))
		{
			minRank[isScout] = rank;
			best[isScout] = unit;
		}
	}
	CCircuitUnit* guard = ((scouts > 1) && (minRank[1] < minRank[0])) ? best[1] : best[0];
	if (guard != nullptr) {
		militaryMgr->EndScoutStint(guard);  // guarding now: it doesn't count as a scout
		manager->AssignTask(guard, this);
	}
}

void CFGuardTask::Interpose(CCircuitUnit* unit, CCircuitUnit* vip)
{
	// No engine Guard (that only follows the vip, on any side): the guard stands interpose distance from the vip (at
	// most halfway) towards the nearest armed ground enemy within interpose range, else towards the enemy at large
	// (CEnemyManager::GetEnemyPos), on a patrol of that spot so it fights what comes; sent again once the spot moves
	if (unit->Blocker() != nullptr) {
		return;
	}
	const CMilitaryManager::SGuardCfg& cfg = static_cast<CMilitaryManager*>(manager)->GetGuardCfg();
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	const AIFloat3& vipPos = vip->GetPos(frame);

	const CEnemyInfo* nearest = nullptr;
	float minSqDist = SQUARE(cfg.interposeRange);
	for (auto& kv : circuit->GetEnemyInfos()) {
		const CEnemyInfo* enemy = kv.second;
		// Only what is seen now: a last-known position would send the guard after a ghost
		if (!enemy->IsInRadarOrLOS() || enemy->IsHidden()
			|| enemy->IsBeingBuilt() || enemy->IsParalyzed() || enemy->IsDisarmed())
		{
			continue;
		}
		const CCircuitDef* edef = enemy->GetCircuitDef();
		// Unknown radar dots count; known enemies only if they can shoot, move (a turret doesn't come closer,
		// standing in front of it only draws its fire) and a ground guard can stand in their way
		if ((edef != nullptr) && (!edef->IsAttacker() || !edef->IsMobile() || edef->IsAbleToFly())) {
			continue;
		}
		const float sqDist = vipPos.SqDistance2D(enemy->GetPos());
		if (sqDist < minSqDist) {
			minSqDist = sqDist;
			nearest = enemy;
		}
	}
	isInterposing = (nearest != nullptr);
	const AIFloat3& enemyPos = isInterposing ? nearest->GetPos() : circuit->GetEnemyManager()->GetEnemyPos();
	AIFloat3 spot = utils::get_step_2d(vipPos, enemyPos, std::min(cfg.interposeDist, vipPos.distance2D(enemyPos) / 2.f));
	CTerrainManager::CorrectPosition(spot);
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	if (!terrainMgr->CanMoveToPos(unit->GetArea(), spot)) {
		// The vip's spot, else the nearest ground to it the guard can stand on (a hover builder offshore)
		spot = terrainMgr->CanMoveToPos(unit->GetArea(), vipPos) ? vipPos
				: terrainMgr->GetMovePosition(unit->GetArea(), vipPos);
	}
	// Re-order only when the spot moved noticeably (facing the enemy at large, a walking vip's moves a lot), so the
	// guard isn't spammed with commands
	const float moveDist = isInterposing ? SQUARE_SIZE * 4 : SQUARE_SIZE * 16;
	if (utils::is_valid(interposeSpot) && (spot.SqDistance2D(interposeSpot) < SQUARE(moveDist))) {
		return;
	}
	if (unit->IsPlanted()) {
		return;  // "plant": it stands where it is (no spot recorded: it is ordered there once it unplants)
	}
	interposeSpot = spot;
	TRY_UNIT(circuit, unit,
		unit->CmdMoveTo(spot, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, frame + FRAMES_PER_SEC * 60);
		unit->CmdPatrolTo(spot, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY | UNIT_COMMAND_OPTION_SHIFT_KEY,
				frame + FRAMES_PER_SEC * 60);
		unit->CmdWantedSpeed(NO_SPEED_LIMIT);
	)
}

float CFGuardTask::GetExcludedInflAt(CCircuitUnit* vip, const AIFloat3& pos) const
{
	// Allied influence that must not make the vip's spot look safe, each unit counted once:
	//   the vip itself and the guards of every slot, always;
	//   for a "guarded" vip also its squadmates and every other guarded unit (artillery parked together
	//   would otherwise call each other safe, and a squad isn't protection for its own artillery)
	CCircuitAI* circuit = manager->GetCircuit();
	CInfluenceMap* inflMap = circuit->GetInflMap();
	std::set<CCircuitUnit*> seen;
	float sum = 0.f;
	auto exclude = [&](CCircuitUnit* u) {
		if (seen.insert(u).second) {
			sum += inflMap->GetMobileArmedInflAt(u, pos);
		}
	};
	exclude(vip);
	// Every slot's guard, not only this slot's: two vips side by side would otherwise each call the
	// other's guard protection, release their own guards together, then both pull again (ping-pong)
	CMilitaryManager* militaryMgr = static_cast<CMilitaryManager*>(manager);
	for (IFighterTask* t : militaryMgr->GetTasks(IFighterTask::FightType::GUARD)) {
		for (CCircuitUnit* unit : t->GetAssignees()) {
			exclude(unit);
		}
	}
	if (!isGuardedVip) {
		return sum;
	}
	IUnitTask* task = vip->GetTask();
	if ((task != nullptr) && (task->GetType() == IUnitTask::Type::FIGHTER)) {  // not IDLE: that one holds every idle unit
		for (CCircuitUnit* unit : task->GetAssignees()) {
			exclude(unit);
		}
		// An unarmed support unit walking to a group (CSupportTask) is alone in its task: the attack and defend
		// squads it walks to are its squadmates. Armed ones (and unarmed ones that arrived) are members of a squad
		if (static_cast<IFighterTask*>(task)->GetFightType() == FightType::SUPPORT) {
			for (FightType ft : {FightType::ATTACK, FightType::GUNSHIP, FightType::DEFEND}) {
				for (IFighterTask* t : militaryMgr->GetTasks(ft)) {
					for (CCircuitUnit* unit : t->GetAssignees()) {
						exclude(unit);
					}
				}
			}
		}
	}
	for (CCircuitUnit* unit : militaryMgr->GetArmy()) {
		if (unit->GetCircuitDef()->IsAttrGuarded()) {
			exclude(unit);
		}
	}
	return sum;
}

void CFGuardTask::DebugLog(CCircuitUnit* vip, const char* event) const
{
	if (!static_cast<CMilitaryManager*>(manager)->GetGuardCfg().isDebug) {
		return;
	}
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	circuit->DLOG("GUARD %s | vip %i %s | guard %s | ally %.2f enemy %.2f | safe %i (for %.1fs) retreat %i cooldown %.1fs",
			event, vip->GetId(), vip->GetCircuitDef()->GetDef()->GetName(),
			units.empty() ? "none" : (*units.begin())->GetCircuitDef()->GetDef()->GetName(),
			lastAlly, lastEnemy, isVipSafe, (safeSince < 0) ? 0.f : float(frame - safeSince) / FRAMES_PER_SEC,
			isVipRetreat, std::max(0.f, float(cooldownUntil - frame) / FRAMES_PER_SEC));
}

bool CFGuardTask::IsCalledAway(CCircuitUnit* unit, const AIFloat3& vipPos) const
{
	// Not near its vip, beside a fight on our ground (CMilitaryManager::IsFightNear) that isn't by its vip too: the
	// fight its vip's slot opened for keeps it
	const AIFloat3& pos = unit->GetPos(manager->GetCircuit()->GetLastFrame());
	if (pos.SqDistance2D(vipPos) <= SQUARE(NEAR_VIP_DIST)) {
		return false;
	}
	const CMilitaryManager* militaryMgr = static_cast<CMilitaryManager*>(manager);
	const CCircuitDef* cdef = unit->GetCircuitDef();
	return militaryMgr->IsFightNear(cdef, pos) && !militaryMgr->IsFightNear(cdef, vipPos);
}

void CFGuardTask::Release()
{
	decltype(units) tmpUnits = units;
	for (CCircuitUnit* unit : tmpUnits) {
		ReleaseUnit(unit);
	}
}

void CFGuardTask::ReleaseUnit(CCircuitUnit* unit)
{
	// IsActive() is false here, so MakeTask won't hand this slot back
	CCircuitAI* circuit = manager->GetCircuit();
	// Drop the engine Guard order: some new tasks (e.g. a fresh raid) issue no command in Start,
	// and the unit would keep guarding until that task's first update
	TRY_UNIT(circuit, unit,
		unit->GetUnit()->Stop();
	)
	IUnitTask* task = static_cast<CMilitaryManager*>(manager)->MakeTask(unit);
	if (task != nullptr) {
		manager->AssignTask(unit, task);
	} else {
		RemoveAssignee(unit);  // falls back to idle task, re-tasked on its next update
	}
}

} // namespace circuit
