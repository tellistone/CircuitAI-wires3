/*
 * FighterTask.cpp
 *
 *  Created on: Aug 31, 2015
 *      Author: rlcevg
 */

#include "task/fighter/FighterTask.h"
#include "task/fighter/FleeReach.h"
#include "task/RetreatTask.h"
#include "map/InfluenceMap.h"
#include "map/ThreatMap.h"
#include "module/BuilderManager.h"
#include "module/MilitaryManager.h"
#include "module/RaidDefence.h"
#include "module/SetPiece.h"
#include "module/Strategy.h"
#include "terrain/TerrainManager.h"
#include "setup/SetupManager.h"
#include "unit/action/TravelAction.h"
#include "unit/action/DGunAction.h"
#include "unit/action/RearmAction.h"
#include "unit/enemy/EnemyUnit.h"
#include "unit/ally/AllyUnit.h"
#include "unit/CircuitDef.h"
#include "task/static/ArtyMath.h"
#include "CircuitAI.h"
#include "util/math/Hungarian.h"
#include "util/Utils.h"

#include "Log.h"

#include <algorithm>
#include <cmath>
#include <numeric>

#include "AISCommands.h"

namespace circuit {

using namespace springai;

namespace {
const float FIRE_RADIUS   = fireband::RING;  // arc spots, x range (quota.fire_band: GetFireBand)
// Escorts (quota.escort, CAttackTask): an enemy with no spot in an escort's disc is skipped by its unit type this long;
// an escort with nothing to hit outside its disc steps back in to this share of the radius from the centre
const int   DISC_BAN      = FRAMES_PER_SEC * 5;
const float DISC_HOLD_IN  = 0.8f;
const float FIRE_BAND_MIN = fireband::MIN;  // own/kept spot no closer than this, x range (else step back out)
const float FIRE_BAND_MAX = fireband::MAX;  // own/kept spot no farther than this, x range
const int   REACH_RESPOT  = FRAMES_PER_SEC / 2;  // quota.fire_band: a unit in the target's range is re-spotted this often
const float REACH_MARGIN  = 32.f;   // quota.fire_band: elmos added to a target's range (its slack and our footprint)
const float CLIFF_CAP_MIN = 0.65f;  // cliff_reach: the margin keeps a spot at least this x the height-aware range
const float CROWD_WEIGHT  = 0.5f;   // score per crowding claim (x attack_spot_threat)
const float SIDE_WEIGHT   = 1.5f;   // GetFireFrontCentre: a spot's arc length off the unit's own side, x walk
const float SPREAD_COST   = 0.5f;   // score per other group with a claim within spreadRadius: half a range of walk
const int   ARC_STEPS     = 6;      // spots each side of our bearing, PI/24 apart (+-45 degrees)
const float ARC_SPAN      = 0.25f;  // half the arc, x PI
const float SUPPORT_RADIUS = 400.f; // own units heading within this of a spot back up a unit there
const int   SPOT_KEEP     = FRAMES_PER_SEC * 10;  // last spot forgotten this long after its order
const int   RISKY_GRACE   = FRAMES_PER_SEC * 3;   // pull-back leaves a unit sent to a RISKY spot alone
const float WALK_CLIMB    = 40.f;   // with lifts (GetUnitSightLifts): a spot this much up or down needs a direct walk
const int   ARC_STEPS_CLOSE = 12;   // melee close spots: spots each side of our bearing, PI/24 apart (+-90 degrees)
const float ARC_SPAN_CLOSE  = 0.5f; // melee close spots: half the arc, x PI (room round the target to spread out)
const float MELEE_STICK   = 100.f;  // a melee unit already on an enemy counts this much nearer it (AssignMeleeTargets)
const int   MELEE_BAN     = FRAMES_PER_SEC * 5;  // another target with no safe close spot is passed over this long
const float CROWD_CLOSE   = 1.f;    // melee close spots: cost per crowding claim, x close range of walk (~4 arc steps)
// Kiting (quota.kite): where a unit stands off a kited enemy, x range: the ring of spots on a kited target, and a step
// out of a disc (its disc keeps them past quota.kite x range, so a unit has 0.1x range to give before it is
// re-spotted). A step goes straight away from the enemy first, then KITE_ANGLE either side, then twice that
const float KITE_STAND    = 0.95f;
const float KITE_ANGLE    = static_cast<float>(M_PI) / 6.f;
// A walk out of a kite disc it starts in comes no nearer its centre than this x where it starts (one across the middle
// is no way out; a step at 2 KITE_ANGLE to the side dips about 0.93)
const float KITE_WALK_IN  = 0.9f;
// quota.fight_stall (UpdateStalls): a unit that stays within STALL_STILL of where it stopped is still; a stalled unit's
// spots within STALL_SPOT_BAN of where it stalled are out for it
const float STALL_STILL   = 64.f;
const float STALL_SPOT_BAN = 48.f;
// The fine line of fire stops this share of the target's radius short of its centre (its own footprint), within
// [SQUARE_SIZE, 6 SQUARE_SIZE]
const float LOF_STOP_SHORT = 0.5f;
// ... or by this share of the shooter's splash radius, at most LOF_STOP_SPLASH_MAX (IsFireLineClear; not a Cannon's)
const float LOF_STOP_SPLASH = 0.5f;
const float LOF_STOP_SPLASH_MAX = SQUARE_SIZE * 16.f;
// With fine_lof, a unit's own last spot and where it stands keep their line of fire aimed this much higher
// (FindFireSpot): a grazing line doesn't flip the spot as a mobile target moves
const float LOF_KEPT_LIFT = SQUARE_SIZE;
// CountStall: a stall count on a target is forgotten this long after its last stall
const int STALL_COUNT_RESET = FRAMES_PER_SEC * 240;
// A shield-drain unit (Felon) under this share of its shield can't fire: not counted as stalled
const float STALL_SHIELD_MIN = 0.2f;
// GetPlannedFireCell: spots at the cell and 4 round it this far; a unit this near it is in its fire band
const float PLANNED_CELL_STEP = 32.f;
const float PLANNED_CELL_BAND = 48.f;
}

F3Vec IFighterTask::urgentPositions;  // NOTE: micro-opt
F3Vec IFighterTask::enemyPositions;  // NOTE: micro-opt

int IFighterTask::nextSeniority = 0;

IFighterTask::IFighterTask(ITaskManager* mgr, FightType type, float powerMod, int timeout)
		: IUnitTask(mgr, Priority::NORMAL, Type::FIGHTER, timeout)
		, fightType(type)
		, behaviourType(type)
		, position(-RgtVector)
		, attackPower(.0f)
		, powerMod(powerMod)
		, attackFrame(-1)
		, target(nullptr)
{
}

IFighterTask::~IFighterTask()
{
	if (target != nullptr) {
		target->UnbindTask(this);
	}
}

void IFighterTask::AssignTo(CCircuitUnit* unit)
{
	IUnitTask::AssignTo(unit);

	CCircuitDef* cdef = unit->GetCircuitDef();
	attackPower += cdef->GetPower();
	if (manager->GetCircuit()->GetMilitaryManager()->IsAreaDamage(cdef)) {
		areaPower += cdef->GetPower();
	}
	if (unit->HasShield()) {
		shields.insert(unit);
	}

	if (cdef->IsAttrRearm()) {
		unit->PushBack(new CRearmAction(unit));
	}

	if (unit->HasDGun()) {
		const float range = std::max(unit->GetDGunRange() * 1.1f, cdef->GetLosRadius());
		unit->PushDGunAct(new CDGunAction(unit, range));
	}
}

void IFighterTask::RemoveAssignee(CCircuitUnit* unit)
{
	IUnitTask::RemoveAssignee(unit);

	CCircuitDef* cdef = unit->GetCircuitDef();
	attackPower -= cdef->GetPower();
	if (manager->GetCircuit()->GetMilitaryManager()->IsAreaDamage(cdef)) {
		areaPower -= cdef->GetPower();
	}
	cowards.erase(unit);
	fireSpots.erase(unit);
	closeOverflow.erase(unit);
	stalls.erase(unit);
	spotBans.erase(std::remove_if(spotBans.begin(), spotBans.end(), [unit](const SSpotBan& b) { return b.unit == unit; }),
			spotBans.end());
	if (unit->HasShield()) {
		shields.erase(unit);
	}
}

void IFighterTask::OnEmpty()
{
	if (loanCount > 0) {
		manager->GetCircuit()->GetMilitaryManager()->SetDormant(this);  // its lent units come back to it
	} else {
		manager->AbortTask(this);
	}
}

void IFighterTask::OnUnitIdle(CCircuitUnit* unit)
{
	auto it = cowards.find(unit);
	if (it != cowards.end()) {
		cowards.erase(it);
		manager->AssignTask(unit, EnqueueRetreat());
	} else {
		unit->SetTaskFrame(manager->GetCircuit()->GetLastFrame());
	}
}

void IFighterTask::OnUnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker)
{
	strengthFrame = STALE_FRAME;  // its health changed: GetUnitStrengths reads again
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	if (fleeState != nullptr) {
		circuit->GetMilitaryManager()->GetFleeReach()->OnUnitDamaged(*fleeState, attacker, frame);
	}
	auto sit = stalls.find(unit);
	if (sit != stalls.end()) {
		sit->second.damagedFrame = frame;  // UpdateStalls: stalls sooner under fire
	}
	CCircuitDef* cdef = unit->GetCircuitDef();
	const float healthPerc = unit->GetHealthPercent();
	// Two separate reasons to retreat: health at or below "retreat" (or disarmed), and shield charge at or below
	// "retreat_shield". Neither one's threshold affects the other
	const bool isHurt = (healthPerc <= cdef->GetRetreat()) || unit->IsDisarmed(frame);
	if (!isHurt && !unit->IsShieldLow()) {
		if ((cdef->IsRoleHeavy() || cdef->IsAttrPrioRepair()) && (healthPerc < 0.9f)) {
			circuit->GetBuilderManager()->EnqueueRepair(IBuilderTask::Priority::NOW, unit);
		}
		return;
	}
	// Retreat now: stuck units workaround (low health: they don't shoot and don't see distant threat), no target
	// in sight, the target out of range, or the threat here over half its own. Else it retreats once idle
	CThreatMap* threatMap = circuit->GetThreatMap();
	const AIFloat3& pos = unit->GetPos(frame);
	if ((isHurt && (healthPerc < 0.2f))
		|| (target == nullptr) || !target->IsInLOS()
		|| (target->GetPos().SqDistance2D(pos) > SQUARE(unit->GetFireRange()))
		|| (threatMap->GetThreatAt(unit, pos) * 2 > threatMap->GetUnitThreat(unit)))
	{
		manager->AssignTask(unit, EnqueueRetreat());
		return;
	}
	if (circuit->IsDebugLog() && (cowards.find(unit) == cowards.end())) {
		circuit->DLOG("RETREAT later: %s #%i at %.2f health fights on its target in range, retreats once idle",
				cdef->GetDef()->GetName(), unit->GetId(), healthPerc);
	}
	cowards.insert(unit);
}

CRetreatTask* IFighterTask::EnqueueRetreat()
{
	return manager->GetCircuit()->GetMilitaryManager()->EnqueueRetreat();
}

void IFighterTask::OnUnitDestroyed(CCircuitUnit* unit, CEnemyInfo* attacker)
{
	if (fleeState != nullptr) {
		manager->GetCircuit()->GetMilitaryManager()->GetFleeReach()->OnUnitDestroyed(*fleeState, attacker);
	}
	RemoveAssignee(unit);
}

float IFighterTask::GetThrDistModAt(const AIFloat3& pos) const
{
	return manager->GetCircuit()->GetMilitaryManager()->GetThrDistMod(behaviourType, pos);
}

void IFighterTask::SetTarget(CEnemyInfo* enemy)
{
	if (enemy != target) {
		targetFrame = (enemy != nullptr) ? manager->GetCircuit()->GetLastFrame() : NO_TARGET_FRAME;
		// The stall check starts afresh (an enemy's record can be freed and its address handed to the next one)
		stalls.clear();
		spotBans.clear();
		groupHitFrame = -1;
		isGroupStalled = false;
	}
	if (target != nullptr) {
		target->UnbindTask(this);
	}
	if (enemy != nullptr) {
		enemy->BindTask(this);
	}
	target = enemy;
}

