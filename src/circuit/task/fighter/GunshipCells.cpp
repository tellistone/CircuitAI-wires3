/*
 * GunshipCells.cpp
 *
 * CGunshipTask's firing cells (quota.attack_static_cells): where an attack group shoots a building or a parked
 * mobile from, beyond range. The target pick (FindTarget) and its routes (GunshipTask.cpp) use these.
 */

#include "task/fighter/GunshipTask.h"
#include "map/ThreatMap.h"
#include "module/MilitaryManager.h"
#include "setup/SetupManager.h"
#include "terrain/TerrainManager.h"
#include "unit/enemy/EnemyUnit.h"
#include "unit/CircuitUnit.h"
#include "CircuitAI.h"
#include "util/Utils.h"

#include <algorithm>
#include <cmath>

namespace circuit {

using namespace springai;

// Parked mobiles get cells only if no faster than this x our slowest unit: faster ones leave before a walk arrives
static constexpr float PARKED_SPEED_MOD = 1.25f;
// quota.attack_static_cells.siege_bonus: for a slow mobile type whose weapon range is at least this x our fire range
static constexpr float SIEGE_RANGE_MOD = 1.2f;
// Lines of fire (firing cells, the pick, firing spots) aim at half the target's height, within these (elmos)
static constexpr float CELL_TARGET_LIFT_MIN = SQUARE_SIZE;
static constexpr float CELL_TARGET_LIFT_MAX = 32.f;
// A cell target with no safe firing cell is banned for CELL_BAN_FRAMES << level, level up to CELL_BAN_MAX_LEVEL
static constexpr int CELL_BAN_FRAMES = FRAMES_PER_SEC * 6;
static constexpr int CELL_BAN_MAX_LEVEL = 2;
// ... and the ban and its level are dropped this long after the first ban in a row, or when the threat at the target
// changes by more than CELL_BAN_THREAT_CHANGE (fraction)
static constexpr int CELL_BAN_RESET_FRAMES = FRAMES_PER_SEC * 60;
static constexpr float CELL_BAN_THREAT_CHANGE = 0.25f;
// Rings from this index on are inner rings (a cliff top or face): their cells are routed to as a disc round the cell
static constexpr size_t CELL_INNER_RING = 2;

// Lines of fire aim at half the target's height: a tall strider shows over a low ridge
static float GetTargetLift(CCircuitDef* edef)
{
	return (edef != nullptr) ? utils::clamp(edef->GetHeight() * 0.5f, CELL_TARGET_LIFT_MIN, CELL_TARGET_LIFT_MAX)
			: CELL_TARGET_LIFT_MIN;
}

bool CGunshipTask::GetSightLifts(const CEnemyInfo* enemy, float& outAimLift, float& outTargetLift) const
{
	return GetSightLiftsFor(GetMilitaryMgr(), leader->GetCircuitDef(), enemy, outAimLift, outTargetLift);
}

bool CGunshipTask::GetSightLiftsFor(CMilitaryManager* militaryMgr, CCircuitDef* cdef, const CEnemyInfo* enemy,
		float& outAimLift, float& outTargetLift)
{
	CCircuitDef* edef = enemy->GetCircuitDef();
	if (((edef != nullptr) && edef->IsAbleToFly()) || (enemy->GetPos().y < -SQUARE_SIZE * 5) || cdef->IsAbleToFly()) {
		// Flying above the lifts, or under water (torpedoes); or we fly (gunships: squads never mix air and ground):
		// terrain isn't what blocks it
		return false;
	}
	// No lower than the lifts of target routes (half the leader's height, at SQUARE_SIZE: GetHitTest) and of firing
	// cells: a stricter pick would read the end of their walk as out of sight, and route to the same spot again
	outAimLift = std::max(militaryMgr->GetAttackCells().aimHeight, cdef->GetHeight() * 0.5f);
	outTargetLift = GetTargetLift(edef);
	return true;
}

bool CGunshipTask::GetCellAnchor(const CEnemyInfo* enemy, int frame, AIFloat3& outPos, int& outEpoch) const
{
	const CMilitaryManager::SAttackCells& cfg = GetMilitaryMgr()->GetAttackCells();
	const CCircuitDef* edef = enemy->GetCircuitDef();
	if (!cfg.isOn || (edef == nullptr)) {
		return false;
	}
	if (!edef->IsMobile()) {
		outPos = enemy->GetPos();  // an identified building has no radar error
		outEpoch = 0;  // it never moves (its type, and so this anchor, is only known once seen in LOS)
		return true;
	}
	return (cfg.parkedFrames > 0) && (edef->GetSpeed() <= lowestSpeed * PARKED_SPEED_MOD)
		&& !enemy->IsBeingBuilt()  // a nanoframe sits in its factory, which is the cell target there
		&& enemy->GetParkedSpot(frame, cfg.parkedFrames, outPos, outEpoch);
}

bool CGunshipTask::IsSameAnchor(const CEnemyInfo* enemy, int epoch, int frame) const
{
	AIFloat3 pos;
	int now;
	return (enemy != nullptr) && GetCellAnchor(enemy, frame, pos, now) && (now == epoch);
}

AIFloat3 CGunshipTask::GetRangePos(const CEnemyInfo* enemy, int frame) const
{
	AIFloat3 anchor;
	int epoch;
	if (!enemy->IsInLOS() && GetCellAnchor(enemy, frame, anchor, epoch)) {
		return anchor;
	}
	return enemy->GetPos();
}

bool CGunshipTask::IsSiegeTarget(const CEnemyInfo* enemy, int frame) const
{
	// A slow mobile type that outranges us on the ground (artillery). By type, parked or not: it doesn't come and go
	// with each hop, which would swap targets. Only while in view or just out of it, not at a spot it was last seen
	// on minutes ago
	const CMilitaryManager::SAttackCells& cfg = GetMilitaryMgr()->GetAttackCells();
	const CCircuitDef* edef = enemy->GetCircuitDef();
	return cfg.isOn && (cfg.siegeBonus > 1.f) && (edef != nullptr) && edef->IsMobile() && edef->HasAntiLand()
		&& (fireRangeLand > 0.f) && (edef->GetMaxRange(CCircuitDef::RangeType::LAND) >= SIEGE_RANGE_MOD * fireRangeLand)
		&& (edef->GetSpeed() <= lowestSpeed * PARKED_SPEED_MOD)
		&& enemy->IsRecentlySeen(frame, cfg.parkedFrames);
}

bool CGunshipTask::FillFiringCells(const CEnemyInfo* enemy, const AIFloat3& anchor, float power, float ref,
		bool nearOnly, std::vector<SFiringCell>& outCells, bool& outIsNoLof) const
{
	// Points on 2 to 4 rings around the anchor, the outer first (each inner one only if those before it yield no
	// cell), and on each the sectors facing us first (the far ones only if fewer than 2 near sectors yield a cell, and
	// never if nearOnly). A point is a cell if we can reach it, its threat is below the allowance (the pick's power and
	// reference) and it sees the target (the route's hit test, and the fine test: IsCellLineClear). Each sector keeps
	// its best-scoring point; cells scoring over score_slack worse than the best one are left out. With fine_lof, a
	// ring against a target above comes in, each point to the range from its own ground (GetRingPoint)
	outCells.clear();
	outIsNoLof = false;
	const CMilitaryManager::SAttackCells& cfg = GetMilitaryMgr()->GetAttackCells();
	CCircuitAI* circuit = manager->GetCircuit();
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	const AIFloat3& tPos = anchor;
	const AIFloat3& lPos = leader->GetPos(circuit->GetLastFrame());
	const float fireRange = (tPos.y < -SQUARE_SIZE * 5) ? fireRangeWater : fireRangeLand;
	if (fireRange < SQUARE_SIZE * 4) {
		return true;  // melee group: as close as it gets (a disc)
	}
	const AIFloat3 toUs = lPos - tPos;
	const float bearingUs = (toUs.Length2D() > 1.f) ? atan2f(toUs.z, toUs.x) : 0.f;
	CCircuitDef* ldef = leader->GetCircuitDef();
	const float rangeLift = GetRangeLift(ldef, enemy);  // cliff_reach: between the units' middles
	// Fast path: undefended (no threat at it, nor at the outer ring point facing us) and in sight from that point: a
	// disc
	const AIFloat3 facing = GetRingPoint(tPos, bearingUs, fireRange * cfg.rings[0], ldef, fireRange, rangeLift);
	if ((GetTaskThreatAt(leader, tPos) <= THREAT_MIN) && (GetTaskThreatAt(leader, facing) <= THREAT_MIN)
		&& IsCellLineClear(enemy, facing, tPos))
	{
		return true;
	}

	// Sectors facing us: the sector's middle within 90 degrees of our bearing
	const int sectors = cfg.sectors;
	const int angles = cfg.angles;
	const float twoPi = 2.f * static_cast<float>(M_PI);
	auto sectorOf = [sectors, angles](int i) { return i * sectors / angles; };
	static std::vector<char> isNear;  // by sector; NOTE: micro-opt
	isNear.resize(sectors);
	for (int sec = 0; sec < sectors; ++sec) {
		isNear[sec] = (utils::angle_diff((sec + 0.5f) * twoPi / sectors, bearingUs) <= static_cast<float>(M_PI) * 0.5f);
	}

	const int2 targetXY = terrainMgr->GetSectorXY(tPos);
	// Aimed from cell_aim_height above a cell at half the target's height (GetTargetLift)
	const NSMicroPather::TestFunc hitTest = ISquadTask::MakeHitTest(terrainMgr, cfg.aimHeight,
			GetTargetLift(enemy->GetCircuitDef()));
	STerrainMapArea* area = leader->GetArea();
	const float strength = std::max(power, THREAT_MIN);
	constexpr float NO_SCORE = std::numeric_limits<float>::max();
	struct SBest {
		AIFloat3 pos;
		float score;  // NO_SCORE: no cell in this sector
	};
	bool isInner = false;  // the ring being sampled is an inner one
	static std::vector<SBest> best;  // by sector; NOTE: micro-opt

	bool isReachable = false;  // some point is reachable (none: an island, plateau or far shore)
	bool isThreatOk = false;  // some reachable point is below the allowance (no line of sight is not a ban)
	bool isAnyHot = false;  // some reachable point is above it (it might have had a line of fire)
	// Point i of the ring at radius: a cell if reachable, below the allowance and in sight of the target; it then
	// replaces its sector's best if it scores better. true: the first cell of its sector
	auto tryPoint = [&](int i, float radius) {
		const AIFloat3 p = GetRingPoint(tPos, i * twoPi / angles, radius, ldef, fireRange, rangeLift);
		if (!terrainMgr->CanMoveToPos(area, p)) {
			return false;
		}
		isReachable = true;
		const float threat = GetTaskThreatAt(leader, p);
		if ((threat > 0.f) && (threat >= GetAllowedThreatAt(p, power, ref, threat))) {  // the allowance is always above 0
			isAnyHot = true;
			return false;
		}
		isThreatOk = true;
		if (!hitTest(terrainMgr->GetSectorXY(p), targetXY) || !IsCellLineClear(enemy, p, tPos)) {  // the costly tests last
			return false;
		}
		const float score = cfg.threatWeight * std::max(threat, 0.f) / strength + p.distance2D(lPos) / fireRange;
		SBest& b = best[sectorOf(i)];
		const bool isFirst = (b.score == NO_SCORE);
		if (score < b.score) {
			b = {p, score};
		}
		return isFirst;
	};
	// Inner rings never for an artillery or anti-heavy leader: they keep their range rather than close in
	const size_t ringCount = (ldef->IsRoleArty() || ldef->IsRoleAH()) ? std::min(cfg.rings.size(), CELL_INNER_RING)
			: cfg.rings.size();
	for (size_t ring = 0; ring < ringCount; ++ring) {
		const float radius = fireRange * cfg.rings[ring];
		isInner = (ring >= CELL_INNER_RING);
		best.assign(sectors, {AIFloat3(), NO_SCORE});
		// The near sectors' points first; the far ones' only if fewer than 2 near sectors yield a cell
		int nearCells = 0;
		for (int i = 0; i < angles; ++i) {
			if (isNear[sectorOf(i)] && tryPoint(i, radius)) {
				++nearCells;
			}
		}
		if (!nearOnly && (nearCells < 2)) {
			for (int i = 0; i < angles; ++i) {
				if (!isNear[sectorOf(i)]) {
					tryPoint(i, radius);
				}
			}
		}
		// Every sector's best within score_slack of the best one
		float bestScore = NO_SCORE;
		for (const SBest& b : best) {
			bestScore = std::min(bestScore, b.score);
		}
		if (bestScore < NO_SCORE) {
			for (int sec = 0; sec < sectors; ++sec) {
				if (best[sec].score <= bestScore + cfg.scoreSlack) {
					outCells.push_back({best[sec].pos, sec, isInner});
				}
			}
			return true;
		}
	}
	// No cell. Nothing reachable (a disc route may still reach ground in range, e.g. a shore) or no line of sight (a
	// pessimistic test): a disc, or with the fine test the caller's no line of fire ban, only if no reachable point
	// was too hot (it may have had one: a threat ban's business). Too hot everywhere we can reach: ban
	outIsNoLof = isReachable && isThreatOk && !isAnyHot;
	return !isReachable || isThreatOk;
}

bool CGunshipTask::IsCellLineClear(const CEnemyInfo* enemy, const AIFloat3& p, const AIFloat3& anchor) const
{
	CCircuitDef* ldef = leader->GetCircuitDef();
	if (!IsFineLof() || ldef->IsHighTrajectory()) {
		return true;
	}
	return IsFireLineClear(p, ldef, enemy, anchor, GetMilitaryMgr()->GetAttackCells().aimHeight,
			GetTargetLift(enemy->GetCircuitDef()));
}

bool CGunshipTask::CollectFiringCells(const CEnemyInfo* enemy, const AIFloat3& anchor, int epoch, float power,
		float ref, const AIFloat3* planned, int frame, std::vector<SFiringCell>& outCells)
{
	// Judged at the pick power, as their route's approach will be (not the keep allowance). A parked mobile: near
	// sectors only
	const bool isMobile = enemy->GetCircuitDef()->IsMobile();
	bool isNoLof;
	if (!FillFiringCells(enemy, anchor, power, ref, isMobile, outCells, isNoLof) && (planned == nullptr)) {
		Ban(cellBans, enemy, epoch, frame);
		return false;
	}
	// No line of fire from any ring point (fine test on): a cell ban until it moves or no_lof_ban_sec (terraform
	// that opens one shows by then); a threat change doesn't drop it (UpdateCellBans)
	const CMilitaryManager::SAttackCells& cfg = GetMilitaryMgr()->GetAttackCells();
	if (outCells.empty() && isNoLof && (planned == nullptr) && (cfg.noLofBanFrames > 0) && IsFineLof()
		&& !leader->GetCircuitDef()->IsHighTrajectory())
	{
		cellBans[enemy->GetId()] = {frame + cfg.noLofBanFrames, frame, 0.f, 0, epoch, true};
		CCircuitDef* edef = enemy->GetCircuitDef();
		manager->GetCircuit()->DLOG("CELLS #%i: no line of fire to %s from any ring point, skipped up to %i s",
				leader->GetId(), edef->GetDef()->GetName(), cfg.noLofBanFrames / FRAMES_PER_SEC);
		return false;
	}
	// Sides whose walk in was unsafe stay out for a while (RejectGoal); all of them: so does the target. The planned
	// cell replaces its sector's fresh one, so losses or a re-route don't move the spot we walk to
	const ICoreUnit::Id id = enemy->GetId();
	const int plannedSector = (planned != nullptr) ? lastRoute.sector : -1;
	const bool hadCells = !outCells.empty();
	outCells.erase(std::remove_if(outCells.begin(), outCells.end(), [&](const SFiringCell& cell) {
		return (cell.sector == plannedSector) || IsRejected(id, cell.sector, epoch, frame);
	}), outCells.end());
	if (planned != nullptr) {
		outCells.push_back({*planned, plannedSector, lastRoute.isInner});
	}
	return !hadCells || !outCells.empty();
}

bool CGunshipTask::GetPlannedCell(ICoreUnit::Id targetId, float strength, float refSqDist, AIFloat3& outCell) const
{
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	if (!lastRoute.IsCell() || (lastRoute.targetId != targetId)
		|| !IsSameAnchor(circuit->GetEnemyInfo(targetId), lastRoute.epoch, frame)  // moved, or out of view
		|| IsRejected(targetId, lastRoute.sector, lastRoute.epoch, frame)
		|| IsDangerAt(leader, lastRoute.cell, strength, refSqDist))
	{
		return false;
	}
	outCell = lastRoute.cell;
	return true;
}

bool CGunshipTask::GetPlannedFireCell(const CEnemyInfo* enemy, AIFloat3& outPos) const
{
	if ((enemy != target) || (target == nullptr) || !lastRoute.isInner || !lastRoute.IsCell()
		|| (lastRoute.targetId != target->GetId()))
	{
		return false;
	}
	const float strength = GetKeepStrength(target->GetPos(), GetPickStrength(manager->GetCircuit()->GetLastFrame()));
	return GetPlannedCell(target->GetId(), strength, scaleRefSqDist, outPos);
}

bool CGunshipTask::GetFireArcBearing(float& outBearing) const
{
	if (target == nullptr) {
		return false;
	}
	const float strength = GetKeepStrength(target->GetPos(), GetPickStrength(manager->GetCircuit()->GetLastFrame()));
	AIFloat3 cell;
	if (!GetPlannedCell(target->GetId(), strength, scaleRefSqDist, cell)) {
		return false;
	}
	const AIFloat3& tPos = lastRoute.goal;  // a cell route's goal is its anchor (KeepRoute)
	outBearing = atan2f(cell.z - tPos.z, cell.x - tPos.x);
	return true;
}

bool CGunshipTask::IsBanned(const Bans& bans, ICoreUnit::Id id, int frame)
{
	auto it = bans.find(id);
	return (it != bans.end()) && (frame < it->second.until);
}

void CGunshipTask::Ban(Bans& bans, const CEnemyInfo* enemy, int epoch, int frame)
{
	// At its range position: a radar-only parked mobile's wobble would change the threat read and drop the ban
	const float threat = GetTaskThreatAt(leader, GetRangePos(enemy, frame));
	auto it = bans.find(enemy->GetId());
	if ((it == bans.end()) || it->second.isNoLof) {  // a no line of fire ban: now a fresh threat ban
		bans[enemy->GetId()] = {frame + CELL_BAN_FRAMES, frame, threat, 0, epoch};
		return;
	}
	SCellBan& ban = it->second;  // banned again with nothing changed: longer
	ban.level = std::min(ban.level + 1, CELL_BAN_MAX_LEVEL);
	ban.until = frame + (CELL_BAN_FRAMES << ban.level);
	ban.threat = threat;
}

void CGunshipTask::UpdateCellBans(int frame)
{
	CCircuitAI* circuit = manager->GetCircuit();
	for (Bans* bans : {&cellBans, &heldBans}) {
		for (auto it = bans->begin(); it != bans->end();) {
			const SCellBan& ban = it->second;
			const CEnemyInfo* enemy = circuit->GetEnemyInfo(it->first);
			bool isDrop = (enemy == nullptr) || ((ban.epoch >= 0) && !IsSameAnchor(enemy, ban.epoch, frame))
					|| (ban.isNoLof ? (frame >= ban.until) : (frame >= ban.since + CELL_BAN_RESET_FRAMES));
			if (!isDrop && !ban.isNoLof) {
				const float threat = GetTaskThreatAt(leader, GetRangePos(enemy, frame));
				isDrop = fabsf(threat - ban.threat) > CELL_BAN_THREAT_CHANGE * std::max(ban.threat, THREAT_MIN);
			}
			it = isDrop ? bans->erase(it) : std::next(it);
		}
	}
}

} // namespace circuit
