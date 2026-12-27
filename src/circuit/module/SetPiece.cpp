/*
 * SetPiece.cpp
 *
 *  Created on: Nov 28, 2026
 *      Author: Claude
 */

#include "module/SetPiece.h"
#include "module/AttackBalance.h"
#include "module/Strategy.h"
#include "module/BuilderManager.h"
#include "module/MilitaryManager.h"
#include "module/RaidDefence.h"
#include "module/TurretPicker.h"
#include "map/ThreatMap.h"
#include "setup/SetupManager.h"
#include "task/fighter/ArtilleryTask.h"
#include "task/fighter/AttackTask.h"
#include "task/fighter/DefendTask.h"
#include "task/fighter/RaidTask.h"
#include "task/fighter/ScoutTask.h"
#include "task/fighter/SquadTask.h"
#include "terrain/ChokeMap.h"
#include "terrain/TerrainManager.h"
#include "unit/CircuitUnit.h"
#include "unit/enemy/EnemyManager.h"
#include "unit/enemy/EnemyUnit.h"
#include "CircuitAI.h"
#include "util/Utils.h"

#include "AIColor.h"
#include "Drawer.h"
#include "Game.h"
#include "Log.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numeric>
#include <string>

namespace circuit {

using namespace springai;

static constexpr int SEEN_FRAMES = FRAMES_PER_SEC * 10;  // a mobile counts seen this recently; members drop out after
static constexpr size_t MAX_BLOBS = 8;
static constexpr float MERGE_DIST = 800.f;  // blobs with seeds this close are one target
static constexpr float JOIN_DIST = 800.f;  // T counts the armed enemies this near the centre, afresh each second
static constexpr int ABANDON_GRACE = FRAMES_PER_SEC * 3;  // P under abandon_ratio x T this long abandons; none of the
                                                          // target's own units in the count this long ends it
static constexpr float SHARE = 0.5f;  // the same target as a cooldown (or a tracked raid) from this share on; half of
                                      // T; this share of the start's threat killed clears it
static constexpr float BACK_CLEAR = 250.f;  // a step back's point: its front this far past every member's range (an
                                            // idle enemy on manoeuvre chases to its range + 200)
static constexpr float LEAD_GAIN = 2.f;  // a point off the straight line: this many seconds more ahead of a matching enemy
static constexpr float TURRET_MARGIN = 200.f;  // points out of the outside turrets' range + this ...
static constexpr float TURRET_REACH = 2000.f;  // ... those within this past the target's reach
static constexpr int CHAT_LEN = 127;  // the engine cuts a chat message there (ChatMessage's MAX_MSG_SIZE)
static constexpr float GROUP_PER_UNIT = 40.f;  // a gathered group's radius: this x the root of its size
static constexpr float AT_POINT_DIST = 200.f;  // a group this near its point is at it (a big one: 1.5x its radius) ...
static constexpr float AT_POINT_RADIUS_MOD = 1.5f;  // ... and stays at it till twice that away (jostled off it, it is)
static constexpr float PARKED_DIST = 200.f;  // a target that moves less than this ...
static constexpr int PARKED_FRAMES = FRAMES_PER_SEC * 5;  // ... in this long is parked
static constexpr float LEFT_DIST = 1500.f;  // it ends once this far from its start (one on our ground: and off it)
static constexpr float MIN_RADIUS = 800.f;  // R from the target's edge: at least this ...
static constexpr float RADIUS_MARGIN = 250.f;  // ... and its range + this; a present group keeps R + this
static constexpr int ARRIVE_SLACK = FRAMES_PER_SEC;  // the planned arrival: after the longest walk + this
static constexpr int RAID_LAG = FRAMES_PER_SEC * 2;  // ground raid groups (raiders, scouts) this long after the rest
static constexpr int GUNSHIP_LAG = FRAMES_PER_SEC * 3;  // gunships arrive this long after the ground wave
static constexpr int GATE_FRAMES = FRAMES_PER_SEC * 3;  // the gate: a group's front this far from contact waits there ...
static constexpr int GATE_NEAR = FRAMES_PER_SEC * 4;  // ... till every timed group's front is within this (the go) ...
static constexpr int GATE_OFF = FRAMES_PER_SEC * 5;  // ... on its way again once the target moved off it to this ...
static constexpr int GATE_WAIT = FRAMES_PER_SEC * 5;  // ... or the go this long past the plan (the late ones walk on)
static constexpr int FOLLOW_WAIT = FRAMES_PER_SEC * 15;  // a group held behind the ones ahead (UpdateFollow) goes by its
                                                         // clock this long past its plan (a group's share of slip + 5 s)
static constexpr int LATE_FRAMES = FRAMES_PER_SEC * 5;  // an arrival this late is logged as late
static constexpr int MAX_STEPS = 2;  // step backs per group (early contacts); at the next one it is caught
static constexpr int STEP_PAUSE = FRAMES_PER_SEC * 2;  // a group stepping back waits at least this at its new point
static constexpr int STEP_GRACE = FRAMES_PER_SEC * 10;  // its contacts on the way back don't count, up to this long ...
static constexpr int STEP_ESCAPE = FRAMES_PER_SEC * 3;  // ... but one still on it this long in: it can't get away
static constexpr float RUSH_SHARE = 0.25f;  // a caught group with this share of P rushes the wave; a smaller one leaves
static constexpr int SLIP_FRAMES = FRAMES_PER_SEC * 3;  // the slip margin: a timed group this far behind the plan (or
static constexpr float SLIP_SHARE = 0.15f;  // ahead of it: early) or this share of its walk, the longer, ...
static constexpr int MAX_SLIP = FRAMES_PER_SEC * 30;  // ... moves the wave's plan by its delay, up to this in all ...
static constexpr int MAX_GROUP_SLIP = FRAMES_PER_SEC * 10;  // ... and this for any one group
static constexpr int STUCK_FRAMES = FRAMES_PER_SEC * 5;  // past its share by this more: it is let go (if the rest pass)
static constexpr int HOLD_MIN_FRAMES = FRAMES_PER_SEC * 8;  // the ring: a waiting group holds this far (its walk) from
                                                            // contact at least, against a target on the move ...
static constexpr int SHIFT_FRAMES = FRAMES_PER_SEC * 3;  // ... and moves its point (or stops on its way) once per this
static constexpr float CONTACT_SLACK = 100.f;  // contact: a member's range + this off a group's front
static constexpr float CORE_SHARE = 0.75f;  // the core: the shortest-ranged members holding this threat share ...
static constexpr float CORE_KEEP_SHARE = 0.6f;  // ... in a run, its last range while they hold this share at least
static constexpr float PICK_REACH = 200.f;  // the outside enemies around a group: within its range + this
static constexpr float APPROACH_DIST = 16.f;  // a released group this much nearer than a second ago approaches
static constexpr int ROUTE_FRAMES = FRAMES_PER_SEC * 5;  // a target's travel maps are made again this often ...
static constexpr float ROUTE_MOVE = 400.f;  // ... or once its centre moved this far (the slip margin is 3 s of walk)
static constexpr float ROUTE_DIST = 500.f;  // a map made this near a target's centre is its
static constexpr int ROUTE_KEEP = FRAMES_PER_SEC * 10;  // a target's maps unused this long are dropped
static constexpr size_t MAX_ROUTES = 4;  // targets with maps at once (each map is a whole-map cost map)
static constexpr int COOLDOWN_HISTORY = FRAMES_PER_SEC * 300;  // an ended cooldown is kept this long for its streak
static constexpr int MAX_STREAK = 2;  // the cooldown doubles up to 4x ...
static constexpr int MAX_AWAY_STREAK = 3;  // ... an away target's up to 8x

// By EndWhy, and by RevertWhy: the log's name, the chat's text
static const char* const END_NAMES[] = {"log only", "cleared", "lost", "abandon", "stall", "left", "no groups",
		"riot"};
static const char* const REVERT_NAMES[] = {"late", "engaged", "pick", "protect", "lost", "cluster"};
static const char* const REVERT_TEXTS[] = {"late", "caught in a fight", "pulled off by other enemies", "to protect",
		"lost", "pulled into a cluster"};

// The slip margin for a walk: SLIP_FRAMES or SLIP_SHARE of it, the longer (a route estimate errs either way, the
// further on a long walk)
static int GetSlipMargin(int walkFrames)
{
	return std::max(SLIP_FRAMES, static_cast<int>(SLIP_SHARE * walkFrames));
}

// The commander attack a committed task is, while its commander is in it
static CAttackTask* GetCommAttack(ISquadTask* task)
{
	if (task->GetFightType() != IFighterTask::FightType::ATTACK) {
		return nullptr;
	}
	CAttackTask* attack = static_cast<CAttackTask*>(task);
	return (attack->GetComm() != nullptr) ? attack : nullptr;
}

static bool IsCommAttack(const ISquadTask* task)
{
	return (task->GetFightType() == IFighterTask::FightType::ATTACK)
			&& (static_cast<const CAttackTask*>(task)->GetComm() != nullptr);
}

// Its strength x powerMod without its count bonus (CAttackTask::GetJointSafeThreat's measure)
static float GetBase(const ISquadTask* task)
{
	return task->GetSafeThreat() / task->GetCountPowerMod();
}

// A joiner's: a group's (GetBase), a commander's cover, a scout's cover x its scout task's power mod (till committed)
static float GetJoinerBase(const ISquadTask* task, CCircuitUnit* lead, const CScoutTask* scout)
{
	return (task != nullptr) ? GetBase(task)
			: IFighterTask::GetCoverPower(lead) * ((scout != nullptr) ? scout->GetPowerMod() : 1.f);
}

// A rally's host (quota.attack_merge.rally, quota.raid_rally): every compatible group walks to it
static bool IsRallyHost(const CMilitaryManager* militaryMgr, const ISquadTask* task)
{
	return (task == militaryMgr->GetRallyHost()) || (task == militaryMgr->GetRaidRallyHost());
}

// A quota.solo_hunt hunter (the only defend task among the joiners): it joins only a rush (CSetPiece::IsRush)
static bool IsSoloHunter(const ISquadTask* task)
{
	return (task != nullptr) && (task->GetFightType() == IFighterTask::FightType::DEFEND);
}

// Its next decision now, not at its next update
static void ForceUpdate(const IUnitTask* task, int frame)
{
	for (CCircuitUnit* unit : task->GetAssignees()) {
		unit->ForceUpdate(frame);
	}
}

// Its pace: elmos a second
static float GetPace(const ISquadTask* task)
{
	return std::max(task->GetLowestSpeed(), 1.f);
}

// A gathered group's radius around its leader
static float GetGroupRadius(size_t count)
{
	return GROUP_PER_UNIT * sqrtf(float(count));
}

// The group's reach (GetOutside, IsHeldFire): whether an enemy's weapons (air: for a flying group) reach its leader + a
// group radius + CONTACT_SLACK
struct SGroupReach {
	float slack;
	CCircuitDef::RangeType type;
	SGroupReach(const ISquadTask* task, bool isAir)
		: slack(GetGroupRadius(task->GetAssignees().size()) + CONTACT_SLACK)
		, type(isAir ? CCircuitDef::RangeType::AIR : CCircuitDef::RangeType::LAND)
	{}
	bool IsIn(const CCircuitDef* edef, float sqDist) const {
		return (edef != nullptr) && (sqDist < SQUARE(edef->GetMaxRange(type) + slack));
	}
};

// A condition on for ABANDON_GRACE (since: when it came on, -1 while it is off)
static bool IsLasting(bool isOn, int& since, int frame)
{
	if (!isOn) {
		since = -1;
		return false;
	}
	if (since < 0) {
		since = frame;
	}
	return frame - since >= ABANDON_GRACE;
}

// The threat of ours (threatOf: an entry's) among a cooldown's members
template<typename M, typename F>
static float GetSharedThreat(const std::unordered_map<ICoreUnit::Id, float>& threats, const M& ours, F&& threatOf)
{
	float shared = 0.f;
	for (const auto& kv : ours) {
		if (threats.find(kv.first) != threats.end()) {
			shared += threatOf(kv.second);
		}
	}
	return shared;
}

void CSetPiece::SPower::Add(const ISquadTask* task)
{
	Add(GetBase(task), task->GetAssignees().size());
}

float CSetPiece::SPower::Get(const CThreatMap* threatMap) const
{
	return base * threatMap->GetCountMod(count);
}

float CSetPiece::SShape::GetRadius() const
{
	return std::max(MIN_RADIUS, range + RADIUS_MARGIN);
}

float CSetPiece::SShape::GetEdgeDist(const AIFloat3& pos) const
{
	return std::max(pos.distance2D(centre) - spread, 0.f);
}

bool CSetPiece::SShape::IsInZone(const AIFloat3& pos, float margin) const
{
	return GetEdgeDist(pos) <= GetRadius() + margin;
}

static bool IsInDiscs(const std::vector<std::pair<AIFloat3, float>>& discs, const AIFloat3& pos, float slack)
{
	return std::any_of(discs.begin(), discs.end(), [&pos, slack](const auto& d) {
		return pos.SqDistance2D(d.first) < SQUARE(d.second + slack);
	});
}

bool CSetPiece::SShape::IsInOutlierReach(const AIFloat3& pos, float slack) const
{
	return IsInDiscs(outliers, pos, slack);
}

template<typename F>
void CSetPiece::ForEachJoiner(int frame, F&& fn) const
{
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	for (IFighterTask::FightType type : {IFighterTask::FightType::ATTACK, IFighterTask::FightType::GUNSHIP,
		IFighterTask::FightType::RAID, IFighterTask::FightType::AH, IFighterTask::FightType::DEFEND})
	{
		for (IFighterTask* t : militaryMgr->GetTasks(type)) {
			ISquadTask* task = static_cast<ISquadTask*>(t);
			const bool isOk = (type != IFighterTask::FightType::DEFEND) || static_cast<CDefendTask*>(t)->IsSolo();
			if (isOk && !task->IsDead() && (task->GetLeader() != nullptr)) {
				fn(task, task->GetLeader(), static_cast<CScoutTask*>(nullptr));
			}
		}
	}
	for (const auto& kv : circuit->GetBuilderManager()->GetComms()) {  // a commander needs its state to join
		if (kv.first->GetCircuitDef()->IsRoleComm() && !kv.first->IsDead()) {
			fn(static_cast<ISquadTask*>(nullptr), kv.first, static_cast<CScoutTask*>(nullptr));
		}
	}
	if (cfg.isScouts) {  // each a raid group of its own once committed
		for (IFighterTask* t : militaryMgr->GetTasks(IFighterTask::FightType::SCOUT)) {
			CScoutTask* scout = static_cast<CScoutTask*>(t);
			CCircuitUnit* unit = scout->IsDead() ? nullptr : scout->GetSetPieceUnit(frame);
			if (unit != nullptr) {
				fn(static_cast<ISquadTask*>(nullptr), unit, scout);
			}
		}
	}
}

template<typename F>
void CSetPiece::ForEachCandidate(const Members& list, const SShape& s, int frame, F&& fn) const
{
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	bool isDone = false;
	ForEachJoiner(frame, [&](ISquadTask* task, CCircuitUnit* lead, CScoutTask* scout) {
		if (isDone || ((task != nullptr) && (Has(task) || (lateJoins.find(task) != lateJoins.end())))) {
			return;  // in it, or let go from it this run
		}
		const bool isContact = IsInContact(task, GetFrontPos(task, lead, s.centre, frame), list, s);
		// A commander through the commander attack's gates too
		SCandidate c;
		const bool isCandidate = MakeCandidate(task, lead, scout, list, s, frame, c)
				&& ((task != nullptr) || (scout != nullptr) || builderMgr->IsSetPieceFree(lead, IsRush(s)));
		isDone = !fn(isContact, (task != nullptr) && !IsSoloHunter(task), isCandidate ? &c : nullptr);
	});
}

CSetPiece::CSetPiece(CCircuitAI* circuit, const SConfig& cfg)
		: circuit(circuit)
		, cfg(cfg)
		, nextLogFrame(FRAMES_PER_SEC * 60)
{
}

CSetPiece::~CSetPiece()
{
}

void CSetPiece::Update()
{
	const int frame = circuit->GetLastFrame();
	UpdateHeld(frame);
	if (!isRunning) {
		Scan(frame);
	} else {
		UpdateTarget(frame);
		if (isRunning) {
			UpdateGroups(frame);
		}
	}
	if (frame >= nextLogFrame) {
		nextLogFrame = frame + FRAMES_PER_SEC * 60;
		LogMinute();
	}
}

AIFloat3 CSetPiece::GetWait(const IFighterTask* task) const
{
	const SCommit* c = FindCommit(task);
	return ((c != nullptr) && IsWaiting(*c, circuit->GetLastFrame())) ? c->point : AIFloat3(-RgtVector);
}

bool CSetPiece::IsSteppingBack(const IFighterTask* task) const
{
	const SCommit* c = FindCommit(task);
	return (c != nullptr) && IsSteppingBack(*c, circuit->GetLastFrame());
}

bool CSetPiece::IsHeldFire(const IFighterTask* task, const CEnemyInfo* enemy) const
{
	// Waiting (its walk too), only an enemy whose weapons reach it: a member's its front (IsInContact's measure; never
	// an outlier), any other's the group (GetOutside's). Never an unarmed one or a blip: a shot starts the fight early
	const int frame = circuit->GetLastFrame();
	const SCommit* c = FindCommit(task);
	if ((c == nullptr) || c->isAntiHeavy || !IsWaiting(*c, frame)) {
		return false;
	}
	auto mit = members.find(enemy->GetId());
	if (mit != members.end()) {
		const SMember& m = mit->second;
		return (m.threat <= 0.f) || shape.IsOutlier(m)
				|| (c->front.SqDistance2D(enemy->GetPos()) >= SQUARE(m.range + CONTACT_SLACK));
	}
	const float sqDist = c->task->GetLeaderPos(frame).SqDistance2D(enemy->GetPos());
	return (enemy->GetThreat() <= 0.f) || !SGroupReach(c->task, c->isGunship).IsIn(enemy->GetCircuitDef(), sqDist);
}

const CSetPiece::SCommit* CSetPiece::FindCommit(const IFighterTask* task) const
{
	auto it = commits.find(task);
	return (it != commits.end()) ? &it->second : nullptr;
}

bool CSetPiece::IsSteppingBack(const SCommit& c, int frame) const
{
	return (c.stepFrame >= 0) && !c.isAtPoint && (frame - c.stepFrame < STEP_GRACE) && IsWaiting(c, frame);
}

bool CSetPiece::IsTimed(const SCommit& c, int frame) const
{
	return (c.planFrame >= 0) && (c.arriveFrame < 0) && !c.isReinforce && (c.task->GetLeader() != nullptr)
			&& !c.task->IsFleeing(frame);
}

int CSetPiece::GetWaveArrive(const SCommit& c) const
{
	return arriveFrame + (c.isGunship ? airLag : c.isRaid ? raidLag : 0);
}

AIFloat3 CSetPiece::GetGoal(const IFighterTask* task) const
{
	return Has(task) ? shape.centre : AIFloat3(-RgtVector);
}

bool CSetPiece::IsTargetMember(const IFighterTask* task, const CEnemyInfo* enemy) const
{
	const SCommit* c = IsMember(enemy->GetId()) ? FindCommit(task) : nullptr;
	return (c != nullptr) && !IsWaiting(*c, circuit->GetLastFrame());
}

bool CSetPiece::IsHeldAt(const AIFloat3& pos) const
{
	const CChokeMap* chokeMap = circuit->GetChokeMap();
	if (!chokeMap->IsReady()) {
		return false;
	}
	const int region = chokeMap->GetRegionAt(pos);
	return (region >= 0) && (region < static_cast<int>(heldFrames.size()))
			&& (circuit->GetLastFrame() - heldFrames[region] <= cfg.heldFrames);
}

bool CSetPiece::IsNearTarget(const AIFloat3& pos) const
{
	return !commits.empty() && shape.IsInZone(pos);
}

bool CSetPiece::IsBeyondCommReach(const AIFloat3& pos) const
{
	return isRunning && (shape.GetEdgeDist(pos) > cfg.commReach);
}

void CSetPiece::OnTaskEnd(const IFighterTask* task)
{
	if (commits.erase(task) > 0) {
		++reverts[static_cast<size_t>(RevertWhy::LOST)];
	}
	lateJoins.erase(task);
	arties.erase(task);
}

int CSetPiece::GetArtyRank(const CEnemyInfo* enemy) const
{
	if (!IsMember(enemy->GetId())) {
		return 0;
	}
	const CCircuitDef* edef = enemy->GetCircuitDef();
	if ((edef != nullptr) && !edef->IsMobile()) {
		return 3;  // a turret: at any time
	}
	if (goFrame < 0) {
		return 1;
	}
	return ((edef != nullptr) && (edef->GetShieldMount() != nullptr)) ? 3 : 2;
}

bool CSetPiece::IsArtyWanted(const Members& list) const
{
	if (!cfg.isArty) {
		return false;
	}
	for (const auto& kv : list) {
		const CEnemyInfo* e = circuit->GetEnemyInfo(kv.first);
		const CCircuitDef* edef = (e != nullptr) ? e->GetCircuitDef() : nullptr;
		if ((edef != nullptr) && (!edef->IsMobile() || (edef->GetShieldMount() != nullptr))) {
			return true;
		}
	}
	return false;
}

void CSetPiece::JoinArty(int frame)
{
	if (!IsArtyWanted(members)) {
		return;
	}
	int joined = 0;
	for (IFighterTask* t : circuit->GetMilitaryManager()->GetTasks(IFighterTask::FightType::ARTY)) {
		CArtilleryTask* task = static_cast<CArtilleryTask*>(t);
		if (task->IsDead() || task->GetAssignees().empty() || HasArty(task) || task->IsFleeing()
			|| (lateJoins.find(task) != lateJoins.end()))  // left this run (LeaveArty)
		{
			continue;
		}
		CCircuitUnit* unit = *task->GetAssignees().begin();
		const CCircuitDef* cdef = unit->GetCircuitDef();
		const AIFloat3& pos = unit->GetPos(frame);
		if (cdef->IsAbleToFly() || !IsInReach(shape, pos, false) || (GetHitShare(unit, members) < SHARE)
			|| !circuit->GetTerrainManager()->CanMobileReachAt(unit->GetArea(), shape.centre, cdef->GetMaxRange())
			|| (GetContactSec(shape, unit, pos, std::max(cdef->GetSpeed(), 1.f)) > cfg.gatherSec)
			|| !task->HasSetPieceSpot(unit))  // last: it sweeps the cells around our units
		{
			continue;
		}
		arties.insert(task);
		ForceUpdate(task, frame);  // its next decision is the set piece's
		++joined;
	}
	if (joined > 0) {
		stats.arties += joined;
		circuit->DLOG("SETPIECE arty: %i artillery units join (%i in all)", joined, static_cast<int>(arties.size()));
	}
}

void CSetPiece::LeaveArty(const IFighterTask* task)
{
	if (arties.erase(task) > 0) {
		lateJoins.insert(task);  // not again this run: a spot without a route would bring it back every 6 s
		++stats.artyLeaves;
		circuit->DLOG("SETPIECE arty: one leaves, no firing spot on the target or route to one (%i in all)",
				static_cast<int>(arties.size()));
	}
}

void CSetPiece::WakeArty(int frame) const
{
	for (const IFighterTask* task : arties) {
		ForceUpdate(task, frame);
	}
}

void CSetPiece::OnUnitDestroyed(const CCircuitUnit* unit, const CEnemyInfo* attacker)
{
	// A building of ours one of the target's members killed: what the wait cost (before any group arrived)
	if ((attacker == nullptr) || unit->GetCircuitDef()->IsMobile() || !IsMember(attacker->GetId())) {
		return;
	}
	++buildingsLost;
	++stats.buildingsLost;
	if (firstArriveFrame < 0) {
		++buildingsLostWaiting;
	}
}

void CSetPiece::UpdateHeld(int frame)
{
	// Our ground: choke-map regions settled ours, or contested with our buildings in them, within held_sec. The map is
	// built on request (as the raid defence asks for it)
	CChokeMap* chokeMap = circuit->GetChokeMap();
	chokeMap->Request();
	if (!chokeMap->IsReady()) {
		if (!isNotReadyLogged) {
			isNotReadyLogged = true;
			circuit->DLOG("SETPIECE waits: the choke map isn't ready (no scan until it is)");
		}
		return;
	}
	const size_t count = chokeMap->GetGraph().GetRegions().size();
	if (heldFrames.size() != count) {
		heldFrames.assign(count, -cfg.heldFrames - 1);  // a new graph: held from now on
	}
	for (size_t r = 0; r < count; ++r) {
		if (chokeMap->IsOursOrContested(r)) {
			heldFrames[r] = frame;
		}
	}
}

bool CSetPiece::GetMemberInfo(const CEnemyInfo* enemy, int frame, SMember& out) const
{
	// Armed ground mobiles of known type seen within SEEN_FRAMES, as the rallies' blobs (aircraft are anti-air's), and
	// finished turrets (CTurretPicker::IsDefence; a building stays known until seen dead). A riot: a mobile one (a
	// turret counts in the raid view's T in full, and chases no one)
	const CCircuitDef* edef = enemy->GetCircuitDef();
	if ((edef == nullptr) || enemy->IsHidden() || enemy->IsBeingBuilt() || (enemy->GetThreat() <= 0.f)
		|| edef->IsAbleToFly())
	{
		return false;
	}
	const bool isTurret = !edef->IsMobile();
	if (isTurret ? !circuit->GetMilitaryManager()->GetTurretPicker()->IsDefence(edef)
		: (!(edef->HasAntiLand() || edef->HasAntiWater()) || !enemy->IsRecentlySeen(frame, SEEN_FRAMES)))
	{
		return false;
	}
	out.threat = enemy->GetThreat();
	out.raidThreat = out.threat * edef->GetRaidThrMod();
	out.range = edef->GetMaxRange(CCircuitDef::RangeType::LAND);
	out.isTurret = isTurret;
	out.isRiot = !isTurret && edef->IsEnemyRoleAny(CCircuitDef::RoleMask::RIOT);
	out.isComm = !isTurret && edef->IsRoleComm();
	return true;
}

bool CSetPiece::IsShieldMember(const CEnemyInfo* enemy, int frame) const
{
	const CCircuitDef* edef = enemy->GetCircuitDef();
	if ((edef == nullptr) || (edef->GetShieldMount() == nullptr) || enemy->IsHidden() || enemy->IsBeingBuilt()
		|| edef->IsAbleToFly())
	{
		return false;
	}
	return !edef->IsMobile() || enemy->IsRecentlySeen(frame, SEEN_FRAMES);
}

AIFloat3 CSetPiece::GetCentre(const Members& list, AIFloat3* outVel) const
{
	AIFloat3 sum = ZeroVector;
	AIFloat3 vel = ZeroVector;
	float weight = 0.f;
	for (const auto& kv : list) {
		const CEnemyInfo* e = kv.second.isJoiner ? nullptr : circuit->GetEnemyInfo(kv.first);
		if (e == nullptr) {
			continue;
		}
		const float w = std::max(kv.second.threat, 1e-3f);
		sum += e->GetPos() * w;
		vel += e->GetVel() * w;  // turrets stand still
		weight += w;
	}
	if (outVel != nullptr) {
		*outVel = (weight > 0.f) ? (vel / weight) : ZeroVector;
	}
	return (weight > 0.f) ? (sum / weight) : AIFloat3(-RgtVector);
}

CSetPiece::SShape CSetPiece::MakeShape(const Members& list, int frame, const AIFloat3& fallback, float lastCore) const
{
	// The centre and pace: the target's own units' (GetCentre), so joiners don't walk it into the army behind
	SShape s;
	AIFloat3 vel;
	s.centre = GetCentre(list, &vel);
	if (!utils::is_valid(s.centre)) {
		s.centre = fallback;  // none of its own in the count: where it was (UpdateTarget ends it)
		if (!utils::is_valid(s.centre)) {
			return s;
		}
	}
	// The core: the shortest-ranged members holding CORE_SHARE of the threat, every turret among them. A mobile one
	// that outranges them (a lone artillery unit in a raider blob) is an outlier: in T and R, not in contact (the
	// timing, the gate, the start's veto), so the wave lands together where the fight is
	std::vector<std::pair<float, float>> mobiles;  // range, threat
	float total = 0.f;
	float covered = 0.f;
	for (const auto& kv : list) {
		if (kv.second.isShield || (circuit->GetEnemyInfo(kv.first) == nullptr)) {
			continue;
		}
		total += kv.second.threat;
		if (kv.second.isTurret) {
			covered += kv.second.threat;
			s.coreRange = std::max(s.coreRange, kv.second.range);
		} else {
			mobiles.emplace_back(kv.second.range, kv.second.threat);
		}
	}
	std::sort(mobiles.begin(), mobiles.end());
	float low = s.coreRange;  // the cut at CORE_KEEP_SHARE (so far: the turrets' longest)
	float high = s.coreRange;  // ... at CORE_SHARE
	for (const auto& m : mobiles) {
		if (covered >= CORE_SHARE * total) {
			break;
		}
		if (covered < CORE_KEEP_SHARE * total) {
			low = std::max(low, m.first);
		}
		covered += m.second;
		high = std::max(high, m.first);
	}
	// In a run, its last range while that is between the two cuts: one member out of sight or a passer-by doesn't
	// flip an outlier into the core (every group in its reach in early contact at once) and back
	s.coreRange = (lastCore < 0.f) ? high : utils::clamp(lastCore, low, high);
	float count = 0.f;  // the count weight
	float raidThreat = 0.f;  // ... and the threat on the raid view
	float raidCount = 0.f;
	for (const auto& kv : list) {
		const CEnemyInfo* e = kv.second.isShield ? nullptr : circuit->GetEnemyInfo(kv.first);
		if (e == nullptr) {
			continue;  // an unarmed shield: no threat, reach or edge
		}
		const float dist = e->GetPos().distance2D(s.centre);
		s.threat += kv.second.threat;
		count += e->GetData()->GetCountWeight();
		raidThreat += kv.second.raidThreat;
		raidCount += e->GetData()->GetRaidCountWeight();
		s.isRiot |= kv.second.isRiot;
		s.isComm |= kv.second.isComm;
		s.range = std::max(s.range, kv.second.range);
		s.spread = std::max(s.spread, dist);
		if (s.IsOutlier(kv.second)) {
			s.outliers.emplace_back(e->GetPos(), kv.second.range);
			continue;
		}
		s.reach = std::max(s.reach, dist + kv.second.range);
		s.discs.emplace_back(e->GetPos(), kv.second.range);
	}
	// Parked: at its own units' mean velocity (elmos a frame) the centre moves under PARKED_DIST in PARKED_FRAMES
	s.isParked = (vel.Length2D() * PARKED_FRAMES < PARKED_DIST);
	// T: sized as the rallies size a blob, and the armed enemies outside it whose weapons reach into R of its edge,
	// where our groups judge with the wave's strength (GetBoost): an army parked just off our ground, the turrets
	// covering the fight. The outside turrets near its reach are kept for the points (IsSafePoint)
	s.danger = s.threat * circuit->GetThreatMap()->GetCountMod(count);
	s.raidDanger = raidThreat * circuit->GetThreatMap()->GetCountMod(raidCount);
	for (const auto& kv : circuit->GetEnemyInfos()) {
		SMember m;
		if ((list.find(kv.first) != list.end()) || !GetMemberInfo(kv.second, frame, m)) {
			continue;
		}
		const AIFloat3& ePos = kv.second->GetPos();
		if (s.IsInZone(ePos, m.range)) {
			s.danger += m.threat;
			s.outside += m.threat;
			s.raidDanger += m.raidThreat;
			s.raidOutside += m.raidThreat;
			++s.outsideCount;
		}
		if (m.isTurret && (ePos.distance2D(s.centre) < s.reach + m.range + TURRET_REACH)) {
			s.turrets.emplace_back(ePos, m.range);
		}
	}
	return s;
}

CSetPiece::Members CSetPiece::GetArea(const AIFloat3& centre, const std::unordered_set<ICoreUnit::Id>& firsts,
		int frame) const
{
	// A flat count, nothing kept from the last: every armed enemy known now (GetMemberInfo) within JOIN_DIST of the
	// centre. The target's own units (firsts) place the centre (MakeShape); the rest join T only. Unarmed shields
	// (IsShieldMember) too, as joiners with no threat
	Members out;
	if (!utils::is_valid(centre)) {
		return out;
	}
	for (const auto& kv : circuit->GetEnemyInfos()) {
		if (kv.second->GetPos().SqDistance2D(centre) >= SQUARE(JOIN_DIST)) {
			continue;
		}
		SMember m;
		if (GetMemberInfo(kv.second, frame, m)) {
			m.isJoiner = (firsts.find(kv.first) == firsts.end());
			out.emplace(kv.first, m);
		} else if (IsShieldMember(kv.second, frame)) {
			m.threat = m.range = 0.f;
			m.isTurret = false;
			m.isJoiner = m.isShield = true;
			out.emplace(kv.first, m);
		}
	}
	return out;
}

void CSetPiece::Scan(int frame)
{
	if (heldFrames.empty()) {
		return;  // the choke map isn't ready
	}
	PruneCaches(frame);
	// Our joiners that add to P: the cheap bound, and away only enemies near one of them (a target farther can't start)
	const std::vector<SJoiner> ours = GetOurs(frame);
	// The first that passes starts (one set piece at a time; true too while it waits for its maps)
	auto tryFirst = [this, &ours, frame](const std::vector<SPick>& picks) {
		return std::any_of(picks.begin(), picks.end(), [this, &ours, frame](const SPick& p) {
			return TryStart(p.list, p.shape, ours, frame);
		});
	};
	// Our ground's targets first, apart from away (so the enemy's base can't crowd a raid on ours out of the blobs),
	// the most dangerous first
	std::vector<SPick> picks;
	AddTargets(true, ours, frame, picks);
	auto isMoreDangerous = [](const SPick& a, const SPick& b) {
		return a.shape.danger * b.push > b.shape.danger * a.push;
	};
	RankPicks(picks, ours, isMoreDangerous);
	// Then away (none while quota.raid_defence is on: our raiders defend, and a rush on our ground comes first), the
	// most valuable first (among equals, the most dangerous)
	if (tryFirst(picks) || circuit->GetMilitaryManager()->GetRaidDefence()->IsOn()) {
		return;
	}
	picks.clear();
	AddTargets(false, ours, frame, picks);
	RankPicks(picks, ours, [&isMoreDangerous](const SPick& a, const SPick& b) {
		const float va = a.shape.value * b.push;
		const float vb = b.shape.value * a.push;
		return (va != vb) ? (va > vb) : isMoreDangerous(a, b);
	});
	tryFirst(picks);
}

template<typename F>
void CSetPiece::RankPicks(std::vector<SPick>& picks, const std::vector<SJoiner>& ours, F&& isBefore) const
{
	std::sort(picks.begin(), picks.end(), isBefore);
	// quota.attack_window: arrival breaks the tie between targets worth as much, as in an attack group's pick: what one
	// is worth falls by up to weight as the wave's time there falls short of full_sec. None is dropped for it
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	const CArrivalMap::SWindowConfig& windowCfg = militaryMgr->GetWindowCfg();
	const CArrivalMap* map = (windowCfg.isOn && militaryMgr->GetArrivalCfg().isOn && (picks.size() > 1))
			? militaryMgr->GetStrategy()->GetArrivalMap() : nullptr;
	if (map == nullptr) {
		return;
	}
	std::vector<float> windows, pushes;
	CAttackBalance::SWindowPick note;
	float least = windowCfg.fullSec, most = 0.f;
	for (const SPick& p : picks) {
		const float window = GetWindow(*map, p, ours);
		windows.push_back(window);
		++note.judged;
		note.none += (window <= 0.f) ? 1 : 0;
		note.shorts += ((window > 0.f) && (window < windowCfg.fullSec)) ? 1 : 0;
		least = std::min(least, window);
		most = std::max(most, std::min(window, windowCfg.fullSec));
	}
	arrival::SetPushes(windows, windowCfg.fullSec, windowCfg.weight, pushes);
	std::vector<size_t> order(picks.size());
	std::iota(order.begin(), order.end(), 0);
	for (size_t i = 0; i < picks.size(); ++i) {
		picks[i].push = pushes[i];
	}
	const size_t first = *std::min_element(order.begin(), order.end(), [&](size_t a, size_t b) {
		return isBefore(picks[a], picks[b]);
	});
	note.isAlike = most - least < 1.f;
	note.isChanged = first != 0;
	note.before = windows[0];
	note.after = windows[first];
	militaryMgr->GetAttackBalance()->NoteWindowPick(note, CAttackBalance::WindowUser::SET_PIECE);
	if (!windowCfg.isLogOnly) {
		std::sort(picks.begin(), picks.end(), isBefore);
	}
}

float CSetPiece::GetWindow(const CArrivalMap& map, const SPick& pick, const std::vector<SJoiner>& ours) const
{
	const SShape& s = pick.shape;
	if (!utils::is_valid(s.centre)) {
		return 0.f;
	}
	// The wave as it would start: the nearest in reach (by walk) till they pass the start ratio, there when the last is
	const bool isRush = IsRush(s);
	std::vector<std::pair<float, const SJoiner*>> byWalk;
	for (const SJoiner& o : ours) {
		if ((isRush || !o.isSolo) && IsInReach(s, o.pos, o.isComm)) {
			const float speed = (o.task != nullptr) ? GetPace(o.task) : std::max(o.lead->GetCircuitDef()->GetSpeed(), 1.f);
			byWalk.emplace_back(GetContactSec(s, o.lead, o.pos, speed), &o);
		}
	}
	std::stable_sort(byWalk.begin(), byWalk.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
	const float enough = GetStartRatio(s) * s.danger;
	const CThreatMap* threatMap = circuit->GetThreatMap();
	SPower p;
	float sec = 0.f;
	CArrivalMap::SOwn own;
	for (const auto& n : byWalk) {
		const SJoiner& o = *n.second;
		p.Add(o.base, o.count);
		sec = n.first;
		own.units.insert(o.lead->GetId());
		if (o.task != nullptr) {
			own.tasks.insert(o.task);
			for (const CCircuitUnit* unit : o.task->GetAssignees()) {
				own.units.insert(unit->GetId());
			}
		}
		if (p.Get(threatMap) > enough) {
			break;
		}
	}
	// Its turrets are there from the start; its mobile members come from where they are, as the enemies around it
	float statics = 0.f;
	for (const auto& kv : pick.list) {
		statics += kv.second.isTurret ? kv.second.threat : 0.f;
	}
	// Both sides without the count bonus, as the map's
	return map.GetWindowAt(s.centre, threatMap->IsWaterAt(s.centre), sec, p.base, statics, threatMap->GetDefenceCoverAt(s.centre),
			circuit->GetMilitaryManager()->GetAttackBalance()->GetLine(CAttackBalance::Line::PICK), own).window;
}

void CSetPiece::PruneCaches(int frame)
{
	for (auto it = cooldowns.begin(); it != cooldowns.end();) {
		it = (frame >= it->until + COOLDOWN_HISTORY) ? cooldowns.erase(it) : std::next(it);
	}
	for (auto it = routes.begin(); it != routes.end();) {
		it = (frame - it->useFrame >= ROUTE_KEEP) ? routes.erase(it) : std::next(it);
	}
	for (SRoutes& r : routes) {
		for (auto& kv : r.maps) {
			kv.second.Poll();
		}
	}
}

std::vector<CSetPiece::SJoiner> CSetPiece::GetOurs(int frame) const
{
	std::vector<SJoiner> ours;
	ForEachJoiner(frame, [&ours, frame](ISquadTask* task, CCircuitUnit* lead, CScoutTask* scout) {
		if ((task == nullptr) || (task->GetFightType() != IFighterTask::FightType::AH)) {
			ours.push_back({task, lead, lead->GetPos(frame), GetJoinerBase(task, lead, scout),
					(task != nullptr) ? task->GetAssignees().size() : 1, (task == nullptr) && (scout == nullptr),
					IsSoloHunter(task)});
		}
	});
	return ours;
}

float CSetPiece::GetMinThreat(int frame) const
{
	return utils::eval_curve(cfg.minThreat, float(frame) / FRAMES_PER_SEC, 30.f);
}

bool CSetPiece::IsWorthTrying(const Members& list, const SShape& s, const std::vector<SJoiner>& ours, int frame) const
{
	// Not too small to bother, nor more than all of us in reach could start on (before the candidate pass, which costs;
	// on the lower view, as raid groups alone may judge it on the raid view: not against a riot)
	return utils::is_valid(s.centre) && (s.danger >= GetMinThreat(frame))
		&& (GetStartRatio(s) * (s.isRiot ? s.danger : std::min(s.danger, s.raidDanger)) < GetReachPower(ours, s))
		&& !IsSkipped(list, s.threat, frame);
}

bool CSetPiece::TryStart(const Members& list, const SShape& s, const std::vector<SJoiner>& ours, int frame)
{
	if (!IsWorthTrying(list, s, ours, frame)) {
		return false;
	}
	TouchRoutes(s.centre, frame);  // its maps (if any) are read: kept, not made again
	std::vector<SCandidate> groups;
	float power;
	bool isContact;
	if (!CollectCandidates(list, s, frame, groups, power, isContact)) {
		stats.contactSkips += isContact ? 1 : 0;
		return false;
	}
	// On the pool's view (raid groups and scouts only: the raid view, never against a riot). A mixed pool short on the
	// plain view: its raid groups and scouts alone, on theirs. A route is never shorter than the straight line: the
	// route times would fail it too
	if (!IsStrongEnough(power, s, groups)) {
		const auto raidEnd = std::stable_partition(groups.begin(), groups.end(), IsRaid);
		stats.riotSkips += ((raidEnd == groups.end()) && s.isRiot) ? 1 : 0;
		if ((raidEnd == groups.begin()) || (raidEnd == groups.end()) || s.isRiot) {
			return false;
		}
		groups.erase(raidEnd, groups.end());
		SPower p;
		for (const SCandidate& c : groups) {
			p.Add(c.base, c.count);  // no anti-heavy squad among them
		}
		power = p.Get(circuit->GetThreatMap());
		if (!IsStrongEnough(power, s, groups)) {
			return false;
		}
	}
	// It starts on route times: the first passes (straight lines) ask for the maps
	if (std::all_of(groups.begin(), groups.end(), [](const SCandidate& c) { return c.isRouted; })) {
		Start(list, s, groups, power, frame);
	} else {
		std::vector<CCircuitUnit*> leads;
		for (const SCandidate& c : groups) {
			leads.push_back(c.lead);
		}
		RefreshRoutes(s.centre, leads, frame);
	}
	return true;
}

void CSetPiece::AddTargets(bool isHome, const std::vector<SJoiner>& ours, int frame,
		std::vector<SPick>& outPicks) const
{
	// One pass of CEnemyManager::MakeBlobs (at most MAX_BLOBS, the hottest first); away, within reach + MERGE_DIST of
	// one of ours
	const float sqNear = SQUARE(cfg.reach + MERGE_DIST);
	std::vector<CEnemyManager::SBlobMember> units;
	std::vector<std::pair<ICoreUnit::Id, SMember>> infos;
	for (const auto& kv : circuit->GetEnemyInfos()) {
		SMember m;
		const AIFloat3& pos = kv.second->GetPos();
		if (!GetMemberInfo(kv.second, frame, m) || (IsHeldAt(pos) != isHome)
			|| (!isHome && std::none_of(ours.begin(), ours.end(), [&pos, sqNear](const SJoiner& o) {
				return o.pos.SqDistance2D(pos) < sqNear;
			})))
		{
			continue;
		}
		CEnemyManager::SBlobMember u;
		u.pos = pos;
		u.threat = m.threat;
		u.count = kv.second->GetData()->GetCountWeight();
		u.id = infos.size();
		units.push_back(u);
		infos.emplace_back(kv.first, m);
	}
	if (units.empty()) {
		return;
	}
	std::vector<CEnemyManager::SEnemyBlob> blobs;
	CEnemyManager::MakeBlobs(units, MAX_BLOBS, blobs);
	std::vector<int> root(blobs.size());
	std::iota(root.begin(), root.end(), 0);
	auto find = [&root](int i) {
		while (root[i] != i) {
			i = root[i] = root[root[i]];
		}
		return i;
	};
	for (size_t i = 0; i < blobs.size(); ++i) {
		for (size_t j = i + 1; j < blobs.size(); ++j) {
			if (blobs[i].pos.SqDistance2D(blobs[j].pos) < SQUARE(MERGE_DIST)) {
				root[find(j)] = find(i);
			}
		}
	}
	std::vector<Members> seeds(blobs.size());
	for (const CEnemyManager::SBlobMember& u : units) {
		if (u.blob >= 0) {
			seeds[find(u.blob)].insert(infos[u.id]);
		}
	}
	// Each counted round its centre as each second of its run counts it, so the start is judged on the same T
	std::unordered_set<ICoreUnit::Id> firsts;
	for (const Members& seed : seeds) {
		if (seed.empty()) {
			continue;
		}
		firsts.clear();
		for (const auto& kv : seed) {
			firsts.insert(kv.first);
		}
		SPick p;
		p.list = GetArea(GetCentre(seed), firsts, frame);
		if (p.list.empty()) {
			continue;
		}
		p.shape = MakeShape(p.list, frame, -RgtVector);
		p.shape.isHome = isHome;
		p.shape.value = isHome ? 0.f : GetValue(p.shape.centre, frame);
		outPicks.push_back(std::move(p));
	}
}

float CSetPiece::GetValue(const AIFloat3& centre, int frame) const
{
	if (!utils::is_valid(centre)) {
		return 0.f;
	}
	const CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	const CTurretPicker* turretPicker = militaryMgr->GetTurretPicker();
	float value = 0.f;
	for (const auto& kv : circuit->GetEnemyInfos()) {
		const CEnemyInfo* e = kv.second;
		const CCircuitDef* edef = e->GetCircuitDef();
		if ((edef == nullptr) || e->IsHidden() || e->IsBeingBuilt()
			|| (e->GetPos().SqDistance2D(centre) >= SQUARE(JOIN_DIST)))
		{
			continue;
		}
		const bool isBuilding = turretPicker->IsEnemyBuilding(e, false) && !edef->IsAttacker();
		const bool isMobile = edef->IsMobile() && !edef->IsAbleToFly() && e->IsRecentlySeen(frame, SEEN_FRAMES)
				&& militaryMgr->IsRaidPreferred(edef) && !edef->IsRoleComm();
		if (isBuilding || isMobile) {
			value += edef->GetCostM();
		}
	}
	return value;
}

float CSetPiece::GetReachPower(const std::vector<SJoiner>& ours, const SShape& s) const
{
	// MakeCandidate's reach test alone (distance only), so it is never under P; a solo hunter joins a rush only
	const bool isRush = IsRush(s);
	SPower p;
	for (const SJoiner& j : ours) {
		if ((isRush || !j.isSolo) && IsInReach(s, j.pos, j.isComm)) {
			p.Add(j.base, j.count);
		}
	}
	return p.Get(circuit->GetThreatMap());
}

bool CSetPiece::IsInReach(const SShape& s, const AIFloat3& pos, bool isComm) const
{
	return (!isComm || s.isHome) && (s.GetEdgeDist(pos) <= (isComm ? cfg.commReach : cfg.reach));
}

bool CSetPiece::IsSkipped(const Members& list, float threat, int frame) const
{
	// The same target as one on cooldown: half its threat among that one's members
	for (const SCooldown& c : cooldowns) {
		if (frame >= c.until) {
			continue;  // history: its streak only
		}
		if (GetSharedThreat(c.threats, list, [](const SMember& m) { return m.threat; }) >= SHARE * threat) {
			return true;
		}
	}
	// A raid the raid defence answers: half its members in a raid it tracks (a rush is ours: IsRush)
	const CRaidDefence* raidDefence = circuit->GetMilitaryManager()->GetRaidDefence();
	if (!raidDefence->IsOn()) {
		return false;
	}
	for (const CRaidDefence::SRaid& r : raidDefence->GetRaids()) {
		if (!r.isTracked || r.isRush) {
			continue;
		}
		const size_t shared = std::count_if(list.begin(), list.end(), [&r](const Members::value_type& kv) {
			return std::binary_search(r.members.begin(), r.members.end(), kv.first);
		});
		if (shared >= SHARE * list.size()) {
			return true;
		}
	}
	return false;
}

bool CSetPiece::IsRush(const SShape& s) const
{
	return s.isHome && (s.isComm || s.isRiot) && circuit->GetMilitaryManager()->GetRaidDefence()->IsOn();
}

bool CSetPiece::CollectCandidates(const Members& list, const SShape& s, int frame, std::vector<SCandidate>& out,
		float& outP, bool& outContact) const
{
	// Already in a fight with a group of ours: a set piece would pull its groups out of it (step backs, caught ones let
	// go) and fall apart before the wave lands; the groups fight it as they would without one. A commander or a scout
	// in contact neither stops it nor joins (the commander defends itself; the scout's stint sees to danger)
	out.clear();
	outContact = false;
	ForEachCandidate(list, s, frame, [&](bool isContact, bool isGroup, const SCandidate* c) {
		if (isContact && isGroup) {
			outContact = true;
			return false;
		}
		if (isContact) {
			return true;
		}
		if (c != nullptr) {
			out.push_back(*c);
		}
		return true;
	});
	// quota.cluster: a cluster fighting it is a group of ours in contact too
	if (!outContact) {
		for (IFighterTask* t : circuit->GetMilitaryManager()->GetTasks(IFighterTask::FightType::CLUSTER)) {
			const ISquadTask* cluster = static_cast<const ISquadTask*>(t);
			CCircuitUnit* lead = cluster->GetLeader();
			if (!cluster->IsDead() && (lead != nullptr)
				&& IsInContact(cluster, GetFrontPos(cluster, lead, s.centre, frame), list, s))
			{
				outContact = true;
				break;
			}
		}
	}
	if (outContact) {
		return false;
	}
	// A group that would take it alone and is on it, or has no pick yet: its own pick sees to it, not a set piece (one
	// busy elsewhere joins instead). P: one count bonus for all their units
	SPower p;
	bool isAnyGroup = false;
	for (const SCandidate& c : out) {
		if (c.isAntiHeavy) {
			continue;
		}
		p.Add(c.base, c.count);
		if ((c.task != nullptr) && !IsSoloHunter(c.task)) {  // a solo hunter keeps to its anchor
			const CEnemyInfo* pick = c.task->GetTarget();
			if (((pick == nullptr) || (list.find(pick->GetId()) != list.end()))
				&& !c.task->IsRejectedAt(s.centre, c.task->GetSafeThreat()))
			{
				return false;
			}
		}
		isAnyGroup |= (c.task != nullptr);
	}
	outP = p.Get(circuit->GetThreatMap());
	return isAnyGroup;
}

bool CSetPiece::MakeCandidate(ISquadTask* task, CCircuitUnit* lead, CScoutTask* scout, const Members& list,
		const SShape& s, int frame, SCandidate& out) const
{
	const CCircuitDef* cdef = lead->GetCircuitDef();
	const bool isUnit = (task == nullptr);  // a commander or a scout, in no group yet
	const bool isComm = isUnit && (scout == nullptr);
	const bool isAntiHeavy = !isUnit && (task->GetFightType() == IFighterTask::FightType::AH);
	const bool isGunship = cdef->IsAbleToFly();
	const bool isRush = IsRush(s);
	const AIFloat3& pos = lead->GetPos(frame);
	// Gunships that hit ground; anti-heavy squads that walk (not bombers, not mines); commanders on our ground only;
	// solo hunters against a rush only; in reach, and able to get there
	if ((isGunship && (isAntiHeavy || !cdef->HasAntiLand())) || (isAntiHeavy && cdef->IsRoleMine())
		|| (IsSoloHunter(task) && !isRush) || !IsInReach(s, pos, isComm)
		|| (!isGunship && !circuit->GetTerrainManager()->CanMobileReachAt(lead->GetArea(), s.centre, cdef->GetMaxRange())))
	{
		return false;
	}
	// Calm: not fleeing, nor fighting anything but the target; not the protect's, nor a rally's host, nor with units in
	// a cluster's fight (quota.cluster: its loans; the planner may walk it there) (commanders and scouts: their
	// callers' gates)
	if (!isUnit) {
		const CEnemyInfo* target = task->GetTarget();
		if (task->IsFleeing(frame) || task->IsProtecting() || IsRallyHost(circuit->GetMilitaryManager(), task)
			|| (task->GetLoanCount() > 0) || (task->IsFighting() && (list.find(target->GetId()) == list.end())))
		{
			return false;
		}
	}
	// It hits half of T (anti-heavy squads: any of it)
	const float hitShare = GetHitShare(lead, list);
	if (isAntiHeavy ? (hitShare <= 0.f) : (hitShare < SHARE)) {
		return false;
	}
	// Contact from where it stands within gather_sec at its pace
	const float speed = isUnit ? std::max(cdef->GetSpeed(), 1.f) : GetPace(task);
	out.goSec = GetContactSec(s, lead, pos, speed);
	if (out.goSec > cfg.gatherSec) {
		return false;
	}
	out.task = task;
	out.lead = lead;
	out.scout = scout;
	out.base = GetJoinerBase(task, lead, scout);
	out.count = isUnit ? 1 : task->GetAssignees().size();
	out.isGunship = isGunship;
	out.isAntiHeavy = isAntiHeavy;
	out.isRouted = isGunship || (GetMap(s.centre, lead, true) != nullptr);
	out.isFirst = isRush && (isComm || IsSoloHunter(task));
	return true;
}

float CSetPiece::GetClearDist(const SShape& s, float ux, float uz, float slack)
{
	// Along the ray from the centre (unit ux, uz): past each member's disc (range + slack) it crosses
	float out = 0.f;
	for (const auto& d : s.discs) {
		const float vx = d.first.x - s.centre.x;
		const float vz = d.first.z - s.centre.z;
		const float along = vx * ux + vz * uz;
		const float sqPerp = vx * vx + vz * vz - along * along;
		const float sqReach = SQUARE(d.second + slack);
		if (sqPerp < sqReach) {
			out = std::max(out, along + sqrtf(sqReach - sqPerp));
		}
	}
	return out;
}

AIFloat3 CSetPiece::GetFrontPos(const ISquadTask* task, CCircuitUnit* lead, const AIFloat3& centre, int frame) const
{
	if (task == nullptr) {
		return lead->GetPos(frame);
	}
	AIFloat3 front = lead->GetPos(frame);
	float sqFront = front.SqDistance2D(centre);
	for (CCircuitUnit* unit : task->GetAssignees()) {
		const AIFloat3& p = unit->GetPos(frame);
		const float sqDist = p.SqDistance2D(centre);
		if (sqDist < sqFront) {
			sqFront = sqDist;
			front = p;
		}
	}
	return front;
}

bool CSetPiece::IsSafePoint(const ISquadTask* task, const AIFloat3& p) const
{
	// Out of every outside enemy turret's range + TURRET_MARGIN, a spot its leader can stand on, and safe for its own
	// strength
	const bool isCovered = std::any_of(shape.turrets.begin(), shape.turrets.end(), [&p](const auto& t) {
		return p.SqDistance2D(t.first) < SQUARE(t.second + TURRET_MARGIN);
	});
	return !isCovered && circuit->GetTerrainManager()->CanMoveToPos(task->GetLeader()->GetArea(), p)
			&& !task->IsRejectedAt(p, task->GetSafeThreat());
}

bool CSetPiece::IsInMemberReach(const SShape& s, const AIFloat3& pos, float slack)
{
	// Beyond the reach from the centre (its farthest core member's distance + range, + slack): none's (+ 1: rounding)
	if (pos.SqDistance2D(s.centre) >= SQUARE(s.reach + slack + 1.f)) {
		return false;
	}
	return IsInDiscs(s.discs, pos, slack);
}

AIFloat3 CSetPiece::FindPoint(const ISquadTask* task, const AIFloat3& from, float dist, bool isWide) const
{
	// On the line from the centre through from (straight: the next second corrects it), else turned ~30 degrees either
	// way (isWide: ~60 too): out of every member's reach (+ a group radius), safe, a commander's within comm_reach
	static const float ANGLES[] = {0.f, 0.5f, -0.5f, 1.f, -1.f};
	const float radius = GetGroupRadius(task->GetAssignees().size());
	const float fromDist = std::max(from.distance2D(shape.centre), 1.f);
	const float dx = (from.x - shape.centre.x) / fromDist;
	const float dz = (from.z - shape.centre.z) / fromDist;
	const bool isComm = IsCommAttack(task);
	// quota.arrival_map.retreat, stepping back (isWide): of the first three, the one where it is there longest before a
	// matching enemy (or the least time after), if by LEAD_GAIN over the ones before it. Not of the ~60 degree ones: the
	// walk there stays in the target's reach. The ring's shifts are short and many: a turned point would be a longer walk
	// than the shift. A group that isn't on the map: the first
	const CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	const CArrivalMap* map = (isWide && militaryMgr->GetArrivalCfg().isOn && militaryMgr->GetArrivalCfg().isRetreat)
			? militaryMgr->GetStrategy()->GetArrivalMap() : nullptr;
	AIFloat3 best = -RgtVector;
	float bestLead = 0.f;
	for (size_t i = 0; i < (isWide ? 5u : 3u); ++i) {
		if (utils::is_valid(best) && ((map == nullptr) || (i >= 3))) {
			break;
		}
		const float cs = cosf(ANGLES[i]);
		const float sn = sinf(ANGLES[i]);
		AIFloat3 p(shape.centre.x + (dx * cs - dz * sn) * dist, shape.centre.y, shape.centre.z + (dx * sn + dz * cs) * dist);
		CTerrainManager::CorrectPosition(p);
		if (!IsInMemberReach(shape, p, CONTACT_SLACK + radius) && IsSafePoint(task, p)
			&& (!isComm || (shape.GetEdgeDist(p) <= cfg.commReach)))
		{
			const float lead = (map != nullptr) ? map->GetLead(task, p) : CArrivalMap::NO_LEAD;
			if (!utils::is_valid(best) || (lead > bestLead + LEAD_GAIN)) {
				best = p;
				bestLead = lead;
			}
		}
	}
	return best;
}

const CTravelMap* CSetPiece::GetMap(const AIFloat3& centre, const CCircuitUnit* lead, bool isNear) const
{
	const CCircuitDef* cdef = lead->GetCircuitDef();
	if (cdef->IsAbleToFly()) {
		return nullptr;
	}
	const SRoutes* r = FindRoutes(centre);
	if (r == nullptr) {
		return nullptr;
	}
	auto it = r->maps.find(cdef->GetMobileId());
	const bool isOk = (it != r->maps.end()) && it->second.IsReady()
			&& (!isNear || (it->second.GetStart().SqDistance2D(centre) < SQUARE(ROUTE_DIST)));
	return isOk ? &it->second : nullptr;
}

const CSetPiece::SRoutes* CSetPiece::FindRoutes(const AIFloat3& centre) const
{
	auto it = std::find_if(routes.begin(), routes.end(), [&centre](const SRoutes& r) {
		return r.centre.SqDistance2D(centre) < SQUARE(ROUTE_DIST);
	});
	return (it != routes.end()) ? &*it : nullptr;
}

CSetPiece::SRoutes* CSetPiece::FindRoutes(const AIFloat3& centre)
{
	return const_cast<SRoutes*>(static_cast<const CSetPiece*>(this)->FindRoutes(centre));
}

float CSetPiece::GetCentreSec(const SShape& s, const CCircuitUnit* lead, const AIFloat3& pos, float speed) const
{
	// A map made for an earlier centre (the target moved since): its route to there + the change in straight-line
	// distance, so an estimate doesn't jump to the straight line (and back) while the next map is made
	const float line = pos.distance2D(s.centre);
	const CTravelMap* map = GetMap(s.centre, lead, false);
	const float sec = (map != nullptr) ? map->GetSec(pos, speed) : -1.f;  // < 0: can't read it
	if (sec < 0.f) {
		return line / speed;
	}
	return std::max(sec + (line - pos.distance2D(map->GetStart())) / speed, line / speed);
}

float CSetPiece::GetContactSec(const SShape& s, const CCircuitUnit* lead, const AIFloat3& pos, float speed) const
{
	// Contact: the target's edge + the longer of its range and the core's (it shoots, or is shot at, from there)
	const float contact = s.spread + std::max(lead->GetCircuitDef()->GetMaxRange(), s.coreRange);
	return std::max(GetCentreSec(s, lead, pos, speed) - contact / speed, 0.f);
}

void CSetPiece::TouchRoutes(const AIFloat3& centre, int frame)
{
	SRoutes* r = FindRoutes(centre);
	if (r != nullptr) {
		r->centre = centre;  // it follows the target
		r->useFrame = frame;
	}
}

void CSetPiece::RefreshRoutes(const AIFloat3& centre, const std::vector<CCircuitUnit*>& leads, int frame)
{
	// The target's entry (the one made near it, else a new one in place of the least used), its maps for the leaders'
	// movement types (CTravelMap: the raid view's squad threat as a cost)
	SRoutes* entry = FindRoutes(centre);
	if (entry == nullptr) {
		if (routes.size() >= MAX_ROUTES) {
			routes.erase(std::min_element(routes.begin(), routes.end(), [](const SRoutes& a, const SRoutes& b) {
				return a.useFrame < b.useFrame;
			}));
		}
		routes.emplace_back();
		entry = &routes.back();
	}
	entry->centre = centre;
	entry->useFrame = frame;
	for (CCircuitUnit* lead : leads) {
		if (!lead->GetCircuitDef()->IsAbleToFly()) {
			entry->maps[lead->GetCircuitDef()->GetMobileId()].Refresh(circuit, lead, centre, ROUTE_FRAMES, ROUTE_MOVE);
		}
	}
}

float CSetPiece::GetHitShare(const CCircuitUnit* lead, const Members& list) const
{
	// As the picks' type test: its target category, anti-static units only buildings, under water only anti-water
	const CCircuitDef* cdef = lead->GetCircuitDef();
	float hit = 0.f;
	float all = 0.f;
	for (const auto& kv : list) {
		const CEnemyInfo* e = circuit->GetEnemyInfo(kv.first);
		if (e == nullptr) {
			continue;
		}
		const CCircuitDef* edef = e->GetCircuitDef();
		all += kv.second.threat;
		if (((edef->GetCategory() & cdef->GetTargetCategory()) != 0) && !(cdef->IsAttrAntiStat() && edef->IsMobile())
			&& (cdef->HasAntiWater() || (e->GetPos().y >= -SQUARE_SIZE * 5)))
		{
			hit += kv.second.threat;
		}
	}
	return (all > 0.f) ? hit / all : 0.f;
}

bool CSetPiece::IsRaid(const SCandidate& c)
{
	return (c.scout != nullptr)
			|| ((c.task != nullptr) && !c.isGunship && (c.task->GetFightType() == IFighterTask::FightType::RAID));
}

bool CSetPiece::IsTakenBefore(const SCandidate& a, const SCandidate& b)
{
	return (a.isFirst != b.isFirst) ? a.isFirst : (a.goSec < b.goSec);
}

bool CSetPiece::IsRaidOnly(const std::vector<SCandidate>& groups)
{
	return std::all_of(groups.begin(), groups.end(), IsRaid);
}

bool CSetPiece::IsStrongEnough(float power, const SShape& s, bool isRaid, const ISquadTask* strongest) const
{
	// Power over T on the groups' view (raid groups don't take on a riot), and the threat at the centre under what
	// that power allows there (the strongest group's measure)
	const float ratio = GetStartRatio(s);
	return (strongest != nullptr) && !(isRaid && s.isRiot) && (power > ratio * s.GetDanger(isRaid))
			&& !strongest->IsRejectedAt(s.centre, power / ratio);
}

bool CSetPiece::IsStrongEnough(float power, const SShape& s, const std::vector<SCandidate>& groups) const
{
	const SCandidate* strongest = nullptr;
	for (const SCandidate& c : groups) {
		if ((c.task != nullptr) && !c.isAntiHeavy && ((strongest == nullptr) || (c.base > strongest->base))) {
			strongest = &c;
		}
	}
	return IsStrongEnough(power, s, IsRaidOnly(groups), (strongest != nullptr) ? strongest->task : nullptr);
}

float CSetPiece::GetEnough(const SShape& s, bool isRaid) const
{
	return cfg.enoughRatio * GetStartRatio(s) * s.GetDanger(isRaid);  // enough_ratio 0: off
}

float CSetPiece::TakeNearest(const SShape& s, std::vector<SCandidate>& groups, float power) const
{
	// A rush's own answer first (commanders, solo hunters), then the nearest (by walk), till P is enough and a group
	// (not commanders or scouts alone) is in, then every other one as near as the farthest taken (no wait added). The
	// rest stay free; kept only if the nearest pass the start test themselves (their strongest's allowance at their P,
	// on their own view), else all are taken
	const float enough = GetEnough(s, IsRaidOnly(groups));
	if ((enough <= 0.f) || (power <= enough)) {
		return power;
	}
	std::vector<SCandidate> sorted = groups;
	std::stable_sort(sorted.begin(), sorted.end(), IsTakenBefore);
	const CThreatMap* threatMap = circuit->GetThreatMap();
	SPower p;
	bool isAnyGroup = false;
	size_t n = 0;
	float cutSec = 0.f;  // the farthest taken (a rush's own answer, taken first, may be farther than the last)
	while ((n < sorted.size()) && ((p.Get(threatMap) < enough) || !isAnyGroup)) {
		const SCandidate& c = sorted[n++];
		cutSec = std::max(cutSec, c.goSec);
		if (!c.isAntiHeavy) {
			p.Add(c.base, c.count);
			isAnyGroup |= (c.task != nullptr);
		}
	}
	const auto cut = std::stable_partition(sorted.begin() + n, sorted.end(),
			[cutSec](const SCandidate& c) { return c.goSec <= cutSec; });
	for (auto it = sorted.begin() + n; it != cut; ++it) {
		if (!it->isAntiHeavy) {
			p.Add(it->base, it->count);
		}
	}
	n = cut - sorted.begin();
	if (n >= sorted.size()) {
		return power;
	}
	sorted.resize(n);
	const float taken = p.Get(threatMap);
	if (!IsStrongEnough(taken, s, sorted)) {
		return power;
	}
	groups.swap(sorted);
	return taken;
}

void CSetPiece::Start(const Members& list, const SShape& s, std::vector<SCandidate>& groups, float power, int frame)
{
	// Each group's point is where it stands, and its time is set at once (Time)
	members = list;
	firstIds.clear();
	for (const auto& kv : members) {
		if (!kv.second.isJoiner) {
			firstIds.insert(kv.first);
		}
	}
	shape = s;
	startCentre = s.centre;
	isRunning = true;
	startFrame = stallFrame = frame;
	firstArriveFrame = mainArriveFrame = groundArriveFrame = firstGoneFrame = lowFrame = goFrame = -1;
	isMainOn = isGroundOn = false;
	minLate = maxLate = 0;
	timedArrivals = kills = 0;
	killThreat = 0.f;
	slipFrames = 0;
	isRushed = false;
	ring = SRing();
	steps = buildingsLost = buildingsLostWaiting = 0;
	reverts.fill(0);
	lateJoins.clear();
	const size_t candidates = groups.size();
	startPower = lastPower = TakeNearest(s, groups, power);
	isRaidOnly = IsRaidOnly(groups);
	startDanger = s.GetDanger(isRaidOnly);
	startOutside = s.GetOutside(isRaidOnly);
	startThreat = s.threat;
	seenThreats.clear();
	for (const auto& kv : members) {
		seenThreats[kv.first] = kv.second.threat;
	}
	float goSec = 0.f;
	int scouts = 0;
	for (const SCandidate& c : groups) {
		goSec = std::max(goSec, c.goSec);
		scouts += (c.scout != nullptr) ? 1 : 0;
	}
	arriveFrame = frame + static_cast<int>(goSec * FRAMES_PER_SEC) + ARRIVE_SLACK;  // log only: the label's
	++stats.starts;
	if (circuit->IsDebugLog()) {
		char where[32] = "home";
		if (!s.isHome) {
			snprintf(where, sizeof(where), "away (value %.0f)", s.value);
		}
		circuit->DLOG("SETPIECE start%s: %s, P %.1f vs T %.1f%s (x%.2f; %.1f of it from %i enemies around it), %i"
				" groups (%i scouts; %i candidates), %i members (range %.0f, core %.0f, %i outliers, %s) at (%.0f,"
				" %.0f), arrival in %.0f s",
				cfg.isLogOnly ? " (log only)" : "", where, startPower, startDanger,
				isRaidOnly ? " on the raid view" : "", GetStartRatio(s), startOutside, s.outsideCount,
				static_cast<int>(groups.size()), scouts, static_cast<int>(candidates), static_cast<int>(members.size()),
				s.range, s.coreRange, static_cast<int>(s.outliers.size()), s.isParked ? "parked" : "moving",
				s.centre.x, s.centre.z, float(arriveFrame - frame) / FRAMES_PER_SEC);
	}
	if (IsLive()) {
		for (const SCandidate& c : groups) {
			Commit(c, frame);
		}
		Time(frame);
		JoinArty(frame);  // against turrets or shielded units (it adds nothing to P)
	}
	SetLabel();
}

ISquadTask* CSetPiece::Commit(const SCandidate& c, int frame)
{
	ISquadTask* task = c.task;
	if (c.scout != nullptr) {  // a scout: a raid group of its own (a raid stint)
		task = c.scout->StartRaidStint(c.lead);
	} else if (task == nullptr) {  // a commander: a commander attack of its own, with no target yet
		task = circuit->GetBuilderManager()->StartSetPieceAttack(c.lead, IsRush(shape));
	} else if (IsSoloHunter(task)) {  // a solo hunter: a one-unit attack group, alone again after (UpdateSoloHunt)
		CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
		task = static_cast<ISquadTask*>(militaryMgr->EnqueueTask(IFighterTask::FightType::ATTACK));
		militaryMgr->NoteSoloCommit(c.lead);
		militaryMgr->AssignTask(c.lead, task);  // the unit leaves: its hunt ends
	}
	if (task == nullptr) {
		return nullptr;
	}
	SCommit& commit = commits[task];
	commit = SCommit();
	commit.task = task;
	commit.point = c.lead->GetPos(frame);
	commit.front = GetFrontPos(task, c.lead, shape.centre, frame);
	commit.lastDist = c.lead->GetPos(frame).distance2D(shape.centre);
	commit.isGunship = c.isGunship;
	commit.isRaid = !c.isGunship && (task->GetFightType() == IFighterTask::FightType::RAID);
	commit.isScout = commit.isRaid && circuit->GetMilitaryManager()->IsScoutStint(task->GetLeader());
	commit.isAntiHeavy = c.isAntiHeavy;
	ForceUpdate(task, frame);  // its next decision is the set piece's: wait where it stands
	return task;
}

void CSetPiece::UpdateTarget(int frame)
{
	// Kills: a member of the last count gone from the enemy list (destroyed). Then T's members are counted afresh round
	// the last centre (GetArea): nothing is kept, so an enemy passing by counts only while it is there. None of the
	// target's own units in the count for ABANDON_GRACE (killed, or out of sight): it ends, as it does with nothing
	// left; what is there is another force, for a start test of its own
	for (const auto& kv : members) {
		if (circuit->GetEnemyInfo(kv.first) == nullptr) {
			++kills;
			killThreat += kv.second.threat;
		}
	}
	members = GetArea(shape.centre, firstIds, frame);
	if (members.empty()) {
		End(GetClearedWhy(), frame);
		return;
	}
	const bool isOwn = std::any_of(members.begin(), members.end(), [](const Members::value_type& kv) {
		return !kv.second.isJoiner;
	});
	if (IsLasting(!isOwn, firstGoneFrame, frame)) {
		End(GetClearedWhy(), frame);
		return;
	}
	for (const auto& kv : members) {
		seenThreats[kv.first] = kv.second.threat;
	}
	const bool isHome = shape.isHome;  // its start's: its ratios don't change on the way
	shape = MakeShape(members, frame, shape.centre, shape.coreRange);
	shape.isHome = isHome;
	// Raid groups and scouts only now (its others let go or lost): the raid view, for good (it takes raid joins only)
	if (!isRaidOnly && !commits.empty()
		&& std::all_of(commits.begin(), commits.end(), [](const auto& kv) { return kv.second.isRaid; }))
	{
		isRaidOnly = true;
		circuit->DLOG("SETPIECE view: raid groups only, the raid view (T %.1f, %.1f on the plain)", shape.raidDanger,
				shape.danger);
	}
	if (isRaidOnly && shape.isRiot) {  // raid groups don't take on a riot
		End((GetClearedWhy() == EndWhy::CLEARED) ? EndWhy::CLEARED : EndWhy::RIOT, frame);
	}
}

void CSetPiece::UpdateGroups(int frame)
{
	if (cfg.isLogOnly) {  // nothing committed: the label stays gather_sec
		if (frame - startFrame >= static_cast<int>(cfg.gatherSec * FRAMES_PER_SEC)) {
			End(EndWhy::LOG_ONLY, frame);
		}
		return;
	}
	// The held groups first (UpdateFollow), then the wave's plan: a timed group behind it moves it back (Retime), then
	// the ring holds each group's time to contact to it as the target moves (Close), and the gate sends them in
	// together (Gate); then the late joins
	UpdateFollow(frame);
	Retime(frame);
	Close(frame);
	Gate(frame);
	Join(frame);
	JoinArty(frame);
	const SFlags flags = UpdateCommits(frame);
	if (commits.empty()) {
		End(EndWhy::NO_GROUPS, frame);
		return;
	}
	// The routes follow the target, and are made again for the movement types of the timed groups still waiting (one
	// on its way reads the last map, corrected for the target's move: GetCentreSec)
	TouchRoutes(shape.centre, frame);
	std::vector<CCircuitUnit*> leads;
	for (const auto& kv : commits) {
		const SCommit& c = kv.second;
		if (IsTimed(c, frame) && !c.isReleased) {
			leads.push_back(c.task->GetLeader());
		}
	}
	if (!leads.empty()) {
		RefreshRoutes(shape.centre, leads, frame);
	}
	// Abandon: P under abandon_ratio x T for ABANDON_GRACE (a one-second spike, a unit seen and gone, is no plan
	// failing)
	lastPower = UpdateBoosts(frame);
	if (IsLasting(lastPower < cfg.abandonRatio * shape.GetDanger(isRaidOnly), lowFrame, frame)) {
		End(EndWhy::ABANDON, frame);
		return;
	}
	UpdateGo(flags, frame);
}

CSetPiece::SFlags CSetPiece::UpdateCommits(int frame)
{
	// Each group: the protect took it, or its pick pulls it away (before its first contact); a flee drops its plan; its
	// contact (early, while no group is there yet: it steps back; caught: a big one rushes all, a small one leaves),
	// release, its point and presence. Contact and reach are judged at its front (the unit nearest the target). The
	// outside enemies around it (GetOutside) are read once, and only when a test needs them
	static std::vector<std::pair<const IFighterTask*, RevertWhy>> gone;  // NOTE: micro-opt
	gone.clear();
	// Our base: no step back from an early contact there (we hold our ground)
	const bool isBase = shape.centre.SqDistance2D(circuit->GetSetupManager()->GetBasePos())
			< SQUARE(circuit->GetMilitaryManager()->GetBaseDefRange());
	const float allBase = GetCommitPower().base;  // P without its count bonus: a caught group's share
	SFlags flags;
	for (auto& kv : commits) {
		SCommit& c = kv.second;
		ISquadTask* task = c.task;
		CCircuitUnit* lead = task->GetLeader();
		if (lead == nullptr) {
			continue;  // aborting
		}
		if (task->IsProtecting()) {
			gone.emplace_back(task, RevertWhy::PROTECT);
			continue;
		}
		SOutside o;
		bool isOutsideRead = false;
		auto outside = [&]() -> const SOutside& {
			if (!isOutsideRead) {
				o = GetOutside(task, lead, frame);
				isOutsideRead = true;
			}
			return o;
		};
		c.front = GetFrontPos(task, lead, shape.centre, frame);
		bool isTouch = IsInContact(task, c.front, members, shape);
		const bool isMemberContact = isTouch;
		if ((c.arriveFrame < 0) && !isTouch && !c.isAntiHeavy && !c.isScout && IsOutsidePick(task)
			&& IsPulledAway(task, lead, outside()))
		{
			gone.emplace_back(task, RevertWhy::PICK);
			continue;
		}
		if ((c.planFrame >= 0) && task->IsFleeing(frame)) {
			c.planFrame = -1;  // not on its way: it comes back untimed, so its return doesn't move the wave's plan
			c.releaseFrame = frame;
		}
		// Early: before the go (Gate), with no margin, whether it walked in or the enemy came to it; a following one
		// (UpdateFollow): till the ones ahead of it are in. It steps back (not at our base); a contact still on it
		// STEP_ESCAPE into its step back, or none left: it can't get away
		const bool isEarly = (c.arriveFrame < 0) && (c.isFollow || (goFrame < 0));
		bool isCaught = false;
		if (isTouch && IsSteppingBack(c, frame)) {
			isTouch = false;  // still leaving the contact it stepped back from ...
			isCaught = isEarly && (frame - c.stepFrame >= STEP_ESCAPE);  // ... but it keeps up
		} else if (isTouch && isEarly) {
			isCaught = isBase || !StepBack(c, frame);
			isTouch = isCaught;  // else not the fight's start: it comes back in with the rest
		}
		if (isCaught) {
			// The target came at it faster than it could back off, or it had no way out. A big one (or at our base):
			// the fight is coming to us, every group goes now (Rush); a small one fights on its own, the plan stands
			if (!isBase && (c.isAntiHeavy || (GetBase(task) < RUSH_SHARE * allBase))) {
				gone.emplace_back(task, RevertWhy::ENGAGED);
				continue;
			}
			if (goFrame < 0) {
				Rush(c, allBase, frame);
			} else {  // a following one after the go: it goes too
				c.isFollow = false;
				c.releaseFrame = frame;
			}
			isTouch = true;
		}
		if (isTouch && (frame < c.releaseFrame)) {
			c.releaseFrame = frame;  // waiting and in contact near its time: it joins now
		}
		const bool isWaiting = IsWaiting(c, frame);
		// Waiting out of the target's weapons and of any outside armed enemy's: its escape judges with P (GetHoldMod),
		// so it doesn't run from the target's fringe on the threat map (threat runs past weapon range) while it waits.
		// In an outlier's reach it judges alone (shelled at its point), but not at the gate, which is often in one's
		// reach (the go is seconds off), nor a gunship (the reach is a ground weapon's)
		c.isHold = isWaiting && !isMemberContact
				&& (c.isGated || c.isGunship || !shape.IsInOutlierReach(c.front, CONTACT_SLACK))
				&& !outside().isInReach;
		if (!isWaiting && !c.isReleased) {
			Release(c, frame);  // at its time
		}
		if (isTouch && !isWaiting && (c.arriveFrame < 0)) {
			NoteArrival(c, frame);
		}
		const AIFloat3& pos = lead->GetPos(frame);
		const float dist = pos.distance2D(shape.centre);
		const float atDist = std::max(AT_POINT_DIST, AT_POINT_RADIUS_MOD * GetGroupRadius(task->GetAssignees().size()))
				* (c.isAtPoint ? 2.f : 1.f);
		c.isAtPoint = utils::is_valid(c.point) && (pos.SqDistance2D(c.point) < SQUARE(atDist));
		c.isPresent = !isWaiting && !task->IsFleeing(frame)
				&& shape.IsInZone(pos, c.isPresent ? RADIUS_MARGIN : 0.f);
		flags.isPending |= isWaiting;
		flags.isContact |= isTouch;
		flags.isApproach |= !isWaiting && (isTouch || (dist < c.lastDist - APPROACH_DIST));
		c.lastDist = dist;
	}
	for (const auto& g : gone) {
		Revert(g.first, g.second, frame);
	}
	return flags;
}

void CSetPiece::NoteArrival(SCommit& c, int frame)
{
	c.arriveFrame = frame;
	if (firstArriveFrame < 0) {
		firstArriveFrame = frame;
	}
	if (!c.isGunship) {
		if (groundArriveFrame < 0) {
			groundArriveFrame = frame;
		}
		if (!c.isRaid && (mainArriveFrame < 0)) {
			mainArriveFrame = frame;  // the held groups go (UpdateFollow)
		}
	}
	++stats.arrivals;
	const bool isTimed = (c.planFrame >= 0) && !c.isReinforce;
	const int late = frame - (isTimed ? c.planFrame : arriveFrame);
	if (isTimed) {
		minLate = (timedArrivals == 0) ? late : std::min(minLate, late);
		maxLate = (timedArrivals == 0) ? late : std::max(maxLate, late);
		++timedArrivals;
	}
	circuit->DLOG("SETPIECE arrive%s: a group of %i (%.1f) after %.1f s, %+.1f s from the plan",
			(isTimed && (late > LATE_FRAMES)) ? " late" : "", static_cast<int>(c.task->GetAssignees().size()),
			c.task->GetRallyStrength(), float(frame - startFrame) / FRAMES_PER_SEC, float(late) / FRAMES_PER_SEC);
}

std::string CSetPiece::GetRevertText() const
{
	std::string text;
	char buf[48];
	for (size_t i = 0; i < reverts.size(); ++i) {
		if (reverts[i] > 0) {
			snprintf(buf, sizeof(buf), "%s%i %s", text.empty() ? "" : ", ", reverts[i], REVERT_TEXTS[i]);
			text += buf;
		}
	}
	return text;
}

void CSetPiece::UpdateGo(const SFlags& flags, int frame)
{
	// The fight: some group in contact or walking in, or one waiting for its time; else a stall (a failed plan, as an
	// abandon)
	if (flags.isContact || flags.isApproach || flags.isPending) {
		stallFrame = frame;
	} else if (frame - stallFrame >= cfg.stallFrames) {
		End(EndWhy::STALL, frame);
		return;
	}
	if ((shape.centre.SqDistance2D(startCentre) > SQUARE(LEFT_DIST)) && (!shape.isHome || !IsHeldAt(shape.centre))) {
		End(EndWhy::LEFT, frame);
	}
}

bool CSetPiece::IsWaveStrong(int frame, const IFighterTask* except) const
{
	// The start test (IsStrongEnough) on the committed groups but except, on their view (UpdateTarget's); anti-heavy
	// squads, fleeing and aborting groups add nothing. The strongest: a group that isn't a commander attack
	SPower p;
	const ISquadTask* strongest = nullptr;
	bool isRaid = true;
	for (const auto& kv : commits) {
		const SCommit& c = kv.second;
		if (kv.first == except) {
			continue;
		}
		isRaid &= c.isRaid;
		if (c.isAntiHeavy || (c.task->GetLeader() == nullptr) || c.task->IsFleeing(frame)) {
			continue;  // an aborting one (no leader) has no allowance to judge with
		}
		p.Add(c.task);
		if (!IsCommAttack(c.task) && ((strongest == nullptr) || (GetBase(c.task) > GetBase(strongest)))) {
			strongest = c.task;
		}
	}
	return IsStrongEnough(p.Get(circuit->GetThreatMap()), shape, isRaid, strongest);
}

CSetPiece::SPower CSetPiece::GetCommitPower() const
{
	SPower p;
	for (const auto& kv : commits) {
		if (!kv.second.isAntiHeavy) {
			p.Add(kv.second.task);
		}
	}
	return p;
}

float CSetPiece::UpdateBoosts(int frame)
{
	// P: every committed group (anti-heavy squads add none), one stepping back too: its escape is brief, and an abandon
	// on that dip would rout the rest. The wave: the released groups present and, from the go, the timed ones on their
	// way, so the first one released (the farthest) doesn't judge the target alone; gunships count gunships only
	auto isWave = [frame](const SCommit& c) {
		return c.isPresent || ((c.planFrame >= 0) && !c.task->IsFleeing(frame));
	};
	const CThreatMap* threatMap = circuit->GetThreatMap();
	SPower all, wave, air;
	for (const auto& kv : commits) {
		const SCommit& c = kv.second;
		if (c.isAntiHeavy) {
			continue;
		}
		all.Add(c.task);
		if (isWave(c)) {
			wave.Add(c.task);
			if (c.isGunship) {
				air.Add(c.task);
			}
		}
	}
	for (auto& kv : commits) {
		SCommit& c = kv.second;
		c.boost = 1.f;
		if (c.isAntiHeavy || !c.isReleased) {
			continue;
		}
		SPower p = c.isGunship ? air : wave;
		if (!isWave(c)) {  // always with itself
			p.Add(c.task);
		}
		c.boost = std::max(p.Get(threatMap) / std::max(c.task->GetSafeThreat(), 1e-3f), 1.f);
	}
	return all.Get(threatMap);
}

void CSetPiece::Release(SCommit& c, int frame)
{
	c.isReleased = true;
	ForceUpdate(c.task, frame);
}

int CSetPiece::GetWalkFrames(const SCommit& c, const AIFloat3& from) const
{
	return static_cast<int>(GetContactSec(shape, c.task->GetLeader(), from, GetPace(c.task)) * FRAMES_PER_SEC);
}

int CSetPiece::GetBackFrames(const SCommit& c, int frame) const
{
	if (c.isAtPoint) {
		return 0;
	}
	return static_cast<int>(c.task->GetLeader()->GetPos(frame).distance2D(c.point) / GetPace(c.task) * FRAMES_PER_SEC);
}

void CSetPiece::Time(int frame)
{
	// Each group's walk to contact from where it stands (its route, at its pace): all arrive after the longest + 1 s,
	// ground raid groups 2 s after the rest of the ground wave (if any), gunships 3 s after it (if any); till its time
	// each waits where it stands. Not a fleeing one (it isn't on its way: it goes now, untimed)
	int longest = -1;
	int longestAir = -1;
	bool isMain = false;  // a ground group that isn't a raid group: the raid groups come after it
	auto isUntimed = [frame](const SCommit& c) {
		return (c.task->GetLeader() == nullptr) || c.task->IsFleeing(frame);
	};
	for (const auto& kv : commits) {
		const SCommit& c = kv.second;
		if (isUntimed(c)) {
			continue;
		}
		int& slot = c.isGunship ? longestAir : longest;
		slot = std::max(slot, GetWalkFrames(c, c.task->GetLeader()->GetPos(frame)));
		isMain |= !c.isGunship && !c.isRaid;
	}
	arriveFrame = frame + std::max(longest, (longest < 0) ? longestAir : 0) + ARRIVE_SLACK;
	raidLag = isMain ? RAID_LAG : 0;
	airLag = (longest < 0) ? 0 : GUNSHIP_LAG;
	isMainOn = isMain;
	isGroundOn = (longest >= 0);
	for (auto& kv : commits) {
		SCommit& c = kv.second;
		c.isFollow = IsToFollow(c);  // a fleeing one too: back from its flee, it waits for the ones ahead
		if (isUntimed(c)) {
			c.planFrame = -1;
			c.releaseFrame = frame;
			if (!c.isReleased && !c.isFollow) {
				Release(c, frame);
			}
			continue;
		}
		TimeGroup(c, GetWaveArrive(c), GetWalkFrames(c, c.task->GetLeader()->GetPos(frame)), frame);
	}
	UpdateBoosts(frame);  // the wave counts from now
}

void CSetPiece::TimeGroup(SCommit& c, int plan, int walk, int frame)
{
	c.point = c.task->GetLeader()->GetPos(frame);
	c.isAtPoint = true;
	c.planFrame = plan;
	c.releaseFrame = plan - walk;
	c.holdFrames = walk;  // the ring's (Close)
	c.shiftFrame = -1;
	if ((c.releaseFrame <= frame) && !c.isReleased && !c.isFollow) {
		Release(c, frame);
	}
}

bool CSetPiece::IsToFollow(const SCommit& c) const
{
	return c.isGunship ? ((groundArriveFrame < 0) && isGroundOn)
			: (c.isRaid && (mainArriveFrame < 0) && isMainOn);
}

void CSetPiece::UpdateFollow(int frame)
{
	// Raid groups follow the main ground wave, and gunships the ground wave: the main wave's walk errs (regroups,
	// formation), and by the clock alone the fast ones ran in first and died alone. Held at their points (IsWaiting)
	// till a group ahead of them makes contact, then in on their own walk, as reinforcements (no ring, slip or early
	// contact: the fight is on). By their clock once no group ahead of them is on its way, or FOLLOW_WAIT past their
	// part of the plan
	isMainOn = isGroundOn = false;
	for (const auto& kv : commits) {
		const SCommit& c = kv.second;
		if (!c.isGunship && (c.arriveFrame < 0) && (c.task->GetLeader() != nullptr)) {
			isGroundOn = true;
			isMainOn |= !c.isRaid;
		}
	}
	int sent = 0;
	for (auto& kv : commits) {
		SCommit& c = kv.second;
		if (!c.isFollow) {
			continue;
		}
		const bool isAheadIn = c.isGunship ? (groundArriveFrame >= 0) : (mainArriveFrame >= 0);
		CCircuitUnit* lead = c.task->GetLeader();
		if (isAheadIn) {
			c.isFollow = false;
			if ((lead != nullptr) && (c.arriveFrame < 0)) {
				c.isReinforce = true;
				c.planFrame = frame + GetWalkFrames(c, lead->GetPos(frame));
				c.releaseFrame = frame;
				++sent;
			}
		} else if (!IsToFollow(c) || (frame >= GetWaveArrive(c) + FOLLOW_WAIT)) {
			c.isFollow = false;  // by its clock now (Close)
		}
	}
	if (sent > 0) {
		stats.follows += sent;
		circuit->DLOG("SETPIECE follow: %i held groups go in behind the first contact, %.1f s from the plan", sent,
				float(frame - arriveFrame) / FRAMES_PER_SEC);
	}
}

bool CSetPiece::StepBack(SCommit& c, int frame)
{
	// Out of the target's reach on its side (its front BACK_CLEAR past every member's range, no nearer than it stands;
	// FindPoint, wide), to come back in at its time, no sooner than its walk back + STEP_PAUSE (its later arrival then
	// moves the wave's plan: Retime). It fights nothing on the way (IsSteppingBack). Up to MAX_STEPS
	if (c.steps >= MAX_STEPS) {
		return false;
	}
	ISquadTask* task = c.task;
	CCircuitUnit* lead = task->GetLeader();
	const AIFloat3& pos = lead->GetPos(frame);
	const float dist = std::max(pos.distance2D(shape.centre), 1.f);
	const float clear = GetClearDist(shape, (pos.x - shape.centre.x) / dist, (pos.z - shape.centre.z) / dist,
			BACK_CLEAR + GetGroupRadius(task->GetAssignees().size()));
	const AIFloat3 point = FindPoint(task, pos, std::max(clear, dist), true);
	if (!utils::is_valid(point)) {
		return false;
	}
	++c.steps;
	++steps;
	++stats.steps;
	stats.homeSteps += shape.isHome ? 1 : 0;
	c.stepFrame = frame;
	c.point = point;
	c.isAtPoint = false;
	c.isReleased = false;
	c.isGated = false;  // back to the gate after (Gate)
	c.releaseFrame = std::max(c.planFrame - GetWalkFrames(c, c.point), frame + GetBackFrames(c, frame) + STEP_PAUSE);
	ForceUpdate(task, frame);  // it turns back now
	circuit->DLOG("SETPIECE step back: a group of %i (%.1f) in contact %.1f s early, back to (%.0f, %.0f) to come in"
			" with the rest", static_cast<int>(task->GetAssignees().size()), task->GetRallyStrength(),
			float(c.planFrame - frame) / FRAMES_PER_SEC, point.x, point.z);
	return true;
}

void CSetPiece::Retime(int frame)
{
	// A timed group that can't make its planned arrival even if it goes now (its route from where it stands; one
	// stepping back: from its point, after its walk there), by the slip margin, moves the whole wave's plan back by its
	// delay: the others wait longer (Close stops the ones on their way now early), and a reinforcement the plan now
	// comes after is timed into it. Up to MAX_SLIP in all and MAX_GROUP_SLIP for any one group, then a late group is
	// just late; one past its share by STUCK_FRAMES is let go while the rest still pass the start test. After the go
	// (or a rush), none
	if (goFrame >= 0) {
		return;
	}
	int slip = 0;
	const IFighterTask* worst = nullptr;
	for (const auto& kv : commits) {
		const SCommit& c = kv.second;
		if (!IsTimed(c, frame) || c.isFollow || c.isGated) {
			continue;  // a held one is not late: it waits for the ones ahead of it, or for the go
		}
		const bool isBack = !c.isReleased && IsSteppingBack(c, frame);
		const int walk = GetWalkFrames(c, isBack ? c.point : c.task->GetLeader()->GetPos(frame));
		const int late = frame + (isBack ? GetBackFrames(c, frame) : 0) + walk - c.planFrame;
		if ((late > slip) && (late >= GetSlipMargin(walk))) {
			slip = late;
			worst = kv.first;
		}
	}
	if (worst == nullptr) {
		return;
	}
	SCommit& w = commits.find(worst)->second;
	const int worstSize = static_cast<int>(w.task->GetAssignees().size());  // copied: a revert below erases it
	const float worstStrength = w.task->GetRallyStrength();
	const int budget = std::min(MAX_SLIP - slipFrames, MAX_GROUP_SLIP - w.slipFrames);
	if ((slip > budget + STUCK_FRAMES) && IsWaveStrong(frame, worst)) {
		circuit->DLOG("SETPIECE slip: a group of %i (%.1f) %.1f s behind the plan, stuck past its share (%.0f s, %.0f s in"
				" all): let go, the rest keep their time", worstSize, worstStrength, float(slip) / FRAMES_PER_SEC,
				float(MAX_GROUP_SLIP) / FRAMES_PER_SEC, float(MAX_SLIP) / FRAMES_PER_SEC);
		Revert(worst, RevertWhy::LATE, frame);
		return;
	}
	slip = std::min(slip, budget);
	if (slip <= 0) {
		return;  // the cap is used: it arrives late
	}
	slipFrames += slip;
	w.slipFrames += slip;
	arriveFrame += slip;
	++stats.slips;
	int timedIn = 0;
	for (auto& kv : commits) {
		SCommit& c = kv.second;
		if (IsTimed(c, frame)) {
			c.planFrame += slip;
		} else if (c.isReinforce && (c.planFrame >= 0) && (c.arriveFrame < 0) && (firstArriveFrame < 0)
			&& (c.task->GetLeader() != nullptr) && (c.planFrame < GetWaveArrive(c)))
		{
			c.isReinforce = false;  // the plan comes after it now: it waits for the wave (Close stops it on its way)
			c.planFrame = GetWaveArrive(c);
			++timedIn;
		}
	}
	circuit->DLOG("SETPIECE slip: a group of %i (%.1f) %.1f s behind the plan, the wave waits for it, arrival in %.1f s"
			" (%i reinforcements timed in)", worstSize, worstStrength, float(slip) / FRAMES_PER_SEC,
			float(arriveFrame - frame) / FRAMES_PER_SEC, timedIn);
	SetLabel();
}

void CSetPiece::Close(int frame)
{
	// The closing ring: each timed group holds its time to contact at the plan's clock (its planned contact - now) or
	// its hold, the less. So it keeps its distance, in time, as the target moves, till the clock comes down to it,
	// then it closes with the slowest group. Waiting, it leaves once its walk from where it stands reaches the clock
	// (sooner when the target moved off it), and its point moves when off its hold (ShiftPoint); on its way and early,
	// it stops (StopEarly). Once per SHIFT_FRAMES a group at most; not one stepping back, nor one in contact (at the
	// last update's front), nor one at the gate (Gate), nor any after the go (or a rush)
	if (goFrame >= 0) {
		return;
	}
	for (auto& kv : commits) {
		SCommit& c = kv.second;
		if (!IsTimed(c, frame) || c.isGated || IsSteppingBack(c, frame)
			|| IsInContact(c.task, c.front, members, shape))
		{
			continue;
		}
		int clock = c.planFrame - frame;
		if (!c.isReleased) {
			c.releaseFrame = c.planFrame - GetWalkFrames(c, c.task->GetLeader()->GetPos(frame));
			if (c.isFollow) {
				clock = std::max(clock, c.isGunship ? GUNSHIP_LAG : RAID_LAG);  // held: its lag out, or more
			} else if (c.releaseFrame <= frame) {
				continue;  // its time: it goes (UpdateCommits)
			}
		}
		if ((c.shiftFrame >= 0) && (frame - c.shiftFrame < SHIFT_FRAMES)) {
			continue;
		}
		if (c.isReleased) {
			StopEarly(c, clock, frame);
		} else {
			ShiftPoint(c, clock, frame);
		}
	}
}

void CSetPiece::Gate(int frame)
{
	// The clock only brings the groups near (Close: their walk estimates err by seconds, regroups and formation on the
	// way); the go sends them in together. Before it, a group (not one following: UpdateFollow) whose front is
	// GATE_FRAMES from contact stops there and waits, and on its way again once the target moved GATE_OFF off it. The
	// go once every timed group's front is within GATE_NEAR, or GATE_WAIT past the plan (the slips moved it for the
	// late ones up to their caps: they walk on). Not for one fleeing or stepping back (that first)
	if (goFrame >= 0) {
		return;
	}
	int apart = 0;
	for (auto& kv : commits) {
		SCommit& c = kv.second;
		CCircuitUnit* lead = c.task->GetLeader();
		if (c.isFollow || (lead == nullptr) || (c.arriveFrame >= 0)) {
			continue;
		}
		const int walk = GetWalkFrames(c, c.front);
		if (IsTimed(c, frame) && (walk > GATE_NEAR)) {
			++apart;
		}
		if (c.task->IsFleeing(frame) || IsSteppingBack(c, frame)) {
			continue;
		}
		if (c.isGated) {
			if (walk > GATE_OFF) {
				c.isGated = false;  // on its way again (or, before its time, to its point: Close)
			}
		} else if (walk <= GATE_FRAMES) {
			c.isGated = true;
			c.gateFrame = frame;
			HoldAt(c, lead->GetPos(frame), frame);
		}
	}
	if ((apart == 0) || (frame >= arriveFrame + GATE_WAIT)) {
		Go(apart, frame);
	}
}

void CSetPiece::Go(int apart, int frame)
{
	// Every group goes now (UpdateCommits releases it), the following ones at the first contact ahead of them
	goFrame = frame;
	WakeArty(frame);  // the mobile members too, now
	int gated = 0;
	int waited = 0;
	int groups = 0;
	for (auto& kv : commits) {
		SCommit& c = kv.second;
		if (c.isGated) {
			c.isGated = false;
			++gated;
			waited = std::max(waited, frame - c.gateFrame);
		}
		if (!c.isFollow && (c.task->GetLeader() != nullptr) && (c.arriveFrame < 0)) {
			c.releaseFrame = std::min(c.releaseFrame, frame);
			++groups;
		}
	}
	++stats.goes;
	stats.lateGoes += (apart > 0) ? 1 : 0;
	stats.gateWaitSum += float(waited) / FRAMES_PER_SEC;
	circuit->DLOG("SETPIECE go%s: %i groups go in, %i waited at the gate (up to %.1f s), %.1f s from the plan%s",
			(apart > 0) ? " (late)" : "", groups, gated, float(waited) / FRAMES_PER_SEC,
			float(frame - arriveFrame) / FRAMES_PER_SEC, (apart > 0) ? ", some still on their way" : "");
}

void CSetPiece::StopEarly(SCommit& c, int clock, int frame)
{
	// On its way and early by the slip margin (the target came to it): it waits again where it stands, where safe
	const AIFloat3& pos = c.task->GetLeader()->GetPos(frame);
	const int walk = GetWalkFrames(c, pos);
	if ((walk >= clock - GetSlipMargin(walk)) || !IsSafePoint(c.task, pos)) {
		return;  // on time (late: Retime), or no spot to stop on
	}
	HoldAt(c, pos, frame);
	c.releaseFrame = c.planFrame - walk;
	c.shiftFrame = frame;
	++ring.stops;
	++stats.ringStops;
}

void CSetPiece::HoldAt(SCommit& c, const AIFloat3& pos, int frame)
{
	c.isReleased = false;
	c.point = pos;
	c.isAtPoint = true;
	ForceUpdate(c.task, frame);  // it stops now
}

void CSetPiece::ShiftPoint(SCommit& c, int clock, int frame)
{
	// Its hold: its walk at its timing (HOLD_MIN_FRAMES at least against a target on the move: the ring takes a second
	// or two to answer it), or the clock if less. Its point off its hold by the slip margin (too near: the target came
	// to it; too far: it moved off) moves back or in by the difference (FindPoint). With no point, backing off is left
	// to the contact rules, and moving in it leaves sooner instead
	ISquadTask* task = c.task;
	const int walk = GetWalkFrames(c, c.point);
	const int hold = std::min(clock, shape.isParked ? c.holdFrames : std::max(c.holdFrames, HOLD_MIN_FRAMES));
	const int off = hold - walk;  // frames of walk to add (back) or take off (in)
	const int margin = GetSlipMargin(walk);
	if ((off <= margin) && (off >= -margin)) {
		return;
	}
	c.shiftFrame = frame;  // tried: not again for SHIFT_FRAMES, either way
	const float dist = c.point.distance2D(shape.centre) + float(off) / FRAMES_PER_SEC * GetPace(task);
	const AIFloat3 point = FindPoint(task, c.point, std::max(dist, 0.f), false);
	if (!utils::is_valid(point)) {
		return;
	}
	const float moved = point.distance2D(c.point);
	c.point = point;
	c.isAtPoint = false;
	ForceUpdate(task, frame);
	if (off > 0) {
		++ring.backs;
		++stats.ringBacks;
		circuit->DLOG("SETPIECE ring: a group of %i (%.1f) back %.0f elmos, the target %.1f s nearer than its hold",
				static_cast<int>(task->GetAssignees().size()), task->GetRallyStrength(), moved,
				float(off) / FRAMES_PER_SEC);
	} else {
		++ring.ins;
		++stats.ringIns;
	}
}

void CSetPiece::Join(int frame)
{
	// A group that has become a candidate since the start (MakeCandidate's tests, a commander through the commander
	// attack's gates, its own pick not pulling it away) joins, once per run; with enough_ratio, only while P is under
	// enough, nearest first. One that can make the planned arrival within the slip margin, before the go,
	// is timed into the ring where it stands; else it walks straight in as a reinforcement on its own
	// walk (in the wave on its way, GetBoost), rather than move the plan back for all. One in contact with the target
	// before the go is left alone (a fight on pulls groups apart, as at the start); after that it joins
	// where it stands. A candidate on straight-line times asks for its maps and joins once they are ready. A raid-only
	// wave takes raid groups and scouts only (another would put it on the plain view, which it wasn't judged on), and a
	// rush's own answer (isFirst: a commander, a solo hunter), its view kept
	const float enough = GetEnough(shape, isRaidOnly);
	const CThreatMap* threatMap = circuit->GetThreatMap();
	SPower p = GetCommitPower();
	if ((enough > 0.f) && (p.Get(threatMap) >= enough)) {
		return;  // enough in: the rest stay free
	}
	static std::vector<SCandidate> joins;  // NOTE: micro-opt
	static std::vector<CCircuitUnit*> unrouted;
	joins.clear();
	unrouted.clear();
	ForEachCandidate(members, shape, frame, [&](bool isContact, bool, const SCandidate* c) {
		if ((c == nullptr) || (isContact && (goFrame < 0)) || (isRaidOnly && !IsRaid(*c) && !c->isFirst)
			|| ((c->task != nullptr) && !c->isAntiHeavy && IsOutsidePick(c->task)
				&& IsPulledAway(c->task, c->lead, GetOutside(c->task, c->lead, frame))))
		{
			return true;
		}
		if (c->isRouted) {
			joins.push_back(*c);
		} else {
			unrouted.push_back(c->lead);
		}
		return true;
	});
	if (!unrouted.empty()) {
		RefreshRoutes(shape.centre, unrouted, frame);
	}
	std::stable_sort(joins.begin(), joins.end(), IsTakenBefore);
	for (const SCandidate& cand : joins) {
		if ((enough > 0.f) && (p.Get(threatMap) >= enough)) {
			break;
		}
		ISquadTask* task = Commit(cand, frame);
		if (task == nullptr) {
			continue;
		}
		lateJoins.insert(task);
		SCommit& c = commits[task];
		if (!c.isAntiHeavy) {
			p.Add(task);
		}
		const int walk = GetWalkFrames(c, cand.lead->GetPos(frame));
		const int plan = GetWaveArrive(c);
		c.isReinforce = (goFrame >= 0) || (frame + walk > plan + GetSlipMargin(walk));
		c.isFollow = IsToFollow(c);
		TimeGroup(c, c.isReinforce ? (frame + walk) : plan, walk, frame);
		++stats.lateJoins;
		circuit->DLOG("SETPIECE join: a group of %i (%.1f), %s, contact in %.1f s",
				static_cast<int>(task->GetAssignees().size()), task->GetRallyStrength(),
				c.isReinforce ? "a reinforcement (it can't make the plan)" : "timed into the ring",
				float(walk) / FRAMES_PER_SEC);
	}
}

void CSetPiece::Rush(SCommit& chased, float allBase, int frame)
{
	// A big group caught early: every group goes now, each on its own walk (it stays in the wave: GetBoost), and the
	// ring and the slips stop
	isRushed = true;
	goFrame = frame;  // no gate now
	WakeArty(frame);
	++stats.rushes;
	chased.isFollow = false;  // the rest still wait for the ones ahead of them (UpdateFollow)
	int released = 0;
	for (auto& kv : commits) {
		SCommit& c = kv.second;
		CCircuitUnit* lead = c.task->GetLeader();
		if (lead == nullptr) {
			continue;
		}
		if ((c.planFrame >= 0) && (c.arriveFrame < 0)) {
			c.planFrame = frame + GetWalkFrames(c, lead->GetPos(frame));
		}
		c.isGated = false;
		c.releaseFrame = frame;
		if (!c.isReleased && !c.isFollow) {
			Release(c, frame);
			released += (&c != &chased) ? 1 : 0;
		}
	}
	circuit->DLOG("SETPIECE rush: a group of %i (%.1f, %.0f%% of P) caught early in contact, every group goes now (%i"
			" more released)", static_cast<int>(chased.task->GetAssignees().size()), chased.task->GetRallyStrength(),
			100.f * GetBase(chased.task) / std::max(allBase, 1e-3f), released);
	SetLabel();
}

void CSetPiece::Revert(const IFighterTask* task, RevertWhy why, int frame)
{
	static_assert(sizeof(REVERT_NAMES) / sizeof(REVERT_NAMES[0]) == static_cast<size_t>(RevertWhy::COUNT),
			"a name per RevertWhy");
	static_assert(sizeof(REVERT_TEXTS) / sizeof(REVERT_TEXTS[0]) == static_cast<size_t>(RevertWhy::COUNT),
			"a text per RevertWhy");
	auto it = commits.find(task);
	if (it == commits.end()) {
		return;
	}
	ISquadTask* group = it->second.task;
	circuit->DLOG("SETPIECE revert (%s): a group of %i (%.1f)", REVERT_NAMES[static_cast<size_t>(why)],
			static_cast<int>(group->GetAssignees().size()), group->GetRallyStrength());
	++reverts[static_cast<size_t>(why)];
	lateJoins.insert(task);  // let go: it doesn't join again this run (Join)
	commits.erase(it);
	LetGo(group, frame);
}

void CSetPiece::OnClusterLend(const IFighterTask* task, int frame)
{
	auto it = commits.find(task);
	if ((it != commits.end()) && !it->second.isReleased) {
		Revert(task, RevertWhy::CLUSTER, frame);
	}
}

bool CSetPiece::IsReleasedOnTarget(const IFighterTask* task) const
{
	if (commits.empty()) {
		return false;
	}
	auto it = commits.find(task);
	return (it != commits.end()) && it->second.isReleased;
}

void CSetPiece::LetGo(ISquadTask* task, int frame)
{
	CAttackTask* attack = GetCommAttack(task);
	if (attack != nullptr) {
		attack->EndComm(CommEnd::SET_PIECE);  // the commander back to its jobs (at its next update)
	}
	ForceUpdate(task, frame);
}

CSetPiece::EndWhy CSetPiece::GetClearedWhy() const
{
	return (killThreat >= SHARE * startThreat) ? EndWhy::CLEARED : EndWhy::LOST;
}

void CSetPiece::End(EndWhy why, int frame)
{
	static_assert(sizeof(END_NAMES) / sizeof(END_NAMES[0]) == static_cast<size_t>(EndWhy::COUNT), "END_NAMES");
	// Its members on cooldown: cooldown_sec, doubled after each abandon, stall or riot end in a row on this target (up
	// to 4x, away 8x), reset by a clear. This target's streak: the cooldown (or history) with half its threat. A riot
	// out of sight at the start would bring raid groups back to it each cooldown
	const bool isClear = (why == EndWhy::CLEARED);  // it resets the streak
	const bool isAbandon = (why == EndWhy::ABANDON) || (why == EndWhy::STALL) || (why == EndWhy::RIOT);
	float threat = 0.f;
	for (const auto& kv : seenThreats) {
		threat += kv.second;
	}
	int streak = 0;
	for (auto it = cooldowns.begin(); it != cooldowns.end(); ++it) {
		if (GetSharedThreat(it->threats, seenThreats, [](float t) { return t; }) >= SHARE * threat) {
			streak = it->streak;
			cooldowns.erase(it);
			break;
		}
	}
	if (isClear) {
		streak = 0;
	}
	const int cooldown = cfg.cooldownFrames << streak;
	if (isAbandon) {
		streak = std::min(streak + 1, shape.isHome ? MAX_STREAK : MAX_AWAY_STREAK);
	}
	cooldowns.push_back({std::move(seenThreats), frame + cooldown, streak});
	seenThreats.clear();
	++(isClear ? stats.kills : isAbandon ? stats.abandons : stats.others);
	const float spread = float(maxLate - minLate) / FRAMES_PER_SEC;  // off each group's own plan
	if (timedArrivals > 1) {
		++stats.spreads;
		stats.spreadSum += spread;
		stats.spreadMax = std::max(stats.spreadMax, spread);
	}
	char spreadText[80] = "";
	int len = 0;
	if (timedArrivals > 1) {
		len = snprintf(spreadText, sizeof(spreadText), ", arrival spread %.1f s", spread);
	}
	if (slipFrames > 0) {
		snprintf(spreadText + len, sizeof(spreadText) - len, ", plan moved back %.0f s",
				float(slipFrames) / FRAMES_PER_SEC);
	}
	circuit->DLOG("SETPIECE end (%s) after %.1f s: %i groups left, %i members left (P %.1f vs T %.1f, %.1f of it from"
			" %i enemies around it; at the start P %.1f vs T %.1f, %.1f around), %i killed (%.0f of %.0f threat)%s;"
			" ring: %i back, %i in, %i stopped%s; %i step backs%s; %i of our buildings lost to it (%i before any"
			" arrival); cooldown %.0f s", END_NAMES[static_cast<size_t>(why)], float(frame - startFrame) / FRAMES_PER_SEC,
			static_cast<int>(commits.size()), static_cast<int>(members.size()), lastPower, shape.GetDanger(isRaidOnly),
			shape.GetOutside(isRaidOnly), shape.outsideCount, startPower, startDanger, startOutside, kills, killThreat,
			startThreat, spreadText, ring.backs, ring.ins, ring.stops, isRushed ? ", rushed" : "", steps,
			shape.isHome ? " (our ground)" : "", buildingsLost, buildingsLostWaiting, float(cooldown) / FRAMES_PER_SEC);
	if (cfg.isChat && IsLive()) {
		ChatEnd(why, frame);
	}
	// Its groups decide again at once; its commanders go back to their jobs
	for (const auto& kv : commits) {
		LetGo(kv.second.task, frame);
	}
	commits.clear();
	WakeArty(frame);  // its own decisions again
	arties.clear();
	members.clear();
	firstIds.clear();
	lateJoins.clear();
	isRunning = false;
	ClearLabel();
}

void CSetPiece::ChatEnd(EndWhy why, int frame) const
{
	// Public chat, as the AI's other reports ("/say": Game_sendTextMessage only runs "/" commands). The engine sends it
	// as the player hosting the AI, so the text says whose it is. It cuts a message at CHAT_LEN: the outcome, then the
	// numbers, then (no groups) what its groups were doing, each a message of its own
	char text[96];
	std::string detail;
	switch (why) {
		case EndWhy::CLEARED: {
			snprintf(text, sizeof(text), "success, the target is cleared");
		} break;
		case EndWhy::LOST: {
			snprintf(text, sizeof(text), "ended, the target was lost from sight or is gone");
		} break;
		case EndWhy::ABANDON: {
			snprintf(text, sizeof(text), "aborted, our power fell under %.2gx the threat", cfg.abandonRatio);
		} break;
		case EndWhy::STALL: {
			snprintf(text, sizeof(text), "aborted, it stalled (no fight for %.0f s)", float(cfg.stallFrames) / FRAMES_PER_SEC);
		} break;
		case EndWhy::LEFT: {
			snprintf(text, sizeof(text), "aborted, the target moved away");
		} break;
		case EndWhy::NO_GROUPS: {
			snprintf(text, sizeof(text), "aborted, all its groups were let go or lost");
			detail = GetRevertText();
		} break;
		case EndWhy::RIOT: {
			snprintf(text, sizeof(text), "aborted, a riot unit is in the target (raid groups only)");
		} break;
		default: {
			snprintf(text, sizeof(text), "ended (%s)", END_NAMES[static_cast<size_t>(why)]);
		} break;
	}
	const int teamId = circuit->GetTeamId();
	auto say = [this](const char* line) {
		char msg[CHAT_LEN + 8];
		snprintf(msg, sizeof(msg), "/say %.*s", CHAT_LEN, line);
		circuit->GetGame()->SendTextMessage(msg, 0);
	};
	char line[256];
	snprintf(line, sizeof(line), "<CircuitAI> Team %i set piece attack: %s", teamId, text);
	say(line);
	snprintf(line, sizeof(line), "<CircuitAI> Team %i: power %.0f (start %.0f) vs threat %.0f (start %.0f; %.0f of it"
			" around the target), %i killed, %.0f s", teamId, lastPower, startPower, shape.GetDanger(isRaidOnly),
			startDanger, shape.GetOutside(isRaidOnly), kills, float(frame - startFrame) / FRAMES_PER_SEC);
	say(line);
	if (!detail.empty()) {
		snprintf(line, sizeof(line), "<CircuitAI> Team %i: %s", teamId, detail.c_str());
		say(line);
	}
}

bool CSetPiece::IsInContact(const ISquadTask* task, const AIFloat3& front, const Members& list, const SShape& s) const
{
	// Not our reach of it: a waiting group's task doesn't target members out of theirs (IsHeldFire), and opens no fight
	const CEnemyInfo* target = (task != nullptr) ? task->GetTarget() : nullptr;
	return ((target != nullptr) && (list.find(target->GetId()) != list.end()) && task->IsFighting())
			|| IsInMemberReach(s, front, CONTACT_SLACK);
}

CSetPiece::SOutside CSetPiece::GetOutside(const ISquadTask* task, CCircuitUnit* lead, int frame) const
{
	// One pass over the armed enemies that aren't the target's (seen; a weapon's reach needs a known type): their
	// threat within its leader's range + PICK_REACH (IsPulledAway), and whether one's weapons reach the group
	// (SGroupReach; its hold: GetHoldMod)
	SOutside o;
	const AIFloat3& pos = lead->GetPos(frame);
	const float sqPick = SQUARE(lead->GetCircuitDef()->GetMaxRange() + PICK_REACH);
	const SGroupReach reach(task, lead->GetCircuitDef()->IsAbleToFly());
	for (const auto& kv : circuit->GetEnemyInfos()) {
		const CEnemyInfo* e = kv.second;
		if (e->IsHidden() || (e->GetThreat() <= 0.f)) {
			continue;
		}
		const float sqDist = pos.SqDistance2D(e->GetPos());
		const bool isPick = (sqDist < sqPick);
		const bool isReach = !o.isInReach && reach.IsIn(e->GetCircuitDef(), sqDist);
		if ((!isPick && !isReach) || IsMember(kv.first)) {
			continue;  // the members lookup last: most enemies are far
		}
		if (isPick) {
			o.threat += e->GetThreat();
		}
		o.isInReach |= isReach;
	}
	return o;
}

bool CSetPiece::IsOutsidePick(const ISquadTask* task) const
{
	const CEnemyInfo* target = task->GetTarget();
	return (target != nullptr) && !IsMember(target->GetId()) && (target->GetThreat() > 0.f);
}

bool CSetPiece::IsPulledAway(const ISquadTask* task, CCircuitUnit* lead, const SOutside& o) const
{
	// Its pick: an armed enemy outside the target. In passing while the armed enemies outside it around the group
	// (o's; the pick itself wherever it is) stay under pass_share of its strength
	if (!IsOutsidePick(task)) {
		return false;
	}
	const CEnemyInfo* target = task->GetTarget();
	const float sqReach = SQUARE(lead->GetCircuitDef()->GetMaxRange() + PICK_REACH);
	const bool isNear = (lead->GetPos(circuit->GetLastFrame()).SqDistance2D(target->GetPos()) < sqReach);
	return (isNear ? 0.f : target->GetThreat()) + o.threat >= cfg.passShare * GetBase(task);
}

float CSetPiece::GetWaitHoldMod(const IFighterTask* task) const
{
	const SCommit* c = FindCommit(task);
	if ((c == nullptr) || !c->isHold || !IsWaiting(*c, circuit->GetLastFrame())) {
		return 1.f;
	}
	return std::max(lastPower / std::max(c->task->GetSafeThreat(), 1e-3f), 1.f);
}

float CSetPiece::GetGoBoost(const IFighterTask* task, const AIFloat3& pos) const
{
	const SCommit* c = FindCommit(task);
	if ((c == nullptr) || (c->boost <= 1.f)) {
		return 1.f;
	}
	return shape.IsInZone(pos, c->isPresent ? RADIUS_MARGIN : 0.f) ? c->boost : 1.f;
}

void CSetPiece::SetLabel()
{
	ClearLabel();
	if (cfg.isLabel) {
		// The engine sends an AI's map points as the player hosting it (a spectator: white), so the text says whose it
		// is: our team's number, in its colour (a colour code; no byte 0, which would end the text)
		const int teamId = circuit->GetTeamId();
		const springai::AIColor color = circuit->GetGame()->GetTeamColor(teamId);
		auto code = [](unsigned char c) { return static_cast<char>(std::max<unsigned char>(c, 1)); };
		// The arrival as game time (the clock's), so it reads right later too
		const int sec = arriveFrame / FRAMES_PER_SEC;
		char text[160];
		snprintf(text, sizeof(text), "\xFF%c%c%cTeam %i: set piece attack. Power: %.0f. Threat: %.0f. Estimated arrival:"
				" %i:%02i", code(color.r), code(color.g), code(color.b), teamId, startPower, shape.GetDanger(isRaidOnly),
				sec / 60, sec % 60);
		labelPos = shape.centre;
		circuit->GetDrawer()->AddPoint(labelPos, text);
	}
}

void CSetPiece::ClearLabel()
{
	if (utils::is_valid(labelPos)) {
		circuit->GetDrawer()->DeletePointsAndLines(labelPos);
		labelPos = -RgtVector;
	}
}

void CSetPiece::LogMinute()
{
	if ((stats.starts == 0) && (stats.contactSkips == 0) && !isRunning) {
		return;
	}
	circuit->DLOG("SETPIECE minute: %i starts; ends: %i cleared, %i abandoned, %i other; %i arrivals, %i step backs (%i"
			" on our ground), %i slips; ring: %i back, %i in, %i stopped; %i goes (%i late, gate wait %.1f s average);"
			" %i rushes; %i late joins; %i held and sent in behind the first contact; %i artillery joined (%i left: no"
			" firing spot); %i of our buildings lost to targets; arrival spread %.1f s average, %.1f s max over %i; %i"
			" target-seconds skipped (one of ours in contact), %i for a riot (raid groups only); min_threat %.1f%s",
			stats.starts,
			stats.kills, stats.abandons, stats.others, stats.arrivals, stats.steps, stats.homeSteps, stats.slips,
			stats.ringBacks, stats.ringIns, stats.ringStops, stats.goes, stats.lateGoes,
			(stats.goes > 0) ? stats.gateWaitSum / stats.goes : 0.f, stats.rushes, stats.lateJoins, stats.follows,
			stats.arties, stats.artyLeaves, stats.buildingsLost,
			(stats.spreads > 0) ? stats.spreadSum / stats.spreads : 0.f, stats.spreadMax, stats.spreads,
			stats.contactSkips, stats.riotSkips, GetMinThreat(circuit->GetLastFrame()),
			isRunning ? "; one running" : "");
	stats = SStats();
}

} // namespace circuit