void IFighterTask::Attack(const int frame, const bool isDirect)
{
	// A jumper in flight: where it lands (GetFightPos), so take-off moves the target's tile and re-orders at once
	const int targetTile = manager->GetCircuit()->GetInflMap()->Pos2Index(target->GetFightPos());
	const bool isRepeatAttack = (frame >= attackFrame + attackRepeat);
	attackFrame = isRepeatAttack ? frame : attackFrame;
	const AIFloat3& tPos = target->GetFightPos();
	UpdateStalls(frame);  // a unit that stalls is re-spotted in this pass
	GatherKited();
	const bool isTileMoveOrder = (retargetMove <= 0.f) || (tPos.SqDistance2D(lastOrderTargetPos) > SQUARE(retargetMove));
	// Every unit claims where it's heading: its last spot if still usable, else where it stands.
	// Longest range picks first; each pick replaces that unit's claim.
	std::vector<SFireClaim> claims;
	for (const SUnitStrength& s : GetUnitStrengths()) {
		AIFloat3 keptPos;
		const bool isClose = IsCloseSpot(s.unit, target);  // its spot may be a close one or a ranged one
		const bool isKept = GetKeptFireSpot(s.unit, isClose, target, keptPos)
				|| (isClose && GetKeptFireSpot(s.unit, false, target, keptPos));
		claims.push_back({s.unit, isKept ? keptPos : s.unit->GetPos(frame), s.power});
	}
	// Melee spread: past the target's cap, melee units go for other enemies near it
	for (auto it = meleeBans.begin(); it != meleeBans.end();) {
		it = (it->second <= frame) ? meleeBans.erase(it) : std::next(it);
	}
	std::map<CCircuitUnit*, CEnemyInfo*> meleeTargets;
	AssignMeleeTargets(claims, frame, meleeTargets);
	std::vector<SOrder> orders;  // units to order
	const int timeout = frame + FRAMES_PER_SEC * 60;
	for (size_t i = 0; i < claims.size(); ++i) {
		CCircuitUnit* unit = claims[i].unit;
		if ((unit->Blocker() != nullptr) || IsScooting(unit)) {
			continue;  // Do not interrupt current action (or a reloading unit's step back)
		}
		if (IsOutOfReach(unit, frame) || IsEscortUnit(unit)) {
			continue;  // far behind: keep following the squad's path instead of a straight walk to a spot; escorts below
		}
		unit->GetTravelAct()->StateWait();

		auto mit = meleeTargets.find(unit);
		CEnemyInfo* enemy = (mit != meleeTargets.end()) ? mit->second : target;
		if ((enemy == target) && KeepAttackRun(claims, i, frame, timeout)) {
			continue;  // it attacks from where it is, no firing spot
		}
		// Too near a kited enemy, or heading there: re-spotted now, not at the repeat
		if (isRepeatAttack
			|| (unit->GetTarget() != enemy)
			|| ((enemy == target) && (unit->GetTargetTile() != targetTile) && isTileMoveOrder)
			|| IsKiteRespot(unit, frame))
		{
			orders.push_back({i, GetSpotRange(unit, enemy), enemy});
		} else if (IsReachRespot(unit, enemy, frame)) {  // the target has it in range, and needn't
			orders.push_back({i, GetSpotRange(unit, enemy), enemy});
			++manager->GetCircuit()->GetMilitaryManager()->GetFireBandStats().respots;
		}
	}
	NoteFireBand(frame);
	OrderEscorts(claims, orders, frame, isRepeatAttack, timeout);
	if (!orders.empty()) {
		if (spreadRadius > 0.f) {  // other anti-heavy groups, for FindFireSpot
			manager->GetCircuit()->GetMilitaryManager()->GetAhClaims(this, spreadClaims, &spreadRanks);
		}
		OrderOnTarget(claims, orders, frame, isDirect, GetEscapeSafeThreat(), timeout);
	}
	kited.clear();  // pointers: only good for this pass
}

void IFighterTask::AddSpreadClaims(F3Vec& outClaims) const
{
	const int frame = manager->GetCircuit()->GetLastFrame();
	for (CCircuitUnit* unit : units) {
		auto it = fireSpots.find(unit);
		const bool isFresh = (it != fireSpots.end()) && (frame < it->second.frame + 2 * attackRepeat);
		outClaims.push_back(isFresh ? it->second.pos : unit->GetPos(frame));
	}
}

void IFighterTask::GatherKited()
{
	kited.clear();
	CCircuitAI* circuit = manager->GetCircuit();
	if (circuit->GetMilitaryManager()->GetKiteRange() <= 0.f) {
		return;
	}
	for (const auto& kv : circuit->GetEnemyInfos()) {
		const CEnemyInfo* enemy = kv.second;
		const CCircuitDef* edef = enemy->GetCircuitDef();
		if ((edef != nullptr) && edef->IsAttrKite() && enemy->IsInLOS() && !enemy->IsHidden()
			&& !enemy->IsBeingBuilt() && !enemy->IsParalyzed() && !enemy->IsDisarmed())
		{
			kited.push_back(enemy);
		}
	}
}

void IFighterTask::GetKiteDiscs(CCircuitUnit* unit, std::vector<SKiteDisc>& outDiscs) const
{
	outDiscs.clear();
	if (kited.empty()) {
		return;
	}
	const CCircuitDef* cdef = unit->GetCircuitDef();
	if (IsMeleeUnit(unit) || cdef->IsAbleToFly() || !IsArmedUnit(cdef)) {
		return;  // melee closes in; aircraft and bombs don't kite
	}
	const float kite = manager->GetCircuit()->GetMilitaryManager()->GetKiteRange();
	for (const CEnemyInfo* enemy : kited) {
		const float range = GetFireRange(unit, enemy);  // 0: can't hit it (anti-air on a ground unit): no disc
		if (range * kite >= SQUARE_SIZE * 4) {
			outDiscs.push_back({enemy->GetFightPos(), range * kite, range * KITE_STAND});
		}
	}
}

const IFighterTask::SKiteDisc* IFighterTask::FindKiteDisc(const std::vector<SKiteDisc>& discs, const AIFloat3& p)
{
	// The one p is deepest in (share of its radius, squared)
	const SKiteDisc* best = nullptr;
	float bestShare = 1.f;
	for (const SKiteDisc& d : discs) {
		const float share = p.SqDistance2D(d.pos) / SQUARE(d.range);
		if (share < bestShare) {
			bestShare = share;
			best = &d;
		}
	}
	return best;
}

bool IFighterTask::IsKiteWalkClear(const std::vector<SKiteDisc>& discs, const AIFloat3& from, const AIFloat3& to)
{
	// The straight walk's nearest point to each disc's centre: outside the disc, or for one it starts in, no nearer
	// than KITE_WALK_IN x where it starts
	const AIFloat3 seg = to - from;
	const float sqLen = seg.SqLength2D();
	for (const SKiteDisc& d : discs) {
		const float t = (sqLen > 1.f) ? utils::clamp(((d.pos.x - from.x) * seg.x + (d.pos.z - from.z) * seg.z) / sqLen, 0.f, 1.f) : 0.f;
		const AIFloat3 closest(from.x + seg.x * t, 0.f, from.z + seg.z * t);
		const float sqFrom = from.SqDistance2D(d.pos);
		const float sqLimit = (sqFrom < SQUARE(d.range)) ? sqFrom * SQUARE(KITE_WALK_IN) : SQUARE(d.range);
		if (closest.SqDistance2D(d.pos) < sqLimit) {
			return false;
		}
	}
	return true;
}

bool IFighterTask::IsKiteRespot(CCircuitUnit* unit, int frame) const
{
	static std::vector<SKiteDisc> discs;  // NOTE: micro-opt
	GetKiteDiscs(unit, discs);
	if (discs.empty()) {
		return false;
	}
	// Where it is heading: the spot it was last sent to while fresh (a step out of a disc too), else where it stands
	const AIFloat3& uPos = unit->GetPos(frame);
	auto it = fireSpots.find(unit);
	const AIFloat3& spot = ((it != fireSpots.end()) && (frame <= it->second.frame + SPOT_KEEP)) ? it->second.pos : uPos;
	return (FindKiteDisc(discs, spot) != nullptr) || !IsKiteWalkClear(discs, uPos, spot);
}

bool IFighterTask::IsReachRespot(CCircuitUnit* unit, const CEnemyInfo* enemy, int frame) const
{
	if (!IsFireBandOn() || IsCloseSpot(unit, enemy) || unit->IsPlanted()) {
		return false;
	}
	const fireband::SBand band = GetFireBand(unit, enemy);
	if ((band.kind != fireband::Case::CLEAR) && (band.kind != fireband::Case::NARROW)) {
		return false;
	}
	// Its spot is in reach too: one on its way out is left alone, and so is one with no safe spot (the repeat looks
	// again). At most twice a second, as the target keeps coming
	auto it = fireSpots.find(unit);
	if ((it == fireSpots.end()) || (frame < it->second.frame + REACH_RESPOT)) {
		return false;
	}
	AIFloat3 cell;
	if (GetPlannedFireCell(enemy, cell) && (it->second.pos.SqDistance2D(cell) < SQUARE(PLANNED_CELL_BAND))) {
		return false;  // an inner ring cell: chosen in its reach
	}
	const AIFloat3& tPos = enemy->GetFightPos();
	const float sqReach = SQUARE(GetEnemyReach(unit, enemy));
	return (unit->GetPos(frame).SqDistance2D(tPos) < sqReach) && (it->second.pos.SqDistance2D(tPos) < sqReach);
}

float IFighterTask::GetEnemyReach(CCircuitUnit* unit, const CEnemyInfo* enemy) const
{
	const CCircuitDef* edef = enemy->GetCircuitDef();
	if ((edef == nullptr) || enemy->IsBeingBuilt()) {
		return 0.f;
	}
	CCircuitAI* circuit = manager->GetCircuit();
	const AIFloat3& uPos = unit->GetPos(circuit->GetLastFrame());
	const CCircuitDef::RangeType type = CCircuitDef::GetRangeType(unit->GetCircuitDef(), uPos);
	const CCircuitDef::SCommWeapons* cw = nullptr;
	if (edef->IsDynamicComm()) {  // its fitted weapons, once seen
		cw = enemy->GetData()->GetCommWeapons(circuit);
		if (cw == nullptr) {
			return 0.f;
		}
	}
	auto getRange = [&](CCircuitDef::RangeType t) {
		return (cw != nullptr) ? cw->range[static_cast<CCircuitDef::RangeT>(t)] : edef->GetMaxRange(t);
	};
	// Afloat: torpedoes too, as the force balance counts them (CAttackBalance::SReach)
	return ((type == CCircuitDef::RangeType::LAND) && circuit->GetThreatMap()->IsWaterAt(uPos))
			? std::max(getRange(type), getRange(CCircuitDef::RangeType::WATER)) : getRange(type);
}

float IFighterTask::GetReachMargin(const CEnemyInfo* enemy) const
{
	const CCircuitDef* edef = enemy->GetCircuitDef();
	const float speed = ((edef != nullptr) && edef->IsMobile()) ? edef->GetSpeed() : 0.f;
	return REACH_MARGIN + manager->GetCircuit()->GetMilitaryManager()->GetFireBandCfg().marginSec * speed;
}

fireband::SBand IFighterTask::GetFireBand(CCircuitUnit* unit, const CEnemyInfo* enemy) const
{
	if (IsKited(enemy)) {  // up to the full range (the kite disc is its lower bound)
		return {fireband::Case::USUAL, KITE_STAND, FIRE_BAND_MIN, 1.f};
	}
	const CCircuitDef* edef = enemy->GetCircuitDef();
	if (!IsFireBandOn() || (edef == nullptr) || edef->IsAbleToFly() || IsMeleeUnit(unit)) {
		return fireband::USUAL;
	}
	return fireband::Get(GetFireRange(unit, enemy), GetEnemyReach(unit, enemy), GetReachMargin(enemy), edef->IsMobile(),
			manager->GetCircuit()->GetMilitaryManager()->GetFireBandCfg().outranged);
}

float IFighterTask::GetOwnThreatAt(CCircuitUnit* unit, const AIFloat3& pos) const
{
	if ((target == nullptr) || !IsFireBandOn()) {
		return 0.f;
	}
	const CCircuitDef* edef = target->GetCircuitDef();
	if ((edef == nullptr) || edef->IsAbleToFly()) {
		return 0.f;
	}
	CCircuitAI* circuit = manager->GetCircuit();
	if (circuit->GetMilitaryManager()->GetRaidDefence()->IsRiotFreeEnemy(unit, target->GetId())) {
		return 0.f;  // already taken off (GetRiotFreeThreatAt)
	}
	const float reach = GetEnemyReach(unit, target);
	if ((reach <= 0.f) || (pos.SqDistance2D(target->GetFightPos()) <= SQUARE(reach + GetReachMargin(target)))) {
		return 0.f;  // in its reach, or that isn't known
	}
	return circuit->GetThreatMap()->GetDrawnThreatAt(unit, target->GetId(), pos);
}

void IFighterTask::NoteFireBand(int frame)
{
	// The FIRE_BAND log: for each unit near its firing distance, the time by case, and how much of it the target had the
	// unit in its range. With the feature off too, by the case it would have had: the two can be compared
	CCircuitAI* circuit = manager->GetCircuit();
	const int delta = std::min(frame - bandNoteFrame, FRAMES_PER_SEC);
	bandNoteFrame = frame;
	const CCircuitDef* edef = target->GetCircuitDef();
	const bool isAttack = (fightType == FightType::ATTACK) || ((fightType == FightType::CLUSTER) && !IsClusterRaid());
	if (!circuit->IsDebugLog() || !isAttack || (edef == nullptr) || edef->IsAbleToFly() || (delta <= 0)) {
		return;
	}
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	SFireBandStats& stats = militaryMgr->GetFireBandStats();
	const AIFloat3& tPos = target->GetFightPos();
	const float margin = GetReachMargin(target);
	for (CCircuitUnit* unit : units) {
		if ((unit->GetTarget() != target) || IsMeleeUnit(unit) || IsCloseSpot(unit, target)) {
			continue;
		}
		const float range = GetFireRange(unit, target);
		const float sqDist = unit->GetPos(frame).SqDistance2D(tPos);
		if ((range <= 0.f) || (sqDist > SQUARE(range * 1.25f))) {
			continue;  // still walking in
		}
		const float reach = GetEnemyReach(unit, target);
		const fireband::SBand band = fireband::Get(range, reach, margin, edef->IsMobile(),
				militaryMgr->GetFireBandCfg().outranged);
		const bool isInside = (sqDist < SQUARE(reach));
		SFireBandStats::STime& t = stats.cases[static_cast<int>(band.kind)];
		t.nearFrames += delta;
		if (sqDist > SQUARE(range)) {
			continue;  // just out of ours
		}
		t.frames += delta;
		t.inside += isInside ? delta : 0;
		if ((band.kind == fireband::Case::CLEAR) || (band.kind == fireband::Case::NARROW)) {
			SFireBandStats::STime& u = stats.types[unit->GetCircuitDef()];
			u.frames += delta;
			u.inside += isInside ? delta : 0;
		}
	}
}

bool IFighterTask::IsKited(const CEnemyInfo* enemy) const
{
	const CCircuitDef* edef = enemy->GetCircuitDef();
	return (edef != nullptr) && edef->IsAttrKite() && (manager->GetCircuit()->GetMilitaryManager()->GetKiteRange() > 0.f);
}

void IFighterTask::OrderOnTarget(std::vector<SFireClaim>& claims, std::vector<SOrder>& orders, int frame,
		bool isDirect, float safeThreat, int timeout)
{
	const int targetTile = manager->GetCircuit()->GetInflMap()->Pos2Index(target->GetFightPos());
	const AIFloat3& tPos = target->GetFightPos();
	if (std::any_of(orders.begin(), orders.end(), [](const SOrder& o) { return o.discRadius <= 0.f; })) {
		lastOrderTargetPos = tPos;  // units ordered on the group's target (escorts alone don't reset its drift)
	}
	std::stable_sort(orders.begin(), orders.end(), [](const SOrder& a, const SOrder& b) { return a.range > b.range; });
	float arcBearing;
	const float* arc = GetFireArcBearing(arcBearing) ? &arcBearing : nullptr;  // once for the whole group
	std::unordered_map<size_t, SJointSpot> jointSpots;  // quota.joint_spots: order index -> its search's result
	std::vector<AIFloat3> solvedClaims;  // the claims the solve searched with
	if (manager->GetCircuit()->GetMilitaryManager()->IsJointSpots()) {
		solvedClaims.reserve(claims.size());
		for (const SFireClaim& c : claims) {
			solvedClaims.push_back(c.pos);
		}
		SolveJointSpots(claims, orders, safeThreat, arc, jointSpots);
	}
	// A unit the solve found no safe spot for: that search holds only while no claim has moved since (other units'
	// new spots back up spots near them: it may find one now, as the greedy pick always did)
	auto isClaimsAsSolved = [&]() {
		for (size_t i = 0; i < claims.size(); ++i) {
			if (claims[i].pos != solvedClaims[i]) {
				return false;
			}
		}
		return true;
	};
	for (size_t k = 0; k < orders.size(); ++k) {
		const SOrder& order = orders[k];
		SFireClaim& claim = claims[order.claim];
		CCircuitUnit* unit = claim.unit;
		AIFloat3 firePos;
		if (order.discRadius > 0.f) {  // an escort
			if (!OrderInDisc(claims, order, safeThreat, timeout)) {
				HoldInDisc(claim, order.discRadius, frame, timeout);
			}
			continue;
		}
		if ((order.enemy != target) && AttackMeleeOther(claims, order.claim, safeThreat, order.enemy, timeout)) {
			continue;
		}  // else no safe spot by that enemy: the group's target after all
		// Melee: a close spot right next to the target, unless its death explosion is a blast for the unit, then a
		// normal firing spot within weapon range as ranged units pick
		const bool isMelee = IsCloseSpot(unit, target);
		if (IsBlastOutranged(unit, target)) {
			LogBlastKeep(unit, target);
		}
		auto jit = jointSpots.find(k);
		FireSpot spot;
		if ((jit != jointSpots.end()) && ((jit->second.spot == FireSpot::SPOT) || isClaimsAsSolved())) {
			spot = jit->second.spot;
			firePos = jit->second.pos;
		} else {
			spot = FindFireSpot(claims, order.claim, safeThreat, arc, isMelee, target, firePos);
		}
		// Melee with no safe spot next to the target: a safe spot within weapon range (the ranged search) before it
		// holds or walks in anyway. Units without a real gun find nothing new there (their range is as short)
		if (isMelee && ((FireSpot::HOLD == spot) || (FireSpot::RISKY == spot))) {
			AIFloat3 rangedPos;
			if (FindFireSpot(claims, order.claim, safeThreat, arc, false, target, rangedPos) == FireSpot::SPOT) {
				spot = FireSpot::SPOT;
				firePos = rangedPos;
			}
		}
		if ((FireSpot::RISKY == spot) && !IsRiskySpotAllowed()) {
			// Nowhere safe, here neither, and no walk in alone: it holds where it stands, marked as on a RISKY spot,
			// for the squad's pull-back to take it out (ISquadTask::PullBackEndangered)
			const AIFloat3& uPos = unit->GetPos(frame);
			claim.pos = uPos;
			fireSpots[unit] = {uPos, frame, true};
			unit->HoldFire(uPos, target, targetTile, timeout);
			continue;
		}
		switch (spot) {
			case FireSpot::SPOT:
			case FireSpot::RISKY:  // RISKY: nowhere safe, not here either: the least dangerous spot
			case FireSpot::KITE: {  // KITE: too near a kited enemy: step out, fight from there (no chase back in)
				claim.pos = firePos;
				fireSpots[unit] = {firePos, frame, FireSpot::RISKY == spot};
				if (isFireSpotChase && (FireSpot::KITE != spot)) {
					unit->AttackFrom(firePos, target, targetTile, timeout);
				} else {
					unit->FightFrom(firePos, target, targetTile, timeout);
				}
			} break;
			case FireSpot::HOLD: {  // every spot dangerous, here is safe: stay, fight what comes into range
				claim.pos = firePos;
				fireSpots.erase(unit);
				// In range from here, height-aware (else the engine walks it in): stays here after
				if (isHoldAttack && (firePos.SqDistance2D(tPos) <= SQUARE(GetFireRangeFrom(unit, target, order.range, firePos.y)))) {
					unit->AttackFrom(firePos, target, targetTile, timeout);
				} else {
					unit->HoldFire(firePos, target, targetTile, timeout);
				}
			} break;
			default: {  // no usable range (or melee spots off)
				fireSpots.erase(unit);
				if (isDirect) {
					unit->Attack(target, targetTile, timeout);  // keeps target priority
				} else {
					unit->Attack(target->GetFightPos(), target, targetTile, timeout);
				}
			} break;
		}
	}
}

bool IFighterTask::IsArmedUnit(const CCircuitDef* cdef)
{
	return cdef->IsAttacker() && !cdef->IsDeathBomb();
}

bool IFighterTask::IsUnarmedSupport(const CCircuitDef* cdef)
{
	return cdef->IsRoleSupport() && !IsArmedUnit(cdef);
}

bool IFighterTask::IsAntiAirOnly(const CCircuitDef* cdef)
{
	return cdef->HasAntiAir() && !cdef->HasAntiLand() && !cdef->HasAntiWater();
}

bool IFighterTask::IsEscortUnit(CCircuitUnit* unit) const
{
	return IsUnarmedSupport(unit->GetCircuitDef());
}

bool IFighterTask::IsDiscBanned(const CEnemyInfo* enemy, const CCircuitDef* cdef) const
{
	return spotDiscBans.find(std::make_pair(enemy, static_cast<int>(cdef->GetId()))) != spotDiscBans.end();
}

bool IFighterTask::IsDiscReach(CCircuitUnit* unit, const CEnemyInfo* enemy, float r) const
{
	const float range = GetFireRange(unit, enemy);
	return (range >= SQUARE_SIZE * 4) && (enemy->GetFightPos().SqDistance2D(spotDiscPos) <= SQUARE(r + range * FIRE_RADIUS));
}

bool IFighterTask::OrderInDisc(std::vector<SFireClaim>& claims, const SOrder& order, float safeThreat, int timeout)
{
	SFireClaim& claim = claims[order.claim];
	CCircuitUnit* unit = claim.unit;
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	for (int i = 0; i < 2; ++i) {
		CEnemyInfo* enemy = (i == 0) ? order.enemy : order.alt;
		if (enemy == nullptr) {
			continue;
		}
		// Spots on the arc from the enemy towards the disc's centre (not towards the unit, which may stand at its edge)
		const AIFloat3 toDisc = spotDiscPos - enemy->GetFightPos();
		const float bearing = (toDisc.SqLength2D() > 1.f) ? atan2f(toDisc.z, toDisc.x) : 0.f;
		isSpotDisc = true;
		spotDiscSqRadius = SQUARE((i == 0) ? order.discRadius : order.altRadius);
		AIFloat3 firePos;
		const FireSpot spot = FindFireSpot(claims, order.claim, safeThreat, &bearing, false, enemy, firePos);
		isSpotDisc = false;
		if ((FireSpot::SPOT != spot) && (FireSpot::KITE != spot)) {  // KITE: a step out of a kite disc, fought from too
			spotDiscBans[std::make_pair(enemy, static_cast<int>(unit->GetCircuitDef()->GetId()))] = frame + DISC_BAN;
			continue;
		}
		if (enemy != unit->GetTarget()) {
			CCircuitDef* edef = enemy->GetCircuitDef();
			circuit->DLOG("ESCORT %s #%i on %s%s", unit->GetCircuitDef()->GetDef()->GetName(), unit->GetId(),
					(edef != nullptr) ? edef->GetDef()->GetName() : "blip", (enemy == target) ? " (group target)" : "");
		}
		claim.pos = firePos;
		fireSpots[unit] = {firePos, frame, false};
		unit->FightFrom(firePos, enemy, circuit->GetInflMap()->Pos2Index(enemy->GetFightPos()), timeout);
		return true;
	}
	return false;
}

void IFighterTask::HoldInDisc(SFireClaim& claim, float discRadius, int frame, int timeout)
{
	CCircuitUnit* unit = claim.unit;
	CCircuitAI* circuit = manager->GetCircuit();
	if (unit->GetTarget() != nullptr) {
		circuit->DLOG("ESCORT %s #%i holds: nothing to hit from its disc", unit->GetCircuitDef()->GetDef()->GetName(),
				unit->GetId());
	}
	fireSpots.erase(unit);
	unit->ClearTarget();
	const AIFloat3& uPos = unit->GetPos(frame);
	const float dist = uPos.distance2D(spotDiscPos);
	if (dist <= discRadius) {
		claim.pos = uPos;
		unit->HoldFire(uPos, nullptr, -1, timeout);
		return;
	}
	AIFloat3 holdPos = spotDiscPos + (uPos - spotDiscPos) * (discRadius * DISC_HOLD_IN / dist);
	CTerrainManager::CorrectPosition(holdPos);
	claim.pos = holdPos;
	TRY_UNIT(circuit, unit,
		unit->CmdMoveTo(holdPos, UNIT_COMMAND_OPTION_RIGHT_MOUSE_KEY, timeout);
		unit->CmdWantedSpeed(NO_SPEED_LIMIT);
	)
}

bool IFighterTask::AttackMeleeOther(std::vector<SFireClaim>& claims, size_t self, float safeThreat, CEnemyInfo* enemy,
		int timeout)
{
	SFireClaim& claim = claims[self];
	CCircuitUnit* unit = claim.unit;
	CCircuitAI* circuit = manager->GetCircuit();
	const int frame = circuit->GetLastFrame();
	AIFloat3 firePos;
	// No group arc: that is the group target's side
	if (FindFireSpot(claims, self, safeThreat, nullptr, true, enemy, firePos) != FireSpot::SPOT) {
		meleeBans[enemy] = frame + MELEE_BAN;  // no safe spot by it: not a valid target for a while, for any of ours
		return false;
	}
	const int tile = circuit->GetInflMap()->Pos2Index(enemy->GetFightPos());
	if (unit->GetTarget() != enemy) {
		CCircuitDef* edef = enemy->GetCircuitDef();
		CCircuitDef* tdef = target->GetCircuitDef();
		circuit->DLOG("MELEE %s #%i on %s (over the cap on %s)", unit->GetCircuitDef()->GetDef()->GetName(),
				unit->GetId(), edef->GetDef()->GetName(), (tdef != nullptr) ? tdef->GetDef()->GetName() : "blip");
	}
	claim.pos = firePos;
	fireSpots[unit] = {firePos, frame, false};
	if (isFireSpotChase) {
		unit->AttackFrom(firePos, enemy, tile, timeout);
	} else {
		unit->FightFrom(firePos, enemy, tile, timeout);
	}
	return true;
}

bool IFighterTask::IsOutOfReach(CCircuitUnit* unit, int frame) const
{
	return (fireSpotReach > 0.f)
		&& (unit->GetPos(frame).SqDistance2D(target->GetFightPos()) > SQUARE(GetFireRange(unit) * fireSpotReach));
}

float IFighterTask::GetFireRange(CCircuitUnit* unit, const CEnemyInfo* enemy) const
{
	// a jumper in flight: by where it lands (water or not)
	// a dynamic commander: by its fitted weapons (CCircuitUnit::GetFireRange)
	return unit->GetFireRange(CCircuitDef::GetRangeType(enemy->GetCircuitDef(), enemy->GetFightPos()));
}

float IFighterTask::GetSpotRange(CCircuitUnit* unit, const CEnemyInfo* enemy) const
{
	if (IsCloseSpot(unit, enemy)) {
		return GetCloseRange(unit, enemy);
	}
	// Melee spots off: 0 for a melee unit, no usable range (direct Attack, as before)
	const bool isOff = IsMeleeUnit(unit) && (GetCloseRange(unit, enemy) <= 0.f);
	return isOff ? 0.f : GetFireRange(unit, enemy);
}

float IFighterTask::GetCloseRange(CCircuitUnit* unit, const CEnemyInfo* enemy) const
{
	const float gap = manager->GetCircuit()->GetMilitaryManager()->GetAttackMeleeSpot();
	if (gap < 0.f) {
		return 0.f;  // off: no usable range, direct Attack as before
	}
	// Right next to the target: both bodies plus the gap, never beyond the weapon's reach
	CCircuitDef* cdef = unit->GetCircuitDef();
	CCircuitDef* edef = enemy->GetCircuitDef();
	const float bodies = cdef->GetRadius() + ((edef != nullptr) ? edef->GetRadius() : 0.f);
	return std::min(GetFireRange(unit, enemy), bodies + gap);
}

bool IFighterTask::IsMeleeBlast(CCircuitUnit* unit, const CEnemyInfo* enemy) const
{
	const float share = manager->GetCircuit()->GetMilitaryManager()->GetAttackMeleeBlast();
	CCircuitDef* cdef = unit->GetCircuitDef();
	CCircuitDef* edef = enemy->GetCircuitDef();
	return (share >= 0.f) && (edef != nullptr) && !cdef->IsDeathBomb() && !edef->IsAttrAlwaysMelee()
		&& (edef->GetDeathDamage() > 0.f) && (edef->GetDeathDamage() >= share * cdef->GetHealth())
		&& (edef->GetDeathAoe() > GetCloseRange(unit, enemy) * FIRE_RADIUS);  // reaches its close spots
}

bool IFighterTask::IsCloseIn(CCircuitUnit* unit, const CEnemyInfo* enemy) const
{
	const CCircuitDef* cdef = unit->GetCircuitDef();
	const CCircuitDef* edef = enemy->GetCircuitDef();
	if ((edef == nullptr) || !IsArmedUnit(cdef) || cdef->IsAbleToFly()
		|| !(cdef->IsRoleAssault() || cdef->IsRoleRiot() || cdef->IsRoleScout() || cdef->IsRoleRaider()))
	{
		return false;
	}
	return (edef->IsAttrAlwaysMelee() && !edef->IsAbleToFly())
		|| ((edef->GetMaxShield() > 0.f) && !IsArmedUnit(edef)  // unarmed shielder: its shield may be out of reach
			&& (GetFireRange(unit, enemy) * FIRE_BAND_MAX > edef->GetShieldRadius()));  // else its spots are inside
}

void IFighterTask::LogBlastKeep(CCircuitUnit* unit, const CEnemyInfo* enemy) const
{
	if (unit->GetTarget() != enemy) {
		CCircuitDef* edef = enemy->GetCircuitDef();
		manager->GetCircuit()->DLOG("MELEE %s #%i fires at %s from range: blast %.0f, keeps %.0f, range %.0f",
				unit->GetCircuitDef()->GetDef()->GetName(), unit->GetId(), edef->GetDef()->GetName(), edef->GetDeathAoe(),
				GetBlastKeep(unit, enemy), GetFireRange(unit, enemy));
	}
}

float IFighterTask::GetBlastKeep(CCircuitUnit* unit, const CEnemyInfo* enemy) const
{
	// The engine damages a unit by the distance to its body, not its centre
	return IsMeleeBlast(unit, enemy) ? enemy->GetCircuitDef()->GetDeathAoe() + unit->GetCircuitDef()->GetRadius() : 0.f;
}

bool IFighterTask::IsBlastOutranged(CCircuitUnit* unit, const CEnemyInfo* enemy) const
{
	const float keep = GetBlastKeep(unit, enemy);
	return (keep > 0.f) && (GetFireRange(unit, enemy) * FIRE_RADIUS > keep);
}

bool IFighterTask::IsCloseSpot(CCircuitUnit* unit, const CEnemyInfo* enemy) const
{
	// A blast it can fire at from outside: a normal spot (on the ring at FIRE_RADIUS x its range, see FindFireSpot)
	return (IsMeleeUnit(unit) || (IsCloseIn(unit, enemy) && (closeOverflow.find(unit) == closeOverflow.end())))
		&& (GetCloseRange(unit, enemy) > 0.f)
		&& !IsBlastOutranged(unit, enemy);
}

int IFighterTask::GetMeleeCap(CCircuitUnit* unit, const CEnemyInfo* enemy) const
{
	const int maxCount = manager->GetCircuit()->GetMilitaryManager()->GetAttackMeleeMax();
	// Bodies round the whole close-spot ring, a little apart
	const float ring = GetCloseRange(unit, enemy) * FIRE_RADIUS;
	const float slot = unit->GetCircuitDef()->GetRadius() * 2.f + SQUARE_SIZE * 2;
	const int room = static_cast<int>(2.f * static_cast<float>(M_PI) * ring / std::max(slot, 1.f));
	return std::max(1, std::min(maxCount, room));
}

void IFighterTask::AssignMeleeTargets(const std::vector<SFireClaim>& claims, int frame,
		std::map<CCircuitUnit*, CEnemyInfo*>& outTargets)
{
	closeOverflow.clear();  // and IsCloseSpot below reads every IsCloseIn unit as closing in
	CCircuitAI* circuit = manager->GetCircuit();
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	if (militaryMgr->GetAttackMeleeMax() <= 0) {
		return;  // off: every melee unit on the group's target
	}
	// Melee units Attack may order that close in on the target, nearest first; already on it: a head start, so they
	// keep it rather than swap with one that walked a little closer
	const AIFloat3& tPos = target->GetFightPos();  // where its close spots are (a jumper's landing spot)
	struct SMelee {
		CCircuitUnit* unit;
		float dist;
	};
	std::vector<SMelee> melees;
	bool isAnyElsewhere = false;  // a unit on another target: it may keep it
	bool isAnyMelee = false;  // only IsCloseIn units: no other targets to look for
	for (const SFireClaim& c : claims) {
		CCircuitUnit* unit = c.unit;
		if (!IsCloseSpot(unit, target) || (unit->Blocker() != nullptr)
			|| IsScooting(unit) || IsOutOfReach(unit, frame) || IsEscortUnit(unit))
		{
			continue;
		}
		const bool isOnTarget = (unit->GetTarget() == target);
		isAnyElsewhere |= !isOnTarget;
		isAnyMelee |= IsMeleeUnit(unit);
		melees.push_back({unit, unit->GetPos(frame).distance2D(tPos) - (isOnTarget ? MELEE_STICK : 0.f)});
	}
	if (melees.empty()
		|| (!isAnyElsewhere && (melees.size() <= static_cast<size_t>(GetMeleeCap(melees[0].unit, target)))))
	{
		return;  // all on the target, within its cap
	}
	std::stable_sort(melees.begin(), melees.end(), [](const SMelee& a, const SMelee& b) { return a.dist < b.dist; });

	// Other targets: enemies in sight (known type, real position) near the group's target, on the ground, not banned,
	// nor held by a set piece the group waits in (a member out of its reach: the fight starts together)
	std::vector<CEnemyInfo*> others;
	const float spread = militaryMgr->GetAttackMeleeSpread();
	const CSetPiece* setPiece = militaryMgr->GetSetPiece();
	for (auto& kv : circuit->GetEnemyInfos()) {
		if (!isAnyMelee) {
			break;
		}
		CEnemyInfo* enemy = kv.second;
		CCircuitDef* edef = enemy->GetCircuitDef();
		const AIFloat3& ePos = enemy->GetFightPos();
		if ((enemy != target) && enemy->IsInLOS() && !enemy->IsHidden() && (edef != nullptr) && !edef->IsAbleToFly()
			&& (ePos.y >= -SQUARE_SIZE * 5) && (ePos.SqDistance2D(tPos) <= SQUARE(spread))
			&& (meleeBans.find(enemy) == meleeBans.end()) && !setPiece->IsHeldFire(this, enemy))
		{
			others.push_back(enemy);
		}
	}
	// May this unit close in on that other enemy: one it can hit and may chase, not a blast, with room left
	std::map<const CEnemyInfo*, int> load;  // melee units on each enemy
	auto isValid = [&](CCircuitUnit* unit, CEnemyInfo* enemy) {
		CCircuitDef* cdef = unit->GetCircuitDef();
		const int ecat = enemy->GetCircuitDef()->GetCategory();
		return ((cdef->GetTargetCategory() & ecat) != 0) && ((cdef->GetNoChaseCategory() & ecat) == 0)
			&& !IsMeleeBlast(unit, enemy) && (load[enemy] < GetMeleeCap(unit, enemy));
	};
	auto assign = [&](CCircuitUnit* unit, CEnemyInfo* enemy) {
		++load[enemy];
		outTargets[unit] = enemy;
	};

	// Engaged: a unit at its close spot by another enemy keeps it until it dies (no walking off a half-dead kill)
	std::vector<CCircuitUnit*> rest;
	for (const SMelee& m : melees) {
		CCircuitUnit* unit = m.unit;
		CEnemyInfo* cur = nullptr;
		if ((unit->GetTarget() != target) && IsMeleeUnit(unit)) {  // an IsCloseIn unit is only ever on the target
			auto it = std::find(others.begin(), others.end(), unit->GetTarget());  // only live ones: compared, not read
			cur = (it != others.end()) ? *it : nullptr;
		}
		const auto spot = fireSpots.find(unit);
		const float atSpot = unit->GetCircuitDef()->GetRadius() * 2.f + SQUARE_SIZE * 4;
		if ((cur != nullptr) && (spot != fireSpots.end()) && isValid(unit, cur)
			&& (unit->GetPos(frame).SqDistance2D(spot->second.pos) < SQUARE(atSpot)))
		{
			assign(unit, cur);
		} else {
			rest.push_back(unit);
		}
	}
	// The rest: the group's target up to its cap, nearest first, then each the nearest valid other enemy
	for (CCircuitUnit* unit : rest) {
		if (load[target] < GetMeleeCap(unit, target)) {
			++load[target];
			continue;  // the group's target
		}
		if (!IsMeleeUnit(unit)) {
			closeOverflow.insert(unit);  // IsCloseIn: ranged on the target, other enemies are ranged for it anyway
			continue;
		}
		const AIFloat3& uPos = unit->GetPos(frame);
		CEnemyInfo* best = nullptr;
		float bestDist = std::numeric_limits<float>::max();
		for (CEnemyInfo* enemy : others) {
			const float dist = enemy->GetFightPos().distance2D(uPos) - ((unit->GetTarget() == enemy) ? MELEE_STICK : 0.f);
			if ((dist < bestDist) && isValid(unit, enemy)
				&& circuit->GetTerrainManager()->CanMoveToPos(unit->GetArea(), enemy->GetPos()))
			{
				bestDist = dist;
				best = enemy;
			}
		}
		if (best != nullptr) {
			assign(unit, best);
		}  // else: no other valid target around, the group's target over its cap as before
	}
}

bool IFighterTask::IsInFireBand(CCircuitUnit* unit, const AIFloat3& pos, bool isClose, const CEnemyInfo* enemy,
		const fireband::SBand* useBand) const
{
	AIFloat3 cell;
	if (!isClose && GetPlannedFireCell(enemy, cell) && (pos.SqDistance2D(cell) < SQUARE(PLANNED_CELL_BAND))
		&& IsPlannedCellFor(unit, enemy, cell))
	{
		return true;  // at the inner-ring cell the group was routed to
	}
	// Ranged: from the ground there, shorter against an enemy above it (GetFireRangeFrom)
	const float range = isClose ? GetCloseRange(unit, enemy) : GetFireRangeFrom(unit, enemy, pos.y);
	// Close (melee): no lower bound, closer is fine
	const fireband::SBand band = isClose ? fireband::SBand{fireband::Case::USUAL, FIRE_RADIUS, 0.f, FIRE_BAND_MAX}
			: (useBand != nullptr) ? *useBand : GetFireBand(unit, enemy);
	const float sqDist = pos.SqDistance2D(enemy->GetFightPos());
	// cliff_reach: within half its margin, so a spot it was sent to (the full margin) stays kept
	const float maxDist = std::min(range * band.max, isClose ? range : GetCliffCap(GetFireRange(unit, enemy), range, 0.5f));
	return (sqDist >= SQUARE(range * band.min)) && (sqDist <= SQUARE(maxDist));
}

bool IFighterTask::GetKeptFireSpot(CCircuitUnit* unit, bool isClose, const CEnemyInfo* enemy, AIFloat3& outPos,
		const fireband::SBand* band) const
{
	auto it = fireSpots.find(unit);
	if ((it == fireSpots.end())
		|| (manager->GetCircuit()->GetLastFrame() > it->second.frame + SPOT_KEEP)
		|| (!IsInFireBand(unit, it->second.pos, isClose, enemy, band)
			// Outranged (CLOSER) and no safe spot farther in: it was sent to the usual ring (FindFireSpot)
			&& (isClose || (band != nullptr) || (GetFireBand(unit, enemy).kind != fireband::Case::CLOSER)
				|| !IsInFireBand(unit, it->second.pos, false, enemy, &fireband::USUAL))))
	{
		return false;
	}
	outPos = it->second.pos;
	return true;
}

void IFighterTask::SolveJointSpots(std::vector<SFireClaim>& claims, const std::vector<SOrder>& orders, float safeThreat,
		const float* arcBearing, std::unordered_map<size_t, SJointSpot>& outSpots) const
{
	// A unit's own "no spot" column: the greedy pick after the others' (rather than a spot it can't use)
	constexpr float NO_SPOT = 1e4f;
	constexpr float BLOCKED = 1e6f;  // not one of its candidates
	struct SJoint {
		size_t order;
		std::vector<SSpotCand> cands;
		std::vector<int> slots;  // each candidate's slot
	};
	std::vector<size_t> group;
	std::vector<SJoint> joints;
	std::vector<AIFloat3> slots;
	for (const bool isClose : {false, true}) {
		group.clear();
		for (size_t k = 0; k < orders.size(); ++k) {
			const SOrder& o = orders[k];
			if ((o.discRadius <= 0.f) && (o.enemy == target) && (IsCloseSpot(claims[o.claim].unit, target) == isClose)) {
				group.push_back(k);
			}
		}
		if ((group.size() < 2) || (group.size() > JOINT_MAX)) {
			continue;
		}
		joints.clear();
		slots.clear();
		for (size_t k : group) {
			SJoint j{k, {}, {}};
			AIFloat3 pos;
			const FireSpot spot = FindFireSpot(claims, orders[k].claim, safeThreat, arcBearing, isClose, target, pos,
					&j.cands);
			if (spot != FireSpot::SPOT) {
				outSpots[k] = {spot, pos};  // HOLD, RISKY, KITE or NONE: as found (melee's ranged retry follows)
				continue;
			}
			if (j.cands.empty()) {
				j.cands.push_back({pos, 0.f});  // planted: where it stands
			}
			// Spots within a crowd radius are one (melee close spots: a body's width, as FindFireSpot crowds them)
			const float crowdR = isClose
					? std::min(crowdRadius, claims[orders[k].claim].unit->GetCircuitDef()->GetRadius() * 2.f)
					: crowdRadius;
			for (const SSpotCand& c : j.cands) {
				int slot = -1;
				for (size_t s = 0; s < slots.size(); ++s) {
					if (slots[s].SqDistance2D(c.pos) < SQUARE(crowdR)) {
						slot = s;
						break;
					}
				}
				if (slot < 0) {
					slot = slots.size();
					slots.push_back(c.pos);
				}
				j.slots.push_back(slot);
			}
			joints.push_back(std::move(j));
		}
		if (joints.size() < 2) {
			continue;
		}
		const int rows = joints.size();
		const int nSlots = slots.size();
		const int cols = nSlots + rows;
		std::vector<float> cost(rows * cols, BLOCKED);
		for (int r = 0; r < rows; ++r) {
			const SJoint& j = joints[r];
			for (size_t i = 0; i < j.cands.size(); ++i) {
				float& c = cost[r * cols + j.slots[i]];
				c = std::min(c, j.cands[i].cost);
			}
			cost[r * cols + nSlots + r] = NO_SPOT;
		}
		const std::vector<int> assign = hungarian::Solve(cost, rows, cols);
		int moved = 0;  // not on its own cheapest spot
		for (int r = 0; r < rows; ++r) {
			const SJoint& j = joints[r];
			const int col = assign[r];
			if ((col < 0) || (col >= nSlots)) {
				continue;
			}
			// Its own candidate on that slot (the cheapest one, if two of its own were merged)
			int best = -1;
			for (size_t i = 0; i < j.cands.size(); ++i) {
				if ((j.slots[i] == col) && ((best < 0) || (j.cands[i].cost < j.cands[best].cost))) {
					best = i;
				}
			}
			if (best < 0) {
				continue;
			}
			moved += (best > 0) ? 1 : 0;
			outSpots[j.order] = {FireSpot::SPOT, j.cands[best].pos};
			claims[orders[j.order].claim].pos = j.cands[best].pos;  // the greedy picks after see it
		}
		if (rows >= 3) {
			manager->GetCircuit()->GetMilitaryManager()->CountJointSolve(rows, moved);
		}
	}
}

bool IFighterTask::IsOnFreshSpot(CCircuitUnit* unit, int frame, bool isRiskyOnly) const
{
	auto it = fireSpots.find(unit);
	return (it != fireSpots.end()) && (!isRiskyOnly || it->second.isRisky) && (frame < it->second.frame + RISKY_GRACE);
}

float IFighterTask::GetSupportAt(const std::vector<SFireClaim>& claims, size_t self, const AIFloat3& p,
		float safeThreat) const
{
	float s = std::max(claims[self].power, THREAT_MIN);
	size_t count = 1;
	for (size_t i = 0; i < claims.size(); ++i) {
		if ((i != self) && (claims[i].pos.SqDistance2D(p) < SQUARE(SUPPORT_RADIUS))) {
			s += claims[i].power;
			++count;
		}
	}
	return std::min(s * powerMod * GetCountPowerMod(count), safeThreat);
}

IFighterTask::FireSpot IFighterTask::FindFireSpot(const std::vector<SFireClaim>& claims, size_t self, float safeThreat,
		const float* arcBearing, bool isClose, const CEnemyInfo* enemy, AIFloat3& outPos,
		std::vector<SSpotCand>* outCands) const
{
	const fireband::SBand band = GetFireBand(claims[self].unit, enemy);
	const FireSpot spot = FindBandSpot(claims, self, safeThreat, arcBearing, isClose, enemy, band, outPos, outCands);
	// Outranged by a mobile target: well inside our range if any spot there is safe, else on the usual ring
	return (isClose || (band.kind != fireband::Case::CLOSER) || (spot == FireSpot::SPOT)) ? spot
			: FindBandSpot(claims, self, safeThreat, arcBearing, isClose, enemy, fireband::USUAL, outPos, outCands);
}

IFighterTask::FireSpot IFighterTask::FindBandSpot(const std::vector<SFireClaim>& claims, size_t self, float safeThreat,
		const float* arcBearing, bool isClose, const CEnemyInfo* enemy, const fireband::SBand& band, AIFloat3& outPos,
		std::vector<SSpotCand>* outCands) const
{
	CCircuitUnit* unit = claims[self].unit;
	const float range = isClose ? GetCloseRange(unit, enemy) : GetFireRange(unit, enemy);  // close: next to it
	if (range < SQUARE_SIZE * 4) {
		return FireSpot::NONE;
	}
	CCircuitAI* circuit = manager->GetCircuit();
	const AIFloat3& tPos = enemy->GetFightPos();  // a jumper in flight: where it lands
	const AIFloat3& uPos = unit->GetPos(circuit->GetLastFrame());
	if (unit->IsPlanted()) {
		outPos = uPos;  // "plant": it stands where it is (its orders become set-target), claiming no spot it won't use
		return FireSpot::SPOT;
	}
	CThreatMap* threatMap = circuit->GetThreatMap();
	// Kited enemies' keep-out discs: no spot inside one, whatever the target, close spots of an IsCloseIn unit too (melee
	// units have none)
	std::vector<SKiteDisc> discs;
	GetKiteDiscs(unit, discs);
	bool isKiteDropped = false;  // a candidate fell in a disc
	const float strength = std::max(claims[self].power, THREAT_MIN);
	const float wThreat = circuit->GetMilitaryManager()->GetAttackSpotThreat();
	const float step = threatMap->GetSquareSize();
	const bool hasDangerLine = (safeThreat > 0.f);

	// Local support: the unit stands alone at its spot, so a spot is judged against the strength of our units
	// heading to within SUPPORT_RADIUS of it (itself included), not the whole group's; never more than that
	// The group size bonus (GetCountPowerMod) counts only those units
	auto supportAt = [&](const AIFloat3& p) {
		return GetSupportAt(claims, self, p, safeThreat);
	};
	// Danger = what the task's escape calls dangerous (same allowance as its IsInDanger), for the local support.
	// The allowance is always above 0, so where there is no threat there is no danger (no need to work it out)
	// share < 1: the margin's stricter line (quota.danger_margin), which a SPOT is looked for under first
	auto isDanger = [&](const AIFloat3& p, float threat, float share = 1.f) {
		return hasDangerLine && (threat > 0.f)
				&& (threat >= share * GetAllowedThreatFor(p, supportAt(p),
						(share > 0.f) ? threat / share : std::numeric_limits<float>::max()));
	};
	const float startThreat = GetTaskThreatAt(unit, uPos);
	const bool isSafeHere = hasDangerLine && !isDanger(uPos, startThreat);

	// Straight walk from the unit to p: is it dangerous, and its worst threat. A unit already in danger may
	// step out: the danger it starts in is ignored until the line leaves it, unless it gets hotter than here.
	// share < 1: judged against the margin's line from the start, so a unit in the margin band may step out of it too
	auto checkWalk = [&](const AIFloat3& p, float& outPeak, float share = 1.f) {
		outPeak = 0.f;
		AIFloat3 dir = p - uPos;
		dir.y = 0.f;
		const float dist = dir.Length2D();
		if (!hasDangerLine || (dist <= step)) {
			return false;
		}
		dir /= dist;
		bool isLeft = !isDanger(uPos, startThreat, share);
		bool isWalkDanger = false;
		for (float d = step; d < dist; d += step) {
			AIFloat3 q = uPos + dir * d;
			CTerrainManager::CorrectPosition(q);
			const float qThreat = GetTaskThreatAt(unit, q);
			if (!isDanger(q, qThreat, share)) {
				isLeft = true;
			} else if (isLeft || (qThreat > startThreat)) {
				isWalkDanger = true;
				outPeak = std::max(outPeak, qThreat);
			}
		}
		return isWalkDanger;
	};

	// Candidate spots. Cost: threat (the worse of spot and walk), crowding by other claims and by other groups (spreadClaims), walking distance
	struct SCandidate {
		AIFloat3 pos;
		float threat;
		int crowd;  // other claims within crowdR
		int spread;  // other groups with a claim within spreadRadius (held: older ones only)
		float dist;  // walking distance / range
		float walkPeak = -1.f;  // worst threat of a dangerous walk there, 0: safe walk; < 0: not walked yet
		float cost = 0.f;  // with a safe walk
		float ground = 0.f;  // spider_high_ground: off a ridge (hiGround below)
	};
	// Melee close spots: a crowding claim costs CROWD_CLOSE of walk on its own, not scaled by attack_spot_threat as
	// for ranged spots, whose walk is normalised by a much longer range (there it is worth only a few elmos here)
	const float crowdCost = isClose ? CROWD_CLOSE : wThreat * CROWD_WEIGHT;
	auto costOf = [&](const SCandidate& c, float worst) {
		return wThreat * worst / strength + crowdCost * c.crowd + SPREAD_COST * c.spread + c.dist + c.ground;
	};
	// With lifts (GetUnitSightLifts), only spots with a line of fire to the target, judged from the ground there:
	// stricter than the pick's (sectors' highest points), so a unit at its spot never reads the target as out of sight.
	// And only spots it walks to directly: one up on a plateau seen from below would be reached the long way round, on
	// the engine's path, not a route of ours. Blind or round the long way, the target needs a route (FindTarget).
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	float aimLift, targetLift;
	const bool isSight = GetUnitSightLifts(unit, enemy, aimLift, targetLift);
	const float keptLift = IsFineLof() ? LOF_KEPT_LIFT : 0.f;  // the sector test has no grazing line to flip on
	// spider_high_ground (CTerrainManager::GetHighGround), not for close spots: a spot off a ridge costs up to this many
	// ranges of walk more (SCandidate::ground), and ring spots move up to the crest of their cell
	const float hiGround = isClose ? 0.f : terrainMgr->GetHighGround(unit->GetCircuitDef());
	std::vector<SCandidate> cands;
	// Melee close spots sit on a small ring: crowding by a body's width (else every spot on it crowds every other),
	// and a wider arc, so units on one target spread round it rather than queue up on one side
	const float crowdR = isClose ? std::min(crowdRadius, unit->GetCircuitDef()->GetRadius() * 2.f) : crowdRadius;
	// A melee unit on a normal spot by a blast (IsBlastOutranged): none inside the blast, its own and kept spots
	// included (the fire band reaches down to 0.6x its range, well inside a commander's blast for a Pyro)
	const float blastSqKeep = (isClose || !IsMeleeUnit(unit)) ? 0.f : SQUARE(GetBlastKeep(unit, enemy));
	const int arcSteps = isClose ? ARC_STEPS_CLOSE : ARC_STEPS;
	const float arcSpan = isClose ? ARC_SPAN_CLOSE : ARC_SPAN;
	// Other groups with a claim within spreadRadius of p, one count each (a group's claims come together); a spot the
	// unit holds (isHeld) counts only groups on their target before us, so the newcomer gives way rather than both
	// shuffling
	const int64_t spreadRank = GetSpreadRank();
	auto countSpread = [&](const AIFloat3& p, bool isHeld) {
		int count = 0;
		int64_t counted = -1;  // the group last counted
		for (size_t i = 0; i < spreadClaims.size(); ++i) {
			const int64_t rank = spreadRanks[i];
			if ((rank != counted) && (!isHeld || (rank < spreadRank))
				&& (spreadClaims[i].SqDistance2D(p) < SQUARE(spreadRadius)))
			{
				++count;
				counted = rank;
			}
		}
		return count;
	};
	// Its own side of the arc (GetFireFrontCentre: attack groups' leader): its angle off the centre's bearing from the
	// target, widened by its distance over the arc's radius, keeps a unit walking in at its place across the group's
	// width, where its nearest spots would close in on the target's bearing. At or inside its arc it keeps its own
	// bearing, so a unit at its spot or in its fire band isn't moved. Not round the far side (beyond the arc's span of
	// the centre), nor by a centre too near the target for its bearing to mean much (a melee leader), nor for escorts
	const AIFloat3 u = uPos - tPos;
	const float radius = range * (isClose ? FIRE_RADIUS : band.ring);
	const float span = static_cast<float>(M_PI) * arcSpan;
	AIFloat3 centre;
	bool isSide = false;
	float sideBearing = 0.f;
	if (!isClose && !isSpotDisc && GetFireFrontCentre(centre)) {
		const AIFloat3 c = centre - tPos;
		const float off = atan2f(c.x * u.z - c.z * u.x, c.x * u.x + c.z * u.z);  // signed, from c to u
		isSide = (c.SqLength2D() >= SQUARE(radius / 2)) && (fabsf(off) <= span);
		sideBearing = ((arcBearing != nullptr) ? *arcBearing : atan2f(c.z, c.x))
				+ utils::clamp(off * std::max(u.Length2D() / radius, 1.f), -span, span);
	}
	const int frame = circuit->GetLastFrame();
	// isPlanned: at the planned cell (GetPlannedFireCell), walked to on the group's route, not straight
	auto add = [&](const AIFloat3& p, bool isHeld, bool isPlanned = false) {
		if ((isSpotDisc && (p.SqDistance2D(spotDiscPos) > spotDiscSqRadius)) || IsSpotBanned(unit, p, frame)
			|| (isSight && (!IsFireLineClear(p, unit, enemy, aimLift + (isHeld ? keptLift : 0.f), targetLift)
			|| (!isPlanned && !terrainMgr->IsWalkClear(unit->GetArea(), uPos, p, WALK_CLIMB))))
			|| !IsFireSpotAllowed(p))
		{
			return;
		}
		if ((FindKiteDisc(discs, p) != nullptr) || !IsKiteWalkClear(discs, uPos, p)) {
			isKiteDropped = true;
			return;
		}
		if (p.SqDistance2D(tPos) < blastSqKeep) {
			return;
		}
		int crowd = 0;
		for (size_t i = 0; i < claims.size(); ++i) {
			if ((i != self) && (claims[i].pos.SqDistance2D(p) < SQUARE(crowdR))) {
				++crowd;
			}
		}
		// Off its side: the arc's length between the two bearings
		const float side = !isSide ? 0.f
				: SIDE_WEIGHT * radius * utils::angle_diff(atan2f(p.z - tPos.z, p.x - tPos.x), sideBearing);
		SCandidate c{p, GetTaskThreatAt(unit, p), crowd, countSpread(p, isHeld), (p.distance2D(uPos) + side) / range};
		c.ground = hiGround * (1.f - terrainMgr->GetRidgeShare(p));
		c.cost = costOf(c, std::max(c.threat, 0.f));
		cands.push_back(c);
	};
	// On the group's planned arc (arcBearing), if it has one
	auto isOnArc = [&](const AIFloat3& p) {
		const AIFloat3 d = p - tPos;
		return (arcBearing == nullptr) || (d.Length2D() < 1.f)
			|| (utils::angle_diff(atan2f(d.z, d.x), *arcBearing) <= static_cast<float>(M_PI) * arcSpan + 1e-3f);
	};
	// Its last spot, and where it stands, while in the fire band (and on the planned arc): the distance term
	// favours them
	AIFloat3 keptPos;
	if (GetKeptFireSpot(unit, isClose, enemy, keptPos, &band) && isOnArc(keptPos)) {
		add(keptPos, true);
	}
	const size_t keptCount = cands.size();  // its last spot: no margin (see SPOT)
	if (IsInFireBand(unit, uPos, isClose, enemy, &band) && isOnArc(uPos)) {
		add(uPos, true);
	}
	const float rangeLift = GetRangeLift(unit->GetCircuitDef(), enemy);
	// Spots on an arc around the target, facing us or the planned side (+-45 degrees: keeps the group together;
	// melee close spots +-90, see crowdR), or round the unit's own side
	const float bearing = (arcBearing != nullptr) ? *arcBearing
			: isSide ? sideBearing : (u.Length2D() > 1.f) ? atan2f(u.z, u.x) : 0.f;
	for (int i = -arcSteps; i <= arcSteps; ++i) {
		const float angle = bearing + i * static_cast<float>(M_PI) * arcSpan / arcSteps;
		// Against an enemy above, each ranged spot comes in to the range from its own ground (GetRingPoint)
		AIFloat3 p = GetRingPoint(tPos, angle, radius, unit->GetCircuitDef(), isClose ? 0.f : range, rangeLift);
		if (hiGround > 0.f) {  // the crest of its cell, if as far in as the ring from its height
			const AIFloat3 crest = terrainMgr->GetCrestPos(p);
			if (crest.distance2D(tPos) <= GetSpotRadius(radius, range, GetFireRangeFrom(unit, enemy, range, crest.y))) {
				p = crest;
			}
		}
		if (terrainMgr->CanMoveToPos(unit->GetArea(), p)) {
			add(p, false);
		}
	}
	// The inner-ring cell the group was routed to (a cliff top or face, inside the ring above), and 4 spots round it:
	// only for a unit it is for (IsPlannedCellFor) with no spot yet (none on its ring sees the target)
	AIFloat3 plannedCell;
	if (!isClose && !isSpotDisc && cands.empty() && GetPlannedFireCell(enemy, plannedCell)
		&& IsPlannedCellFor(unit, enemy, plannedCell))
	{
		for (int i = -1; i < 4; ++i) {
			const float angle = i * static_cast<float>(M_PI) * 0.5f;
			AIFloat3 p = (i < 0) ? plannedCell
					: AIFloat3(plannedCell.x + PLANNED_CELL_STEP * cosf(angle), plannedCell.y,
						plannedCell.z + PLANNED_CELL_STEP * sinf(angle));
			CTerrainManager::CorrectPosition(p);
			if (terrainMgr->CanMoveToPos(unit->GetArea(), p)) {
				add(p, false, true);
			}
		}
	}

	// SPOT: the cheapest spot with a safe walk there (ties: the earlier candidate). The walk is the costly check,
	// so spots are tried cheapest first and only until one passes. First with a margin under the danger line
	// (quota.danger_margin): a spot just under it tips over as soon as the unit takes a few hits or a turret is seen.
	// Its last spot passes at the line, so threat wavering around the margin doesn't shuttle it between two spots.
	// Then, if none passed, at the line itself as before
	std::vector<size_t> order(cands.size());
	std::iota(order.begin(), order.end(), 0);
	std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return cands[a].cost < cands[b].cost; });
	const float margin = circuit->GetMilitaryManager()->GetDangerMargin();
	// outCands: the walk is checked on further spots, cheapest first, until JOINT_CANDS pass in that pass, or the next
	// costs over JOINT_BAND more than the first (a spot that dear only matters when every cheaper one is taken, and then
	// the greedy pick after the solve finds it): the solve costs few walk checks more than the greedy pick
	auto isPastBand = [&](const SCandidate& c) {
		return (outCands != nullptr) && !outCands->empty() && (c.cost > outCands->front().cost + JOINT_BAND);
	};
	auto takeSpot = [&](const SCandidate& c) {
		if (outCands->empty()) {
			outPos = c.pos;
		}
		outCands->push_back({c.pos, c.cost});
		return outCands->size() >= JOINT_CANDS;
	};
	if (outCands != nullptr) {
		outCands->clear();
	}
	if (margin < 1.f) {
		float peak;
		for (size_t i : order) {
			SCandidate& c = cands[i];
			if (isPastBand(c)) {
				break;
			}
			const float share = (i < keptCount) ? 1.f : margin;
			if (!isDanger(c.pos, c.threat, share) && !checkWalk(c.pos, peak, share)) {
				if (outCands == nullptr) {
					outPos = c.pos;
					return FireSpot::SPOT;
				}
				if (takeSpot(c)) {
					break;
				}
			}
		}
		if ((outCands != nullptr) && !outCands->empty()) {
			return FireSpot::SPOT;
		}
	}
	for (size_t i : order) {
		SCandidate& c = cands[i];
		if (isPastBand(c)) {
			break;
		}
		if (!isDanger(c.pos, c.threat) && !checkWalk(c.pos, c.walkPeak)) {
			if (outCands == nullptr) {
				outPos = c.pos;
				return FireSpot::SPOT;
			}
			if (takeSpot(c)) {
				break;
			}
		}
	}
	if ((outCands != nullptr) && !outCands->empty()) {
		return FireSpot::SPOT;
	}
	// KITE: it stands too near a kited enemy and no spot is clear of them all: a step out, straight away from the one it
	// is deepest in first, then to either side. The first safe one (spot and walk); else, unless here is safe (HOLD),
	// the least dangerous one
	AIFloat3 stepPos;
	float stepWorst = std::numeric_limits<float>::max();  // < 0: safe; max: no step
	if (const SKiteDisc* inDisc = FindKiteDisc(discs, uPos)) {
		AIFloat3 away = uPos - inDisc->pos;
		if (away.SqLength2D() < 1.f) {
			away = uPos - tPos;  // right on it: away from the target
		}
		const float awayBearing = (away.SqLength2D() >= 1.f) ? atan2f(away.z, away.x) : 0.f;
		for (int k : {0, 1, -1, 2, -2}) {
			const float angle = awayBearing + k * KITE_ANGLE;
			AIFloat3 p(inDisc->pos.x + inDisc->step * cosf(angle), inDisc->pos.y, inDisc->pos.z + inDisc->step * sinf(angle));
			CTerrainManager::CorrectPosition(p);
			if (!terrainMgr->CanMoveToPos(unit->GetArea(), p) || !IsFireSpotAllowed(p)
				|| (FindKiteDisc(discs, p) != nullptr) || !IsKiteWalkClear(discs, uPos, p)
				|| !terrainMgr->IsWalkClear(unit->GetArea(), uPos, p, WALK_CLIMB))
			{
				continue;
			}
			const float threat = GetTaskThreatAt(unit, p);
			float peak;
			const bool isWalkDanger = checkWalk(p, peak);
			const float worst = (isWalkDanger || isDanger(p, threat)) ? std::max(threat, peak) : -1.f;
			if (worst < stepWorst) {
				stepWorst = worst;
				stepPos = p;
			}
			if (worst < 0.f) {
				break;
			}
		}
	}
	if (stepWorst < 0.f) {
		outPos = stepPos;
		return FireSpot::KITE;
	}
	// HOLD: every spot is dangerous, here isn't
	if (isSafeHere) {
		outPos = uPos;
		return FireSpot::HOLD;
	}
	if (stepWorst < std::numeric_limits<float>::max()) {
		outPos = stepPos;
		return FireSpot::KITE;
	}
	// RISKY: the least dangerous spot, judged by the worse of walk and spot
	const SCandidate* risky = nullptr;
	float riskyCost = std::numeric_limits<float>::max();
	for (SCandidate& c : cands) {
		if (c.walkPeak < 0.f) {
			checkWalk(c.pos, c.walkPeak);
		}
		const float cost = costOf(c, std::max(c.threat, c.walkPeak));
		if (cost < riskyCost) {
			riskyCost = cost;
			risky = &c;
		}
	}
	if (risky != nullptr) {
		outPos = risky->pos;
		return FireSpot::RISKY;
	}
	// No spot in sight of the target that we walk to directly (or none we can stand on): hold rather than a direct
	// Attack, which the engine would turn into a walk round to wherever it can fire from. isHoldAttack (anti-heavy):
	// also with no lifts, so it never walks in to a spot it doesn't allow
	// Kiting too: every spot fell in a kite disc and it stands outside them, so it holds rather than walk in
	if (isSight || isHoldAttack || isKiteDropped) {
		outPos = uPos;
		return FireSpot::HOLD;
	}
	return FireSpot::NONE;
}

bool IFighterTask::IsAllHolding() const
{
	// HOLD (IFighterTask::Attack): unit with a spot range (melee too) ordered on this target without a firing spot
	const int frame = manager->GetCircuit()->GetLastFrame();
	int ranged = 0;
	for (CCircuitUnit* unit : units) {
		if (!IsSpotOrdered(unit, frame)) {
			continue;  // no spot (direct Attack), busy, a straggler: Attack gives it no spot; escorts pick their own
		}
		++ranged;
		if (!IsHoldingOff(unit, frame)) {
			return false;
		}
	}
	return ranged > 0;
}

bool IFighterTask::IsHoldingOff(CCircuitUnit* unit, int frame) const
{
	if ((unit->GetTarget() != target) || (fireSpots.find(unit) != fireSpots.end()) || IsScooting(unit)) {
		return false;  // has a spot, or steps back as it reloads (it fires)
	}
	// Can already shoot it: weapon range, not spot range (a melee unit with a real gun, Reaver, shoots from well
	// outside its spot), and in sight as firing spots must be (else it holds at a cliff foot, within range)
	const AIFloat3& pos = unit->GetPos(frame);
	float aimLift, targetLift;
	return !IsInFireRange(unit, pos)
		|| (GetUnitSightLifts(unit, target, aimLift, targetLift) && !IsFireLineClear(pos, unit, target, aimLift, targetLift));
}

float IFighterTask::GetUnsafeSpotShare(int frame) const
{
	float all = 0.f;
	float unsafe = 0.f;
	for (const SUnitStrength& s : GetUnitStrengths()) {
		if (!IsSpotOrdered(s.unit, frame)) {
			continue;  // as IsAllHolding counts them
		}
		all += s.power;
		auto it = fireSpots.find(s.unit);
		const bool isUnsafe = (it != fireSpots.end())
				? (it->second.isRisky && (s.unit->GetTarget() == target))  // a RISKY spot, or held on one
				: IsHoldingOff(s.unit, frame);
		if (isUnsafe) {
			unsafe += s.power;
		}
	}
	return (all > 0.f) ? unsafe / all : 0.f;
}

bool IFighterTask::GetUnitSightLifts(CCircuitUnit* unit, const CEnemyInfo* enemy, float& outAimLift,
		float& outTargetLift) const
{
	CCircuitDef* cdef = unit->GetCircuitDef();
	if (cdef->IsHighTrajectory() || !GetSightLifts(enemy, outAimLift, outTargetLift)) {
		return false;
	}
	if (IsFineLof()) {  // else the leader's, as target routes judge it
		outAimLift = std::max(manager->GetCircuit()->GetMilitaryManager()->GetAttackCells().aimHeight, cdef->GetHeight() * 0.5f);
	}
	return true;
}

bool IFighterTask::IsFineLof() const
{
	return manager->GetCircuit()->GetMilitaryManager()->GetFightStall().isFineLof;
}

bool IFighterTask::IsFireLineClear(const AIFloat3& pos, CCircuitDef* cdef, const CEnemyInfo* enemy, const AIFloat3& tPos,
		float aimLift, float targetLift) const
{
	CTerrainManager* terrainMgr = manager->GetCircuit()->GetTerrainManager();
	if (!IsFineLof()) {
		return terrainMgr->IsLineClear(pos, tPos, aimLift, targetLift, true);
	}
	CCircuitDef* edef = enemy->GetCircuitDef();
	const float footprint = (edef != nullptr)
			? utils::clamp(edef->GetRadius() * LOF_STOP_SHORT, (float)SQUARE_SIZE, SQUARE_SIZE * 6.f) : SQUARE_SIZE * 2.f;
	const float v = cdef->GetLandShellSpeed();
	if (v <= 0.f) {
		const float splash = std::min(cdef->GetFireAoe() * LOF_STOP_SPLASH, LOF_STOP_SPLASH_MAX);
		return terrainMgr->IsLineClearFine(pos, tPos, aimLift, targetLift, std::max(footprint, splash));
	}
	// A Cannon: the low arc from its aim to the target's lift, bowed up drop x d^2 at the ends' t(1 - t); out of reach:
	// straight. No splash allowance, but the engine leaves the last 1/16 out
	const float d = pos.distance2D(tPos);
	const float h = (std::max(terrainMgr->GetHeightAt(tPos.x, tPos.z), 0.f) + targetLift)
			- (std::max(terrainMgr->GetHeightAt(pos.x, pos.z), 0.f) + aimLift);
	const float g = cdef->GetLandShellGravity();
	float tanA;
	const float arc = ballistics::ArcTan(d, h, v, g, false, tanA) ? g * (1.f + tanA * tanA) / (2.f * v * v) * d * d : 0.f;
	return terrainMgr->IsLineClearFine(pos, tPos, aimLift, targetLift, std::max(footprint, d * ballistics::ARC_END_SHARE),
			arc);
}

bool IFighterTask::IsFireLineClear(const AIFloat3& pos, CCircuitUnit* unit, const CEnemyInfo* enemy, float aimLift,
		float targetLift) const
{
	return IsFireLineClear(pos, unit->GetCircuitDef(), enemy, enemy->GetFightPos(), aimLift, targetLift);
}

float IFighterTask::GetFireRangeFrom(CCircuitUnit* unit, const CEnemyInfo* enemy, float range, float y) const
{
	if (!IsFineLof()) {
		return range;
	}
	CCircuitDef* cdef = unit->GetCircuitDef();
	return cdef->GetRangeAt(range, enemy->GetFightPos().y - y + GetRangeLift(cdef, enemy));
}

bool IFighterTask::IsCliffReach() const
{
	return manager->GetCircuit()->GetMilitaryManager()->GetFightStall().isCliffReach;
}

float IFighterTask::GetRangeLift(CCircuitDef* cdef, const CEnemyInfo* enemy) const
{
	CCircuitDef* edef = enemy->GetCircuitDef();
	// An unknown blip: ground to ground (half our height alone would lengthen the range)
	return (IsCliffReach() && (edef != nullptr)) ? (edef->GetHeight() - cdef->GetHeight()) * 0.5f : 0.f;
}

float IFighterTask::GetCliffCap(float range, float rangeAt, float share) const
{
	if (!IsCliffReach()) {
		return rangeAt;
	}
	const float margin = manager->GetCircuit()->GetMilitaryManager()->GetFightStall().cliffMargin;
	return std::max(rangeAt - share * std::min(margin, range - rangeAt), rangeAt * CLIFF_CAP_MIN);
}

float IFighterTask::GetSpotRadius(float radius, float range, float rangeAt) const
{
	return std::min(radius * rangeAt / range, GetCliffCap(range, rangeAt, 1.f));
}

AIFloat3 IFighterTask::GetRingPoint(const AIFloat3& tPos, float angle, float radius, CCircuitDef* cdef,
		float range, float lift) const
{
	auto pointAt = [&](float r) {
		AIFloat3 p(tPos.x + r * cosf(angle), tPos.y, tPos.z + r * sinf(angle));
		CTerrainManager::CorrectPosition(p);
		return p;
	};
	const AIFloat3 p = pointAt(radius);
	if ((range <= 0.f) || !IsFineLof()) {
		return p;
	}
	// None left (cylinder targeting): coming in doesn't help, the point stays
	const float rangeAt = cdef->GetRangeAt(range, tPos.y - p.y + lift);
	return ((rangeAt < range) && (rangeAt >= SQUARE_SIZE * 4)) ? pointAt(GetSpotRadius(radius, range, rangeAt)) : p;
}

bool IFighterTask::IsPlannedCellFor(CCircuitUnit* unit, const CEnemyInfo* enemy, const AIFloat3& cell) const
{
	CCircuitDef* cdef = unit->GetCircuitDef();
	float aimLift, targetLift;
	if (cdef->IsRoleArty() || cdef->IsRoleAH() || !GetUnitSightLifts(unit, enemy, aimLift, targetLift)) {
		return false;
	}
	// cliff_reach: sized from the leader's range, so only for a unit in range anywhere within its band
	return !IsCliffReach()
		|| (cell.distance2D(enemy->GetFightPos()) + PLANNED_CELL_BAND <= GetFireRangeFrom(unit, enemy, cell.y));
}

bool IFighterTask::IsSpotOrdered(CCircuitUnit* unit, int frame) const
{
	return (GetSpotRange(unit) >= SQUARE_SIZE * 4) && (unit->Blocker() == nullptr) && !IsOutOfReach(unit, frame)
		&& !IsEscortUnit(unit);
}

bool IFighterTask::IsInFireRange(CCircuitUnit* unit, const AIFloat3& pos) const
{
	return pos.SqDistance2D(target->GetFightPos()) <= SQUARE(GetFireRangeFrom(unit, target, pos.y));
}

bool IFighterTask::IsStallChecked() const
{
	return manager->GetCircuit()->GetMilitaryManager()->GetFightStall().isOn
		&& ((fightType == FightType::ATTACK) || (fightType == FightType::RAID) || (fightType == FightType::RAID_DEFEND)
			|| (fightType == FightType::AH) || (fightType == FightType::CLUSTER) || (fightType == FightType::GUNSHIP));
}

void IFighterTask::UpdateStalls(int frame)
{
	isGroupStalled = false;
	if (!IsStallChecked() || (target == nullptr)) {
		stalls.clear();
		spotBans.clear();
		return;
	}
	CCircuitAI* circuit = manager->GetCircuit();
	const CMilitaryManager::SFightStall& cfg = circuit->GetMilitaryManager()->GetFightStall();
	spotBans.erase(std::remove_if(spotBans.begin(), spotBans.end(), [frame](const SSpotBan& b) { return frame >= b.until; }),
			spotBans.end());
	const AIFloat3& tPos = target->GetFightPos();
	float countedPower = 0.f;
	float stalledPower = 0.f;
	struct SStalled {
		CCircuitUnit* unit;
		SStall* stall;
		int wait;
		bool isOutOfRange = false;  // cliff_reach: re-spotted, not counted
	};
	static std::vector<SStalled> stalled;  // NOTE: micro-opt
	stalled.clear();
	for (const SUnitStrength& s : GetUnitStrengths()) {
		CCircuitUnit* unit = s.unit;
		const AIFloat3& pos = unit->GetPos(frame);
		SStall& st = stalls.try_emplace(unit, SStall{pos, frame}).first->second;
		if (pos.SqDistance2D(st.stillPos) > SQUARE(STALL_STILL)) {
			st.stillPos = pos;
			st.stillSince = frame;
			st.banFrame = -1;
		}
		// Counted: on the target with a spot (as IsAllHolding counts), in range of it from here; beyond the weapon its
		// reload is read from only once it hit the target
		CCircuitDef* cdef = unit->GetCircuitDef();
		if (!unit->HasWeapon() || (unit->GetTarget() != target) || !IsSpotOrdered(unit, frame) || IsScooting(unit)) {
			continue;
		}
		if (!IsInFireRange(unit, pos)) {
			// cliff_reach: parked out of range short of a spot that is in range (not a hold where it stands, nor a kite
			// step out): re-spotted as a stalled unit is, but not counted for the group
			auto fit = fireSpots.find(unit);
			if (cfg.isCliffReach && (fit != fireSpots.end()) && (frame >= st.stillSince + cfg.stallFrames)
				&& IsInFireRange(unit, fit->second.pos))
			{
				stalled.push_back({unit, &st, cfg.stallFrames, true});
			}
			continue;
		}
		if ((pos.SqDistance2D(tPos) > SQUARE(cdef->GetReloadWeaponRange())) && (st.hitFrame < 0)) {
			continue;
		}
		// Still since it stopped, its weapon last reloading or its last hit. Under fire: sooner. Several weapons: the
		// one its reload is read from may not be the one that fires, so at least 1.5 reloads of the slowest
		const int since = std::max(std::max(st.stillSince, unit->GetReloadFrame(frame)), st.hitFrame);
		int wait = (st.damagedFrame >= st.stillSince) ? cfg.stallHitFrames : cfg.stallFrames;
		if (cdef->GetSoleFireWeapon() == nullptr) {
			wait = std::max(wait, cdef->GetLongestReload() * 3 / 2);
		}
		const bool isStalled = (frame >= since + wait);
		// Disabled: it can't fire (paralysed, disarmed, a shield-drain unit out of charge); read only for a stalled one
		if (isStalled && (unit->IsDisarmed(frame) || unit->GetUnit()->IsParalyzed()
			|| ((cdef->GetShieldDrain() > 0.f) && unit->HasShield() && !unit->IsShieldCharged(STALL_SHIELD_MIN))))
		{
			continue;
		}
		countedPower += s.power;
		if (isStalled) {
			stalledPower += s.power;
			stalled.push_back({unit, &st, wait});
		}
	}
	// The group: stalled power at stall_share, and no unit hit the target lately (one that does shows the side works)
	isGroupStalled = (countedPower > 0.f) && (stalledPower >= cfg.stallShare * countedPower)
			&& (frame >= groupHitFrame + cfg.stallFrames);
	const bool isLog = circuit->IsDebugLog();
	CCircuitDef* edef = target->GetCircuitDef();
	const char* name = (isLog && (edef != nullptr)) ? edef->GetDef()->GetName() : "blip";
	if (isGroupStalled) {
		if (isLog) {
			circuit->DLOG("STALL group #%i (%s) on %s: %i stalled units, %.0f%% of the counted power",
					(*units.begin())->GetId(), (fightType == FightType::ATTACK) ? "attack" : (fightType == FightType::GUNSHIP) ? "gunship"
						: (fightType == FightType::AH)
						? "anti-heavy" : "raid", name, static_cast<int>(stalled.size()), 100.f * stalledPower / countedPower);
		}
		return;  // the task responds for all of them
	}
	// Each stalled unit: its spot (or where it stands) is out for it a while, and it is re-spotted in this pass; again
	// every wait while it stays stalled (a neighbouring spot may be within STALL_STILL)
	for (const SStalled& u : stalled) {
		SStall& st = *u.stall;
		if ((st.banFrame >= 0) && (frame < st.banFrame + u.wait)) {
			continue;
		}
		st.banFrame = frame;
		const AIFloat3& pos = u.unit->GetPos(frame);
		auto fit = fireSpots.find(u.unit);
		const AIFloat3& spot = (fit != fireSpots.end()) ? fit->second.pos : pos;
		spotBans.push_back({u.unit, spot, frame + cfg.spotBanFrames});
		if (spot.SqDistance2D(pos) > SQUARE(STALL_SPOT_BAN)) {
			spotBans.push_back({u.unit, pos, frame + cfg.spotBanFrames});
		}
		fireSpots.erase(u.unit);
		u.unit->ClearTarget();
		if (isLog) {
			circuit->DLOG("STALL unit %s #%i on %s: still %.1fs, last hit %.1fs ago (-1: none), re-spotted%s",
					u.unit->GetCircuitDef()->GetDef()->GetName(), u.unit->GetId(), name,
					float(frame - st.stillSince) / FRAMES_PER_SEC,
					(st.hitFrame >= 0) ? float(frame - st.hitFrame) / FRAMES_PER_SEC : -1.f,
					u.isOutOfRange ? " (out of range at its spot)" : "");
		}
	}
}

void IFighterTask::ResetStalls(int frame)
{
	isGroupStalled = false;
	for (auto& kv : stalls) {
		kv.second.stillSince = frame;
		kv.second.banFrame = -1;
	}
}

bool IFighterTask::IsSpotBanned(CCircuitUnit* unit, const AIFloat3& p, int frame) const
{
	return std::any_of(spotBans.begin(), spotBans.end(), [&](const SSpotBan& b) {
		return (b.unit == unit) && (frame < b.until) && (b.pos.SqDistance2D(p) < SQUARE(STALL_SPOT_BAN));
	});
}

int IFighterTask::CountStall(ICoreUnit::Id id, int frame, int baseFrames, int maxShift)
{
	for (auto it = stallCounts.begin(); it != stallCounts.end();) {
		it = (frame >= it->second.frame + STALL_COUNT_RESET) ? stallCounts.erase(it) : std::next(it);
	}
	SStallCount& sc = stallCounts.try_emplace(id, SStallCount{0, frame, frame}).first->second;
	++sc.count;
	sc.frame = frame;
	const int skip = arty::FailSkipFrames(sc.count, baseFrames, maxShift);
	sc.until = frame + skip;
	return skip;
}

void IFighterTask::OnEnemyHit(CCircuitUnit* unit, const CEnemyInfo* enemy, int frame)
{
	if ((enemy != target) || !IsStallChecked()) {
		return;
	}
	groupHitFrame = frame;
	auto it = stalls.find(unit);
	if (it != stalls.end()) {
		it->second.hitFrame = frame;
	}
}

const std::vector<IFighterTask::SUnitStrength>& IFighterTask::GetUnitStrengths() const
{
	// Still valid: read this frame, for the same units
	const int frame = manager->GetCircuit()->GetLastFrame();
	bool isValid = (strengthFrame == frame) && (unitStrengths.size() == units.size());
	auto it = units.begin();
	for (size_t i = 0; isValid && (i < unitStrengths.size()); ++i, ++it) {
		isValid = (unitStrengths[i].unit == *it);
	}
	if (!isValid) {
		strengthFrame = frame;
		strengthSum = 0.f;
		unitStrengths.clear();
		const std::vector<float> shieldShares = GetShieldShares(frame);
		size_t i = 0;
		for (CCircuitUnit* unit : units) {
			CCircuitDef* cdef = unit->GetCircuitDef();
			// Def power has the unit's own full shield; with shields in the group, its share of theirs instead
			const float basePower = shieldShares.empty() ? cdef->GetPower()
					: cdef->GetPwrDamage() * sqrtf(std::max(cdef->GetHealth() + shieldShares[i] * SHIELD_MOD, 0.f));
			const float power = basePower * sqrtf(std::max(unit->GetHealthPercent(), 0.f)) * GetUnitPowerMod(unit);
			unitStrengths.push_back({unit, power});
			strengthSum += power;
			++i;
		}
	}
	return unitStrengths;
}

std::vector<float> IFighterTask::GetShieldShares(int frame) const
{
	// Each group shield's full charge shared by the group's armed units inside it, as CThreatMap::AddShields shares
	// an enemy shield: an area shield (Aspis, unarmed) counts for the units it covers, and once. Full, not current:
	// Felon spends its shield to fire, and a strength that dips with every shot would flip the escape; shields
	// at or below their retreat_shield retreat when hit (OnUnitDamaged). Empty: no shields in the group
	std::vector<float> shares;
	if (shields.empty()) {
		return shares;
	}
	shares.resize(units.size(), 0.f);
	std::vector<size_t> inside;
	for (CCircuitUnit* shield : shields) {
		const AIFloat3& sPos = shield->GetPos(frame);
		const float sqRadius = SQUARE(shield->GetCircuitDef()->GetShieldRadius());
		inside.clear();
		size_t i = 0;
		for (CCircuitUnit* unit : units) {
			if (unit->GetCircuitDef()->IsAttacker() && (unit->GetPos(frame).SqDistance2D(sPos) <= sqRadius)) {
				inside.push_back(i);
			}
			++i;
		}
		for (size_t j : inside) {
			shares[j] += shield->GetCircuitDef()->GetMaxShield() / inside.size();
		}
	}
	return shares;
}

float IFighterTask::GetStrengthSum() const
{
	GetUnitStrengths();
	return strengthSum;
}

float IFighterTask::GetCountPowerMod(size_t count) const
{
	return manager->GetCircuit()->GetThreatMap()->GetCountMod(count);
}

bool IFighterTask::IsSquadThreat(CCircuitUnit* unit)
{
	IUnitTask* task = unit->GetTask();
	return (task != nullptr) && (task->GetType() == IUnitTask::Type::FIGHTER)
			&& static_cast<IFighterTask*>(task)->IsSquadThreat();
}

bool IFighterTask::IsOnFightTask(const CCircuitUnit* unit, FightType type)
{
	const IUnitTask* task = unit->GetTask();
	return (task != nullptr) && (task->GetType() == IUnitTask::Type::FIGHTER)
		&& (static_cast<const IFighterTask*>(task)->GetFightType() == type);
}

bool IFighterTask::IsCloakRoute(CCircuitUnit* unit) const
{
	// As CPathFinder::FillMapData: cloak doesn't work under water (sonar), there it routes on the usual layer
	return ((unit->GetPos(manager->GetCircuit()->GetLastFrame()).y >= 0.f) || unit->GetCircuitDef()->IsSonarStealth())
		&& unit->GetUnit()->IsCloaked();
}

bool IFighterTask::IsCloakRouteUnit(CCircuitUnit* unit)
{
	IUnitTask* task = unit->GetTask();
	if ((task != nullptr) && (task->GetType() == IUnitTask::Type::FIGHTER)) {
		return static_cast<IFighterTask*>(task)->IsCloakRoute(unit);
	}
	return unit->GetUnit()->IsCloaked();  // no fighter task: CPathFinder checks water first
}

float IFighterTask::GetTaskThreatAt(CCircuitUnit* unit, const AIFloat3& pos) const
{
	const float ignored = GetIgnoredThreatAt(unit, pos);
	if (ignored > 0.f) {
		return GetTaskThreatExcl(unit, pos, ignored);
	}
	CThreatMap* threatMap = manager->GetCircuit()->GetThreatMap();
	return IsSquadThreat() ? threatMap->GetSquadThreatAt(unit, pos) : threatMap->GetThreatAt(unit, pos);
}

float IFighterTask::GetIgnoredThreatAt(CCircuitUnit* unit, const AIFloat3& pos, bool isTargetPick) const
{
	const CRaidDefence* raidDefence = manager->GetCircuit()->GetMilitaryManager()->GetRaidDefence();
	const bool isTaken = isTargetPick && (target != nullptr) && raidDefence->IsFreeEnemy(target->GetId());
	return raidDefence->GetRiotFreeThreatAt(unit, pos) + (isTaken ? 0.f : GetOwnThreatAt(unit, pos));
}

bool IFighterTask::IsMeleeUnit(CCircuitUnit* unit) const
{
	return unit->GetCircuitDef()->IsAttrMelee()
		|| manager->GetCircuit()->GetMilitaryManager()->GetRaidDefence()->IsMeleeRiot(unit);
}

float IFighterTask::GetFreeThreatAt(CCircuitUnit* unit, const AIFloat3& pos) const
{
	return manager->GetCircuit()->GetMilitaryManager()->GetRaidDefence()->GetFreeThreatAt(unit, pos);
}

float IFighterTask::GetTaskThreatExcl(CCircuitUnit* unit, const AIFloat3& pos, float exclThreat) const
{
	CThreatMap* threatMap = manager->GetCircuit()->GetThreatMap();
	return IsSquadThreat() ? threatMap->GetSquadThreatExcl(unit, pos, exclThreat)
			: std::max(0.f, threatMap->GetThreatAt(unit, pos) - exclThreat);
}

int IFighterTask::GetMoveState(CCircuitUnit* unit) const
{
	return unit->GetCircuitDef()->GetDefaultMoveState();
}

bool IFighterTask::IsUnitInDanger(CCircuitUnit* unit, int frame, float share) const
{
	const float safeThreat = GetEscapeSafeThreat();
	// Cloaked asked last: an engine call
	return (safeThreat > 0.f) && IsDangerAt(unit, unit->GetPos(frame), safeThreat * share)
		&& !unit->GetUnit()->IsCloaked();
}

bool IFighterTask::IsDangerAt(CCircuitUnit* unit, const AIFloat3& p, float strength) const
{
	const float threat = GetTaskThreatAt(unit, p);
	return (threat > 0.f) && (threat >= GetAllowedThreatFor(p, strength, threat));
}

bool IFighterTask::IsFleeDangerAt(CCircuitUnit* unit, const AIFloat3& p, float strength, float arriveSec) const
{
	if (!isFleeExclOn || (fleeState == nullptr) || !fleeState->IsHolding()) {
		return IsDangerAt(unit, p, strength);
	}
	const CFleeReach* fleeReach = manager->GetCircuit()->GetMilitaryManager()->GetFleeReach();
	// Not the target's twice: GetIgnoredThreatAt leaves it out where it can't reach (quota.fire_band)
	const ICoreUnit::Id skipId = (GetOwnThreatAt(unit, p) > 0.f) ? target->GetId() : -1;
	const float excl = (arriveSec < 0.f) ? fleeReach->GetExclThreatAt(*fleeState, unit, p, false, skipId)
			: fleeReach->GetExclThreatAtSpot(*fleeState, unit, p, p, arriveSec + fleeState->tau, false, skipId);
	if (excl <= 0.f) {
		return IsDangerAt(unit, p, strength);
	}
	const float threat = GetTaskThreatExcl(unit, p, GetIgnoredThreatAt(unit, p) + excl);
	return (threat > 0.f) && (threat >= GetAllowedThreatFor(p, strength, threat));
}

CFleeReach* IFighterTask::GetActiveFleeReach() const
{
	CFleeReach* fleeReach = manager->GetCircuit()->GetMilitaryManager()->GetFleeReach();
	return ((fleeReach != nullptr) && fleeReach->IsActive(behaviourType)) ? fleeReach : nullptr;
}

bool IFighterTask::IsFleePathAhead() const
{
	const CFleeReach* fleeReach = GetActiveFleeReach();
	return (fleeReach != nullptr) && fleeReach->IsOn() && fleeReach->GetConfig().isPathAhead;
}

SFleeState& IFighterTask::UseFleeState()
{
	if (fleeState == nullptr) {
		fleeState = std::make_unique<SFleeState>();
	}
	return *fleeState;
}

#ifdef DEBUG_VIS
void IFighterTask::Log()
{
	IUnitTask::Log();

	CCircuitAI* circuit = manager->GetCircuit();
	circuit->GetDrawer()->AddPoint(position, "position");
	circuit->LOG("fightType: %i | attackPower: %f | powerMod: %f", fightType, attackPower, powerMod);
	if (target != nullptr) {
		circuit->GetDrawer()->AddPoint(target->GetPos(), "target");
	}
}
#endif

float IFighterTask::GetCoverPower(CAllyUnit* ally)
{
	// Power scaled by sqrt(health %), as squad strength is; nanoframes don't count.
	// The caller filters which units count (armed, not aircraft, not its own role)
	springai::Unit* u = ally->GetUnit();
	if (u->IsBeingBuilt()) {
		return 0.f;
	}
	const float maxHealth = u->GetMaxHealth();
	const float healthPerc = (maxHealth > 0.f) ? u->GetHealth() / maxHealth : 0.f;
	return ally->GetCircuitDef()->GetPower() * sqrtf(std::max(healthPerc, 0.f));  // ally strength: pwr_mod, not thr_mod
}

bool IFighterTask::IsStaticDefence(CCircuitDef* cdef)
{
	return (cdef->GetThreatRange(CCircuitDef::ThreatType::LAND) > 0)
			|| (cdef->GetThreatRange(CCircuitDef::ThreatType::WATER) > 0);
}

bool IFighterTask::IsGroundDanger(CEnemyInfo* enemy, bool isGunship, float& outRange)
{
	outRange = 0.f;
	if (enemy->IsHidden() || !enemy->IsInRadarOrLOS()
		|| enemy->IsBeingBuilt() || enemy->IsParalyzed() || enemy->IsDisarmed())
	{
		return false;
	}
	CCircuitDef* edef = enemy->GetCircuitDef();
	if (edef == nullptr) {
		return enemy->GetVel().SqLength2D() >= 0.01f;
	}
	return IsGroundDangerDef(edef, isGunship, outRange);
}

float IFighterTask::GetFleeThreatOf(const CEnemyInfo* enemy)
{
	const CCircuitDef* edef = enemy->GetCircuitDef();
	return enemy->GetThreat() * ((edef != nullptr) ? edef->GetFleeThreatScale() : 1.f);
}

bool IFighterTask::IsGroundDangerDef(CCircuitDef* edef, bool isGunship, float& outRange)
{
	outRange = 0.f;
	// Anti-air only: has an air weapon and no ground or water one. Not "no ground/water weapon": mobile bombs
	// (imp, snitch, skuttle) have no weapon at all, only a death explosion, and must still count
	if (!edef->IsMobile() || !edef->IsAttacker() || (isGunship ? edef->IsPlane() : edef->IsAbleToFly())
		|| IsAntiAirOnly(edef))
	{
		return false;  // static, unarmed, flying or anti-air only
	}
	outRange = edef->GetGroundRange();
	return true;
}

const springai::AIFloat3* IFighterTask::PickFleeSpot(const springai::AIFloat3& pos, const springai::AIFloat3& dangerPos,
		const F3Vec& spots)
{
	const float sqDangerDist = pos.SqDistance2D(dangerPos);
	const springai::AIFloat3* nearestAway = nullptr;
	const springai::AIFloat3* furthest = nullptr;
	float minSqDist = std::numeric_limits<float>::max();
	float maxSqDangerDist = -1.f;
	for (const springai::AIFloat3& spot : spots) {
		const float sqSpotDanger = spot.SqDistance2D(dangerPos);
		if (sqSpotDanger > maxSqDangerDist) {
			maxSqDangerDist = sqSpotDanger;
			furthest = &spot;
		}
		const float sqDist = pos.SqDistance2D(spot);
		if ((sqSpotDanger > sqDangerDist) && (sqDist < minSqDist)) {
			minSqDist = sqDist;
			nearestAway = &spot;
		}
	}
	return (nearestAway != nullptr) ? nearestAway : furthest;
}

AIFloat3 IFighterTask::PreferFirstEscape(CCircuitUnit* unit, const AIFloat3& dangerPos, const AIFloat3& goal,
		const F3Vec& friends, const AIFloat3& run) const
{
	constexpr float KEEP_SEC = 2.f;
	constexpr float SAME_DIST = 384.f;  // a route ends this near its goal, and the group there walks on meanwhile
	CCircuitAI* circuit = manager->GetCircuit();
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	const CArrivalMap* map = militaryMgr->GetStrategy()->GetRunnerMap(this);
	if ((map == nullptr) || !map->GetConfig().isRearEscape) {
		return goal;
	}
	auto isRun = [&run](const AIFloat3& p) { return utils::is_valid(run) && (p.SqDistance2D(run) < SQUARE(SAME_DIST)); };
	// Back from another run only once it is that much ahead there
	const float slack = isRun(goal) ? KEEP_SEC : (utils::is_valid(run) ? -KEEP_SEC : 0.f);
	AIFloat3 best = goal;
	if (map->GetSide(this, goal, slack) != CArrivalMap::Side::OURS) {
		const AIFloat3& pos = unit->GetPos(circuit->GetLastFrame());
		const float sqDangerDist = pos.SqDistance2D(dangerPos);
		float minSqDist = pos.SqDistance2D(circuit->GetSetupManager()->GetBasePos());
		for (const AIFloat3& p : friends) {
			const float sqDist = pos.SqDistance2D(p);
			if ((sqDist < minSqDist) && (p.SqDistance2D(dangerPos) > sqDangerDist)
				&& (map->GetSide(this, p, isRun(p) ? KEEP_SEC : 0.f) == CArrivalMap::Side::OURS))
			{
				minSqDist = sqDist;
				best = p;
			}
		}
	}
	militaryMgr->NoteRearEscape((fightType == FightType::AH) || militaryMgr->IsAhArty(unit->GetCircuitDef()), best != goal);
	return best;
}

bool IFighterTask::IsFighting() const
{
	// Engaged and some unit has the target within its own weapon range. ENGAGE alone starts at highestRange,
	// which includes LOS radius: far too wide to keep groups from merging.
	if ((State::ENGAGE != state) || (target == nullptr)) {
		return false;
	}
	const int frame = manager->GetCircuit()->GetLastFrame();
	const AIFloat3& tPos = target->GetPos();
	for (CCircuitUnit* unit : units) {
		if (unit->GetPos(frame).SqDistance2D(tPos) < SQUARE(unit->GetFireRange())) {
			return true;
		}
	}
	return false;
}

} // namespace circuit
