/*
 * SetPiece.cpp
 *
 *  Created on: Nov 28, 2026
 *      Author: Claude
 */

#include "module/SetPiece.h"
#include "module/BuilderManager.h"
#include "module/MilitaryManager.h"
#include "module/RaidDefence.h"
#include "module/TurretPicker.h"
#include "map/ThreatMap.h"
#include "setup/SetupManager.h"
#include "task/fighter/AttackTask.h"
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
#include <cstring>
#include <numeric>
#include <string>

namespace circuit {

using namespace springai;

static constexpr int SEEN_FRAMES = FRAMES_PER_SEC * 10;  // a mobile counts seen this recently; members drop out after
static constexpr size_t MAX_BLOBS = 8;
static constexpr float MERGE_DIST = 800.f;  // blobs with seeds this close are one target
static constexpr float JOIN_DIST = 800.f;  // T counts the armed enemies this near the centre, afresh each second
static constexpr int ABANDON_GRACE = FRAMES_PER_SEC * 3;  // P under abandon_ratio x T this long abandons
static constexpr float SHARE = 0.5f;  // the same target as a cooldown (or a raid incident) from this share on; half of T
static constexpr float STAGE_MARGIN = 300.f;  // the staging distance off the target's edge: its range + this (stage_dist at most)
static constexpr float STAGE_HOLD = 250.f;  // a group nearer waits where it stands, its front out of every member's range
                                            // + this (an idle enemy on manoeuvre chases to its range + 200)
static constexpr float STAGE_APART = 300.f;  // the groups' staging points this far apart, where they can be
static constexpr float TURRET_MARGIN = 200.f;  // staging points and holds out of the outside turrets' range + this ...
static constexpr float STAGE_REACH = 2000.f;  // ... those within this past the target's reach
static constexpr float STAGE_WALK_MOD = 2.f;  // a staged set piece not gone by this x the slowest walk ...
static constexpr int STAGE_SLACK = FRAMES_PER_SEC * 15;  // ... + this is abandoned (paths run past the straight line,
                                                         // regroups and fights on the way)
static constexpr int CHAT_LEN = 127;  // the engine cuts a chat message there (ChatMessage's MAX_MSG_SIZE)
static constexpr float GROUP_PER_UNIT = 40.f;  // a gathered group's radius: this x the root of its size
static constexpr float STAGED_DIST = 200.f;  // a group this near its point has staged (a big one: 1.5x its radius) ...
static constexpr float STAGED_RADIUS_MOD = 1.5f;  // ... and stays staged till twice that away (jostled off it, it still is)
static constexpr float PARKED_DIST = 200.f;  // a target that moves less than this ...
static constexpr int PARKED_FRAMES = FRAMES_PER_SEC * 5;  // ... in this long is parked
static constexpr float RESTAGE_DIST = 300.f;  // staging: the target's centre this far from where the points were made
static constexpr float RESTAGE_KEEP = 600.f;  // ... a staged group keeps its point within the staging distance + this
static constexpr float LEFT_DIST = 1500.f;  // it ends once this far from its start (one on our ground: and off it)
static constexpr float MIN_RADIUS = 800.f;  // R from the target's edge: at least this ...
static constexpr float RADIUS_MARGIN = 250.f;  // ... and its range + this; a present group keeps R + this
static constexpr int ARRIVE_SLACK = FRAMES_PER_SEC;  // the planned arrival: after the longest walk + this
static constexpr int RAID_LAG = FRAMES_PER_SEC * 2;  // ground raid groups (raiders, scouts) this long after the rest
static constexpr int GUNSHIP_LAG = FRAMES_PER_SEC * 3;  // gunships arrive this long after the ground wave
static constexpr int LATE_FRAMES = FRAMES_PER_SEC * 5;  // an arrival this late is logged as late
static constexpr int EARLY_FRAMES = FRAMES_PER_SEC * 3;  // a contact this long before its plan, none there yet: early
static constexpr int MAX_STEPS = 2;  // step backs per group (early contacts); at the next one it is caught
static constexpr int STEP_PAUSE = FRAMES_PER_SEC * 2;  // a group stepping back waits at least this at its new point
static constexpr int STEP_GRACE = FRAMES_PER_SEC * 10;  // its contacts on the way back don't count, up to this long ...
static constexpr int STEP_ESCAPE = FRAMES_PER_SEC * 3;  // ... but one still on it this long in: it can't get away
static constexpr int SLIP_FRAMES = FRAMES_PER_SEC * 3;  // a timed group this far behind the plan ...
static constexpr float SLIP_SHARE = 0.15f;  // ... or this share of its walk left, the longer, moves the wave's plan ...
static constexpr int MAX_SLIP = FRAMES_PER_SEC * 30;  // ... by its delay, up to this in all
static constexpr int STUCK_FRAMES = FRAMES_PER_SEC * 10;  // past that by this more: it is let go (if the rest pass)
static constexpr int HOLD_MIN_FRAMES = FRAMES_PER_SEC * 8;  // the ring: a waiting group holds this far (its walk) from
                                                            // contact at least ...
static constexpr int SHIFT_FRAMES = FRAMES_PER_SEC * 3;  // ... and moves its point (or stops on its way) once per this
static constexpr float CONTACT_SLACK = 100.f;  // contact: a member's range + this off a group's front
static constexpr float PICK_REACH = 200.f;  // the outside enemies around a group: within its range + this
static constexpr float APPROACH_DIST = 16.f;  // a released group this much nearer than a second ago approaches
static constexpr int ROUTE_FRAMES = FRAMES_PER_SEC * 5;  // a target's travel maps are made again this often ...
static constexpr float ROUTE_MOVE = 200.f;  // ... or once its centre moved this far
static constexpr float ROUTE_DIST = 500.f;  // a map made this near a target's centre is its
static constexpr int ROUTE_KEEP = FRAMES_PER_SEC * 10;  // a target's maps unused this long are dropped
static constexpr size_t MAX_ROUTES = 4;  // targets with maps at once (each map is a whole-map cost map)
static constexpr int COOLDOWN_HISTORY = FRAMES_PER_SEC * 300;  // an ended cooldown is kept this long for its streak
static constexpr int MAX_STREAK = 2;  // the cooldown doubles up to 4x ...
static constexpr int MAX_AWAY_STREAK = 3;  // ... an away target's up to 8x

// The commander attack a committed task is, while its commander is in it
static CAttackTask* GetCommAttack(ISquadTask* task)
{
	if (task->GetFightType() != IFighterTask::FightType::ATTACK) {
		return nullptr;
	}
	CAttackTask* attack = static_cast<CAttackTask*>(task);
	return (attack->GetComm() != nullptr) ? attack : nullptr;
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

// Its next decision now, not at its next update
static void ForceUpdate(ISquadTask* task, int frame)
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

template<typename F>
void CSetPiece::ForEachJoiner(int frame, F&& fn) const
{
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	for (IFighterTask::FightType type : {IFighterTask::FightType::ATTACK, IFighterTask::FightType::RAID,
		IFighterTask::FightType::AH})
	{
		for (IFighterTask* t : militaryMgr->GetTasks(type)) {
			ISquadTask* task = static_cast<ISquadTask*>(t);
			if (!task->IsDead() && (task->GetLeader() != nullptr)) {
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
	if (phase == Phase::OFF) {
		Scan(frame, false);
	} else {
		UpdateTarget(frame);
		if (phase != Phase::OFF) {
			UpdateGroups(frame);
		}
		if ((phase == Phase::STAGE) && !shape.isHome && IsLive()) {
			Scan(frame, true);  // an away one still staging gives way to a home target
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
	return ((c != nullptr) && IsWaiting(*c, circuit->GetLastFrame())) ? c->stage : AIFloat3(-RgtVector);
}

bool CSetPiece::IsSteppingBack(const IFighterTask* task) const
{
	const SCommit* c = FindCommit(task);
	return (c != nullptr) && IsSteppingBack(*c, circuit->GetLastFrame());
}

bool CSetPiece::IsHeldFire(const IFighterTask* task, const CEnemyInfo* enemy) const
{
	// A member whose weapons don't reach its front (+ slack: IsInContact's measure), while it waits
	auto mit = members.find(enemy->GetId());
	if (mit == members.end()) {
		return false;
	}
	const SCommit* c = FindCommit(task);
	return (c != nullptr) && IsWaiting(*c, circuit->GetLastFrame())
			&& (c->front.SqDistance2D(enemy->GetPos()) >= SQUARE(mit->second.range + CONTACT_SLACK));
}

const CSetPiece::SCommit* CSetPiece::FindCommit(const IFighterTask* task) const
{
	auto it = commits.find(task);
	return (it != commits.end()) ? &it->second : nullptr;
}

bool CSetPiece::IsWaiting(const SCommit& c, int frame) const
{
	return (phase == Phase::STAGE) || (frame < c.releaseFrame);
}

bool CSetPiece::IsSteppingBack(const SCommit& c, int frame) const
{
	return (c.stepFrame >= 0) && !c.isStaged && (frame - c.stepFrame < STEP_GRACE) && IsWaiting(c, frame);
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

float CSetPiece::GetPresentStrength(const IFighterTask* task) const
{
	// Raw strength (GetRallyStrength), as the commander's flee weighs its cover
	const SCommit* c = (phase == Phase::GO) ? FindCommit(task) : nullptr;
	if (c == nullptr) {
		return 0.f;
	}
	float sum = c->isPresent ? 0.f : c->task->GetRallyStrength();
	for (const auto& kv : commits) {
		if (kv.second.isPresent) {
			sum += kv.second.task->GetRallyStrength();
		}
	}
	return sum;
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
	return (phase != Phase::OFF) && (shape.GetEdgeDist(pos) > cfg.commReach);
}

void CSetPiece::OnTaskEnd(const IFighterTask* task)
{
	if (commits.erase(task) > 0) {
		++reverts.lost;
	}
	rejoins.erase(task);
	lateJoins.erase(task);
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
			circuit->LOG("SETPIECE waits: the choke map isn't ready (no scan until it is)");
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
	// finished turrets (CTurretPicker::IsDefence; a building stays known until seen dead)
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
	out.range = edef->GetMaxRange(CCircuitDef::RangeType::LAND);
	out.isTurret = isTurret;
	return true;
}

CSetPiece::SShape CSetPiece::MakeShape(const Members& list, int frame) const
{
	// The centre and pace: the first members' (threat-weighted), so joiners don't walk it into the army behind (all
	// members' once none of those is left)
	SShape s;
	AIFloat3 sum[2] = {ZeroVector, ZeroVector};  // [isJoiner]
	AIFloat3 vel[2] = {ZeroVector, ZeroVector};
	float weight[2] = {0.f, 0.f};
	for (const auto& kv : list) {
		const CEnemyInfo* e = circuit->GetEnemyInfo(kv.first);
		if (e == nullptr) {
			continue;
		}
		const float w = std::max(kv.second.threat, 1e-3f);
		const int j = kv.second.isJoiner ? 1 : 0;
		sum[j] += e->GetPos() * w;
		vel[j] += e->GetVel() * w;  // turrets stand still
		weight[j] += w;
		s.threat += kv.second.threat;
		s.count += e->GetData()->GetCountWeight();
		s.range = std::max(s.range, kv.second.range);
	}
	const bool isFirst = (weight[0] > 0.f);
	const float w = isFirst ? weight[0] : weight[1];
	if (w <= 0.f) {
		return s;
	}
	s.centre = (isFirst ? sum[0] : sum[1]) / w;
	for (const auto& kv : list) {
		const CEnemyInfo* e = circuit->GetEnemyInfo(kv.first);
		if (e != nullptr) {
			const float dist = e->GetPos().distance2D(s.centre);
			s.spread = std::max(s.spread, dist);
			s.reach = std::max(s.reach, dist + kv.second.range);
			s.discs.emplace_back(e->GetPos(), kv.second.range);
		}
	}
	// Parked: at its members' mean velocity (elmos a frame) the centre moves under PARKED_DIST in PARKED_FRAMES
	s.isParked = (((isFirst ? vel[0] : vel[1]) / w).Length2D() * PARKED_FRAMES < PARKED_DIST);
	// T: sized as the rallies size a blob, and the armed enemies outside it whose weapons reach into R of its edge,
	// where our groups judge with the wave's strength (GetBoost): an army parked just off our ground, the turrets
	// covering the fight. The outside turrets near its reach are kept for the staging points
	s.danger = s.threat * circuit->GetThreatMap()->GetCountMod(s.count);
	for (const auto& kv : circuit->GetEnemyInfos()) {
		SMember m;
		if ((list.find(kv.first) != list.end()) || !GetMemberInfo(kv.second, frame, m)) {
			continue;
		}
		const AIFloat3& ePos = kv.second->GetPos();
		if (s.IsInZone(ePos, m.range)) {
			s.danger += m.threat;
			s.outside += m.threat;
			++s.outsideCount;
		}
		if (m.isTurret && (ePos.distance2D(s.centre) < s.reach + m.range + STAGE_REACH)) {
			s.turrets.emplace_back(ePos, m.range);
		}
	}
	return s;
}

CSetPiece::Members CSetPiece::GetArea(const AIFloat3& centre, const std::unordered_set<ICoreUnit::Id>& firsts,
		int frame) const
{
	// A flat count, nothing kept from the last: every armed enemy known now (GetMemberInfo) within JOIN_DIST of the
	// centre. The target's own units (firsts) place the centre (MakeShape); the rest join T only
	Members out;
	if (!utils::is_valid(centre)) {
		return out;
	}
	for (const auto& kv : circuit->GetEnemyInfos()) {
		SMember m;
		if ((kv.second->GetPos().SqDistance2D(centre) < SQUARE(JOIN_DIST)) && GetMemberInfo(kv.second, frame, m)) {
			m.isJoiner = (firsts.find(kv.first) == firsts.end());
			out.emplace(kv.first, m);
		}
	}
	return out;
}

void CSetPiece::Scan(int frame, bool isHomeOnly)
{
	if (heldFrames.empty()) {
		return;  // the choke map isn't ready
	}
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

	// Our joiners that add to P: the cheap bound, and away only enemies near one of them (a target farther can't start)
	std::vector<SJoiner> ours;
	ForEachJoiner(frame, [&ours, frame](ISquadTask* task, CCircuitUnit* lead, CScoutTask* scout) {
		if ((task == nullptr) || (task->GetFightType() != IFighterTask::FightType::AH)) {
			ours.push_back({lead->GetPos(frame), GetJoinerBase(task, lead, scout),
					(task != nullptr) ? task->GetAssignees().size() : 1, (task == nullptr) && (scout == nullptr)});
		}
	});
	// Targets: our ground's and away apart, so the enemy's base can't crowd a raid on ours out of the blobs
	std::vector<Members> targets;
	AddTargets(true, ours, frame, targets);
	const size_t homeCount = targets.size();
	if (!isHomeOnly) {
		AddTargets(false, ours, frame, targets);
	}

	// Home targets first, then the hottest: the first that passes starts (one set piece at a time)
	std::vector<std::pair<const Members*, SShape>> picks;
	std::unordered_set<ICoreUnit::Id> firsts;
	for (size_t i = 0; i < targets.size(); ++i) {
		if (targets[i].empty()) {
			continue;
		}
		// Counted round the blob's centre as each second of its run counts it, so the start is judged on the same T
		firsts.clear();
		for (const auto& kv : targets[i]) {
			firsts.insert(kv.first);
		}
		targets[i] = GetArea(MakeShape(targets[i], frame).centre, firsts, frame);
		if (!targets[i].empty()) {
			picks.emplace_back(&targets[i], MakeShape(targets[i], frame));
			picks.back().second.isHome = (i < homeCount);
		}
	}
	std::sort(picks.begin(), picks.end(), [](const auto& a, const auto& b) {
		return (a.second.isHome != b.second.isHome) ? a.second.isHome : (a.second.danger > b.second.danger);
	});
	std::vector<SCandidate> groups;
	for (const auto& p : picks) {
		const Members& list = *p.first;
		const SShape& s = p.second;
		// Too small to bother, or more than all of us in reach could start on (before the candidate pass, which costs)
		if (!utils::is_valid(s.centre) || (s.danger < cfg.minThreat)
			|| (GetStartRatio(s) * s.danger >= GetReachPower(ours, s)) || IsSkipped(list, s.threat, frame))
		{
			continue;
		}
		const bool isStagedPick = IsStagedPick(s);
		TouchRoutes(s.centre, frame);  // its maps (if any) are read: kept, not made again
		float power;
		bool isContact;
		if (!CollectCandidates(list, s, isStagedPick, frame, groups, power, isContact)) {
			stats.contactSkips += isContact ? 1 : 0;
			continue;
		}
		const SCandidate* strongest = nullptr;
		for (const SCandidate& c : groups) {
			if ((c.task != nullptr) && !c.isAntiHeavy && ((strongest == nullptr) || (c.base > strongest->base))) {
				strongest = &c;
			}
		}
		if (!IsStrongEnough(power, s, (strongest != nullptr) ? strongest->task : nullptr)) {
			continue;  // a route is never shorter than the straight line: the route times would fail it too
		}
		// It starts on route times: the first passes (straight lines) ask for the maps
		if (std::all_of(groups.begin(), groups.end(), [](const SCandidate& c) { return c.isRouted; })) {
			if (phase != Phase::OFF) {
				End("yield", EndKind::OTHER, frame);  // the away one staging gives way (its groups may be candidates)
			}
			Start(list, s, isStagedPick, groups, power, frame);
		} else {
			std::vector<CCircuitUnit*> leads;
			for (const SCandidate& c : groups) {
				leads.push_back(c.lead);
			}
			RefreshRoutes(s.centre, leads, frame);
		}
		return;
	}
}

void CSetPiece::AddTargets(bool isHome, const std::vector<SJoiner>& ours, int frame,
		std::vector<Members>& outTargets) const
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
	const size_t first = outTargets.size();
	outTargets.resize(first + blobs.size());
	for (const CEnemyManager::SBlobMember& u : units) {
		if (u.blob >= 0) {
			outTargets[first + find(u.blob)].insert(infos[u.id]);
		}
	}
}

float CSetPiece::GetReachPower(const std::vector<SJoiner>& ours, const SShape& s) const
{
	// MakeCandidate's reach tests alone (distance only), so it is never under P
	SPower p;
	for (const SJoiner& j : ours) {
		if (!(j.isComm && !s.isHome) && (s.GetEdgeDist(j.pos) <= (j.isComm ? cfg.commReach : cfg.reach))) {
			p.Add(j.base, j.count);
		}
	}
	return p.Get(circuit->GetThreatMap());
}

bool CSetPiece::IsSkipped(const Members& list, float threat, int frame) const
{
	// The same target as one on cooldown: half its threat among that one's members
	for (const SCooldown& c : cooldowns) {
		if (frame >= c.until) {
			continue;  // history: its streak only
		}
		float shared = 0.f;
		for (const auto& kv : list) {
			if (c.threats.find(kv.first) != c.threats.end()) {
				shared += kv.second.threat;
			}
		}
		if (shared >= SHARE * threat) {
			return true;
		}
	}
	// A raid the raid defence answers: half its members in an answerable incident
	const CRaidDefence* raidDefence = circuit->GetMilitaryManager()->GetRaidDefence();
	if (!raidDefence->IsOn()) {
		return false;
	}
	for (const CRaidDefence::SIncident& inc : raidDefence->GetIncidents()) {
		if (!inc.isAnswerable) {
			continue;
		}
		const size_t shared = std::count_if(list.begin(), list.end(), [&inc](const Members::value_type& kv) {
			return std::binary_search(inc.members.begin(), inc.members.end(), kv.first);
		});
		if (shared >= SHARE * list.size()) {
			return true;
		}
	}
	return false;
}

bool CSetPiece::CollectCandidates(const Members& list, const SShape& s, bool isStagedPick, int frame,
		std::vector<SCandidate>& out, float& outP, bool& outContact) const
{
	out.clear();
	outContact = false;
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	std::vector<AIFloat3> taken;  // the points so far: the next keep off them (FindStage)
	ForEachJoiner(frame, [&](ISquadTask* task, CCircuitUnit* lead, CScoutTask* scout) {
		// Already in a fight with us: a set piece would pull its groups out of it (step backs, caught ones let go) and
		// fall apart before any group got to its point; the groups fight it as they would without one
		if (outContact || IsJoinerInContact(task, lead, list, s, frame)) {
			outContact = true;
			return;
		}
		SCandidate c;
		if (MakeCandidate(task, lead, scout, list, s, isStagedPick, taken, frame, c)
			&& ((task != nullptr) || (scout != nullptr) || builderMgr->IsSetPieceFree(lead)))  // commanders: through the
		{                                                                                    // commander attack's gates
			out.push_back(c);
			taken.push_back(c.stage);
		}
	});
	// Some group's own pick would take it: not a set piece. P: one count bonus for all their units
	SPower p;
	bool isAnyGroup = false;
	for (const SCandidate& c : out) {
		if (c.isAntiHeavy) {
			continue;
		}
		p.Add(c.base, c.count);
		if (c.task != nullptr) {
			if (!c.task->IsRejectedAt(s.centre, c.task->GetSafeThreat())) {
				return false;
			}
			isAnyGroup = true;
		}
	}
	outP = p.Get(circuit->GetThreatMap());
	return isAnyGroup && !outContact;
}

bool CSetPiece::IsJoinerInContact(const ISquadTask* task, CCircuitUnit* lead, const Members& list, const SShape& s,
		int frame) const
{
	if (task != nullptr) {
		const CEnemyInfo* target = task->GetTarget();
		if ((target != nullptr) && (list.find(target->GetId()) != list.end()) && task->IsFighting()) {
			return true;
		}
	}
	return IsInMemberReach(s, GetFrontPos(task, lead, s.centre, frame), CONTACT_SLACK);
}

bool CSetPiece::MakeCandidate(ISquadTask* task, CCircuitUnit* lead, CScoutTask* scout, const Members& list,
		const SShape& s, bool isStagedPick, const std::vector<AIFloat3>& taken, int frame, SCandidate& out) const
{
	if (lead == nullptr) {
		return false;
	}
	const CCircuitDef* cdef = lead->GetCircuitDef();
	const bool isUnit = (task == nullptr);  // a commander or a scout, in no group yet
	const bool isComm = isUnit && (scout == nullptr);
	const bool isAntiHeavy = !isUnit && (task->GetFightType() == IFighterTask::FightType::AH);
	const bool isGunship = cdef->IsAbleToFly();
	const AIFloat3& pos = lead->GetPos(frame);
	// Gunships that hit ground; anti-heavy squads that walk (not bombers, not mines); commanders on our ground only; in
	// reach, and able to get there
	if ((isGunship && (isAntiHeavy || !cdef->HasAntiLand())) || (isAntiHeavy && cdef->IsRoleMine())
		|| (isComm && !s.isHome) || (s.GetEdgeDist(pos) > (isComm ? cfg.commReach : cfg.reach))
		|| (!isGunship && !circuit->GetTerrainManager()->CanMobileReachAt(lead->GetArea(), s.centre, cdef->GetMaxRange())))
	{
		return false;
	}
	// Calm: not fleeing, nor fighting anything but the target; not the protect's, nor a rally's host (commanders and
	// scouts: their callers' gates)
	if (!isUnit) {
		const CEnemyInfo* target = task->GetTarget();
		if (task->IsFleeing(frame) || task->IsProtecting() || task->IsGathering()
			|| IsRallyHost(circuit->GetMilitaryManager(), task)
			|| (task->IsFighting() && (list.find(target->GetId()) == list.end())))
		{
			return false;
		}
	}
	// It hits half of T (anti-heavy squads: any of it)
	const float hitShare = GetHitShare(lead, list);
	if (isAntiHeavy ? (hitShare <= 0.f) : (hitShare < SHARE)) {
		return false;
	}
	// Staged: its staging point (FindStage; a commander's within comm_reach too: its leash) within gather_sec at its
	// pace. Straight in: its point is where it stands, and contact from there within gather_sec
	const float speed = isUnit ? std::max(cdef->GetSpeed(), 1.f) : GetPace(task);
	if (isStagedPick) {
		out.stage = FindStage(task, scout, lead, s, taken, frame);
		if (!utils::is_valid(out.stage) || (isComm && (s.GetEdgeDist(out.stage) > cfg.commReach))) {
			return false;
		}
		// Off its route to the centre (the staging point is on its side): the route there less the rest of it
		const float stageSec = GetCentreSec(s, lead, out.stage, speed);
		out.walkSec = std::max(GetCentreSec(s, lead, pos, speed) - stageSec, pos.distance2D(out.stage) / speed);
	} else {
		out.stage = pos;
		out.walkSec = 0.f;
	}
	out.goSec = GetContactSec(s, lead, out.stage, speed);
	if ((isStagedPick ? out.walkSec : out.goSec) > cfg.gatherSec) {
		return false;
	}
	out.task = task;
	out.lead = lead;
	out.scout = scout;
	out.base = GetJoinerBase(task, lead, scout);
	out.count = isUnit ? 1 : task->GetAssignees().size();
	out.isGunship = isGunship;
	out.isAntiHeavy = isAntiHeavy;
	out.isRouted = isGunship || (GetMap(s.centre, lead) != nullptr);
	return true;
}

bool CSetPiece::IsStagedPick(const SShape& s) const
{
	// Staging on (off by default: straight in), its staging distance under the cap (out of the target's reach), outside
	// the base defence radius (a moving one too: its points are made again as it moves, UpdateStage)
	return cfg.isStaged && (s.range + STAGE_MARGIN <= cfg.stageDist)
			&& (s.centre.SqDistance2D(circuit->GetSetupManager()->GetBasePos())
				> SQUARE(circuit->GetMilitaryManager()->GetBaseDefRange()));
}

float CSetPiece::GetStageDist(const SShape& s) const
{
	return std::min(s.range + STAGE_MARGIN, cfg.stageDist);
}

AIFloat3 CSetPiece::FindStage(const ISquadTask* task, const CScoutTask* scout, CCircuitUnit* lead, const SShape& s,
		const std::vector<AIFloat3>& taken, int frame) const
{
	// Its front (the unit nearest the target) nearer than the staging distance and out of every member's range +
	// STAGE_HOLD: where it stands (it waits there rather than walk away). Else on its side: nearer than that, just out
	// of reach (its front out of every member's range + STAGE_HOLD, no nearer than it stands), then with its front at
	// the staging distance off the target's edge (its leader a group radius further out); else the same up to ~60
	// degrees round either way, STAGE_APART off the other groups' points where it can be, out of the members' reach (a
	// capped distance may not be). Each safe (IsSafeStage)
	const AIFloat3& pos = lead->GetPos(frame);
	const AIFloat3 front = GetFrontPos(task, lead, s.centre, frame);
	const float stageDist = s.spread + GetStageDist(s);
	const bool isNear = (front.distance2D(s.centre) < stageDist);
	if (isNear && !IsInMemberReach(s, front, STAGE_HOLD) && IsSafeStage(task, scout, lead, s, pos)) {
		return pos;
	}
	const float radius = (task != nullptr) ? GetGroupRadius(task->GetAssignees().size()) : 0.f;
	const float farDist = stageDist + radius;
	const float dist = pos.distance2D(s.centre);
	const float dx = (pos.x - s.centre.x) / std::max(dist, 1.f);
	const float dz = (pos.z - s.centre.z) / std::max(dist, 1.f);
	AIFloat3 crowded = -RgtVector;  // the first that is near another group's point: if none is apart
	for (float angle : {0.f, 0.5f, -0.5f, 1.f, -1.f}) {
		const float c = cosf(angle);
		const float sn = sinf(angle);
		const float ux = dx * c - dz * sn;
		const float uz = dx * sn + dz * c;
		const float nearDist = isNear ? std::max(GetClearDist(s, ux, uz, STAGE_HOLD + radius), dist) : farDist;
		for (float d : {nearDist, farDist}) {
			AIFloat3 p(s.centre.x + ux * d, s.centre.y, s.centre.z + uz * d);
			CTerrainManager::CorrectPosition(p);
			if (!IsInMemberReach(s, p, CONTACT_SLACK + radius) && IsSafeStage(task, scout, lead, s, p)) {
				if (std::none_of(taken.begin(), taken.end(), [&p](const AIFloat3& t) {
					return p.SqDistance2D(t) < SQUARE(STAGE_APART);
				})) {
					return p;
				}
				if (!utils::is_valid(crowded)) {
					crowded = p;
				}
			}
			if (nearDist >= farDist) {
				break;  // one distance on this side
			}
		}
	}
	return crowded;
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

bool CSetPiece::IsSafeStage(const ISquadTask* task, const CScoutTask* scout, CCircuitUnit* lead, const SShape& s,
		const AIFloat3& p) const
{
	// Out of every outside enemy turret's range + TURRET_MARGIN, a spot it can stand on, and safe for its own strength
	// (a scout: its scout task's danger test; a commander: its commander attack's gates)
	const bool isCovered = std::any_of(s.turrets.begin(), s.turrets.end(), [&p](const auto& t) {
		return p.SqDistance2D(t.first) < SQUARE(t.second + TURRET_MARGIN);
	});
	return !isCovered && circuit->GetTerrainManager()->CanMoveToPos(lead->GetArea(), p)
			&& ((task == nullptr) || !task->IsRejectedAt(p, task->GetSafeThreat()))
			&& ((scout == nullptr) || !scout->IsInDanger(lead, p));
}

bool CSetPiece::IsInMemberReach(const SShape& s, const AIFloat3& pos, float slack)
{
	return std::any_of(s.discs.begin(), s.discs.end(), [&pos, slack](const auto& d) {
		return pos.SqDistance2D(d.first) < SQUARE(d.second + slack);
	});
}

std::vector<AIFloat3> CSetPiece::GetStages(const IFighterTask* except) const
{
	std::vector<AIFloat3> out;
	for (const auto& kv : commits) {
		if ((kv.first != except) && utils::is_valid(kv.second.stage)) {
			out.push_back(kv.second.stage);
		}
	}
	return out;
}

const CTravelMap* CSetPiece::GetMap(const AIFloat3& centre, const CCircuitUnit* lead) const
{
	const CCircuitDef* cdef = lead->GetCircuitDef();
	if (cdef->IsAbleToFly()) {
		return nullptr;
	}
	for (const SRoutes& r : routes) {
		if (r.centre.SqDistance2D(centre) >= SQUARE(ROUTE_DIST)) {
			continue;
		}
		auto it = r.maps.find(cdef->GetMobileId());
		const bool isOk = (it != r.maps.end()) && it->second.IsReady()
				&& (it->second.GetStart().SqDistance2D(centre) < SQUARE(ROUTE_DIST));
		return isOk ? &it->second : nullptr;
	}
	return nullptr;
}

float CSetPiece::GetCentreSec(const SShape& s, const CCircuitUnit* lead, const AIFloat3& pos, float speed) const
{
	const float lineSec = pos.distance2D(s.centre) / speed;
	const CTravelMap* map = GetMap(s.centre, lead);
	return (map != nullptr) ? std::max(map->GetSec(pos, speed), lineSec) : lineSec;  // GetSec < 0: can't read it
}

float CSetPiece::GetContactSec(const SShape& s, const CCircuitUnit* lead, const AIFloat3& pos, float speed) const
{
	// Contact: the target's edge + the longer range of the two (it shoots, or is shot at, from there)
	const float contact = s.spread + std::max(lead->GetCircuitDef()->GetMaxRange(), s.range);
	return std::max(GetCentreSec(s, lead, pos, speed) - contact / speed, 0.f);
}

void CSetPiece::TouchRoutes(const AIFloat3& centre, int frame)
{
	for (SRoutes& r : routes) {
		if (r.centre.SqDistance2D(centre) < SQUARE(ROUTE_DIST)) {
			r.useFrame = frame;
			return;
		}
	}
}

void CSetPiece::RefreshRoutes(const AIFloat3& centre, const std::vector<CCircuitUnit*>& leads, int frame)
{
	// The target's entry (the one made near it, else a new one in place of the least used), its maps for the leaders'
	// movement types (CTravelMap: the raid view's squad threat as a cost)
	SRoutes* entry = nullptr;
	for (SRoutes& r : routes) {
		if (r.centre.SqDistance2D(centre) < SQUARE(ROUTE_DIST)) {
			entry = &r;
			break;
		}
	}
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

bool CSetPiece::IsStrongEnough(float power, const SShape& s, const ISquadTask* strongest) const
{
	// Power over T, and the threat at the centre under what that power allows there (the strongest group's measure)
	const float ratio = GetStartRatio(s);
	return (strongest != nullptr) && (power > ratio * s.danger) && !strongest->IsRejectedAt(s.centre, power / ratio);
}

void CSetPiece::Start(const Members& list, const SShape& s, bool isStagedPick, std::vector<SCandidate>& groups,
		float power, int frame)
{
	// Staged or straight in, one path: straight in, each group's point is where it stands, so all are staged at once
	// and the go (Time) comes at the next update
	members = list;
	firstIds.clear();
	for (const auto& kv : members) {
		if (!kv.second.isJoiner) {
			firstIds.insert(kv.first);
		}
	}
	shape = s;
	startCentre = s.centre;
	phase = Phase::STAGE;
	startFrame = frame;
	goFrame = -1;
	stallFrame = frame;
	stageCentre = s.centre;
	minLate = maxLate = 0;
	timedArrivals = kills = 0;
	slipFrames = 0;
	rushFrame = -1;
	ring = SRing();
	lateJoins.clear();
	startPower = lastPower = power;
	startDanger = s.danger;
	startOutside = s.outside;
	lowFrame = -1;
	seenThreats.clear();
	for (const auto& kv : members) {
		seenThreats[kv.first] = kv.second.threat;
	}
	float walkSec = 0.f;
	float goSec = 0.f;
	int scouts = 0;
	for (const SCandidate& c : groups) {
		walkSec = std::max(walkSec, c.walkSec);
		goSec = std::max(goSec, c.goSec);
		scouts += (c.scout != nullptr) ? 1 : 0;
	}
	// The wave's arrival: the last to its point, then the longest walk in
	const float etaSec = walkSec + goSec + float(ARRIVE_SLACK) / FRAMES_PER_SEC;
	arriveFrame = frame + static_cast<int>(etaSec * FRAMES_PER_SEC);
	stageEndFrame = frame + static_cast<int>(STAGE_WALK_MOD * walkSec * FRAMES_PER_SEC) + STAGE_SLACK;
	maxStageEndFrame = frame + 2 * (stageEndFrame - frame);
	noGoText[0] = '\0';
	reverts = SReverts();
	++stats.starts;
	if (isStagedPick) {
		++stats.staged;
	}
	circuit->LOG("SETPIECE start%s: %s, %s, P %.1f vs T %.1f (x%.2f; %.1f of it from %i enemies around it), %i groups"
			" (%i scouts), %i members (range %.0f, %s) at (%.0f, %.0f), arrival in %.0f s", cfg.isLogOnly ? " (log only)" : "",
			s.isHome ? "home" : "away", isStagedPick ? "staged" : "straight in", power, s.danger, GetStartRatio(s),
			s.outside, s.outsideCount, static_cast<int>(groups.size()),
			scouts, static_cast<int>(members.size()), s.range, s.isParked ? "parked" : "moving", s.centre.x, s.centre.z,
			etaSec);
	SetLabel();
	if (!IsLive()) {
		return;
	}
	for (const SCandidate& c : groups) {
		Commit(c, frame);
	}
}

ISquadTask* CSetPiece::Commit(const SCandidate& c, int frame)
{
	ISquadTask* task = c.task;
	if (c.scout != nullptr) {  // a scout: a raid group of its own (a raid stint)
		task = c.scout->StartRaidStint(c.lead);
	} else if (task == nullptr) {  // a commander: a commander attack of its own, with no target yet
		task = circuit->GetBuilderManager()->StartSetPieceAttack(c.lead);
	}
	if (task == nullptr) {
		return nullptr;
	}
	SCommit& commit = commits[task];
	commit = SCommit();
	commit.task = task;
	commit.stage = c.stage;
	commit.front = GetFrontPos(task, c.lead, shape.centre, frame);
	commit.lastDist = c.lead->GetPos(frame).distance2D(shape.centre);
	commit.isGunship = c.isGunship;
	commit.isRaid = !c.isGunship && (task->GetFightType() == IFighterTask::FightType::RAID);
	commit.isScout = commit.isRaid && circuit->GetMilitaryManager()->IsScoutStint(task->GetLeader());
	commit.isAntiHeavy = c.isAntiHeavy;
	task->SetHoldFire(!c.isAntiHeavy);  // waiting: it opens no fight (anti-heavy squads keep their own fire rules)
	ForceUpdate(task, frame);  // its next decision is the set piece's: to its point, and wait there
	return task;
}

void CSetPiece::UpdateTarget(int frame)
{
	// Kills: a member of the last count gone from the enemy list (destroyed). Then T's members are counted afresh round
	// the last centre (GetArea): nothing is kept, so an enemy passing by counts only while it is there
	for (const auto& kv : members) {
		if (circuit->GetEnemyInfo(kv.first) == nullptr) {
			++kills;
		}
	}
	members = GetArea(shape.centre, firstIds, frame);
	if (members.empty()) {
		if (kills > 0) {
			End("cleared", EndKind::KILL, frame);
		} else {
			End("lost", EndKind::OTHER, frame);
		}
		return;
	}
	for (const auto& kv : members) {
		seenThreats[kv.first] = kv.second.threat;
	}
	const bool isHome = shape.isHome;  // its start's: its ratios don't change on the way
	shape = MakeShape(members, frame);
	shape.isHome = isHome;
}

void CSetPiece::UpdateGroups(int frame)
{
	if (cfg.isLogOnly) {  // nothing committed: the label stays gather_sec
		if (frame - startFrame >= static_cast<int>(cfg.gatherSec * FRAMES_PER_SEC)) {
			End("log only", EndKind::OTHER, frame);
		}
		return;
	}
	// The wave's plan first: a timed group behind it moves it back (Retime), then the ring holds each group's time to
	// contact to it as the target moves (Close)
	if (phase == Phase::GO) {
		Retime(frame);
		Close(frame);
		Join(frame);
	}
	const SFlags flags = UpdateCommits(frame);
	if (commits.empty()) {
		End("no groups", EndKind::OTHER, frame);
		return;
	}
	// The routes, while a walk is still read: the rejoins and the go's timing while staging, then the re-timing till
	// every timed group has arrived
	std::vector<CCircuitUnit*> leads;
	for (const auto& kv : commits) {
		const SCommit& c = kv.second;
		if ((c.task->GetLeader() != nullptr) && ((phase == Phase::STAGE) || ((c.planFrame >= 0) && (c.arriveFrame < 0)))) {
			leads.push_back(c.task->GetLeader());
		}
	}
	if (!leads.empty()) {
		RefreshRoutes(shape.centre, leads, frame);
	}
	// Abandon: P under abandon_ratio x T for ABANDON_GRACE (a one-second spike, a unit seen and gone, is no plan
	// failing)
	lastPower = UpdateBoosts(frame);
	if (lastPower >= cfg.abandonRatio * shape.danger) {
		lowFrame = -1;
	} else if (lowFrame < 0) {
		lowFrame = frame;
	} else if (frame - lowFrame >= ABANDON_GRACE) {
		End("abandon", EndKind::ABANDON, frame);
		return;
	}
	if (phase == Phase::STAGE) {
		UpdateStage(frame);
	} else {
		UpdateGo(flags, frame);
	}
}

CSetPiece::SFlags CSetPiece::UpdateCommits(int frame)
{
	// Each group: the protect took it, or its pick pulls it away (before its first contact); a flee drops its plan; its
	// contact (early, while no group is there yet: it steps back, else before the go it leaves, after it all go: Rush),
	// release, fire hold, staging and presence. Contact and reach are judged at its front (the unit nearest the target).
	// Nothing sends every group in at once: the go waits for all to be at their points, out of any fight (UpdateStage)
	static std::vector<std::pair<const IFighterTask*, const char*>> gone;  // NOTE: micro-opt
	gone.clear();
	const bool isAnyArrived = std::any_of(commits.begin(), commits.end(), [](const auto& kv) {
		return kv.second.arriveFrame >= 0;
	});
	// Our base: no step back from an early contact there (we hold our ground)
	const bool isBase = shape.centre.SqDistance2D(circuit->GetSetupManager()->GetBasePos())
			< SQUARE(circuit->GetMilitaryManager()->GetBaseDefRange());
	SFlags flags;
	for (auto& kv : commits) {
		SCommit& c = kv.second;
		ISquadTask* task = c.task;
		CCircuitUnit* lead = task->GetLeader();
		if (lead == nullptr) {
			continue;  // aborting
		}
		if (task->IsProtecting() || task->IsGathering()) {
			gone.emplace_back(task, "protect");
			continue;
		}
		c.front = GetFrontPos(task, lead, shape.centre, frame);
		bool isTouch = IsInContact(task, c.front);
		const bool isMemberContact = isTouch;
		if ((c.arriveFrame < 0) && !isTouch && !c.isAntiHeavy && !c.isScout && IsPulledAway(task, frame)) {
			gone.emplace_back(task, "pick");
			continue;
		}
		if ((c.planFrame >= 0) && task->IsFleeing(frame)) {
			c.planFrame = -1;  // not on its way: it comes back untimed, so its return doesn't move the wave's plan
			c.releaseFrame = frame;
		}
		// Early: none there yet, and before the go or ahead of its plan by 3 s or SLIP_SHARE of its walk (its route
		// estimate errs either way), whether it walked in or the enemy came to it. It steps back (not at our base); a
		// contact still on it STEP_ESCAPE into its step back, or none left: it can't get away
		const int early = std::max(EARLY_FRAMES, static_cast<int>(SLIP_SHARE * (c.planFrame - c.releaseFrame)));
		const bool isEarly = (c.arriveFrame < 0) && !isAnyArrived && (rushFrame < 0) && !c.isReinforce
				&& ((phase == Phase::STAGE) || ((c.planFrame >= 0) && (frame < c.planFrame - early)));
		bool isCaught = false;
		if (isTouch && IsSteppingBack(c, frame)) {
			isTouch = false;  // still leaving the contact it stepped back from ...
			isCaught = isEarly && (frame - c.stepFrame >= STEP_ESCAPE);  // ... but it keeps up
		} else if (isTouch && isEarly) {
			isCaught = isBase || !StepBack(c, frame);
			isTouch = isCaught;  // else not the fight's start: it comes back in with the rest
		}
		if (isCaught) {
			if (phase == Phase::STAGE) {  // the go waits for groups out of any fight: it fights on its own
				gone.emplace_back(task, "engaged");
				continue;
			}
			// After the go: the target came at it faster than it could back off, or it had no way out. The fight is
			// coming to us: every group goes now (Rush)
			Rush(c, frame);
			isTouch = true;
		}
		if (isTouch && (phase == Phase::GO) && (frame < c.releaseFrame)) {
			c.releaseFrame = frame;  // waiting and in contact near its time: it joins now
		}
		const bool isWaiting = IsWaiting(c, frame);
		// Waiting out of the target's weapons and of any outside armed enemy's: its escape judges with P (GetHoldMod),
		// so it doesn't run from the target's fringe on the threat map (threat runs past weapon range) while it waits
		c.isHold = isWaiting && !isMemberContact && !IsOutsideInReach(task, lead, frame);
		if (!isWaiting && !c.isReleased) {
			Release(c, frame);  // at its time
		}
		task->SetHoldFire(isWaiting && !c.isAntiHeavy);  // a step back or a hold since (Commit, Release: at once)
		if (isTouch && !isWaiting && (c.arriveFrame < 0)) {
			NoteArrival(c, frame);
		}
		const AIFloat3& pos = lead->GetPos(frame);
		const float dist = pos.distance2D(shape.centre);
		const float stagedDist = std::max(STAGED_DIST, STAGED_RADIUS_MOD * GetGroupRadius(task->GetAssignees().size()))
				* (c.isStaged ? 2.f : 1.f);
		c.isStaged = utils::is_valid(c.stage) && (pos.SqDistance2D(c.stage) < SQUARE(stagedDist));
		c.isPresent = !isWaiting && !task->IsFleeing(frame)
				&& shape.IsInZone(pos, c.isPresent ? RADIUS_MARGIN : 0.f);
		flags.isPending |= (phase == Phase::GO) && isWaiting;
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
	++stats.arrivals;
	const bool isTimed = (c.planFrame >= 0) && !c.isReinforce;
	const int late = frame - (isTimed ? c.planFrame : arriveFrame);
	if (isTimed) {
		minLate = (timedArrivals == 0) ? late : std::min(minLate, late);
		maxLate = (timedArrivals == 0) ? late : std::max(maxLate, late);
		++timedArrivals;
	}
	circuit->LOG("SETPIECE arrive%s: a group of %i (%.1f) after %.1f s, %+.1f s from the plan",
			(isTimed && (late > LATE_FRAMES)) ? " late" : "", static_cast<int>(c.task->GetAssignees().size()),
			c.task->GetRallyStrength(), float(frame - startFrame) / FRAMES_PER_SEC, float(late) / FRAMES_PER_SEC);
}

void CSetPiece::UpdateStage(int frame)
{
	// A group reverted once may come back, before the go
	for (auto it = rejoins.begin(); it != rejoins.end();) {
		ISquadTask* task = it->second;
		SCandidate c;
		if (!MakeCandidate(task, task->GetLeader(), nullptr, members, shape, IsStagedPick(shape), GetStages(nullptr),
			frame, c))
		{
			++it;
			continue;
		}
		Commit(c, frame);
		commits[task].isRejoined = true;
		circuit->LOG("SETPIECE rejoin: a group of %i (%.1f)", static_cast<int>(task->GetAssignees().size()),
				task->GetRallyStrength());
		it = rejoins.erase(it);
	}
	// A staged target on the move: its points are made again once its centre is RESTAGE_DIST off where they were
	if (IsStagedPick(shape) && (shape.centre.SqDistance2D(stageCentre) > SQUARE(RESTAGE_DIST))) {
		Restage(frame);
	}
	// The go: every group at its point and out of any fight (a fleeing one doesn't hold it: it isn't on its way, Time
	// leaves it out of the walks), and the staged groups pass the start test. At stage end the groups not ready yet are
	// let go, and the rest go if they pass it, else no go
	const bool isStageEnd = (frame >= stageEndFrame);
	std::vector<const IFighterTask*> late;
	for (const auto& kv : commits) {
		const SCommit& c = kv.second;
		if ((!c.isStaged || c.task->IsFighting()) && !c.task->IsFleeing(frame)) {
			late.push_back(kv.first);
		}
	}
	if (!late.empty() && !isStageEnd) {
		return;  // waiting for the rest
	}
	if (isStageEnd) {
		NoteNoGo(frame);  // as it stands, before the late ones are let go
	}
	for (const IFighterTask* task : late) {
		Revert(task, "late", frame);
	}
	// None left once the late ones are let go: none got to its point in time, a no go (not "no groups")
	if (!commits.empty() && IsWaveStrong(frame, true, nullptr)) {
		Go(late.empty() ? "ready" : "ready, late ones let go", frame);
	} else if (isStageEnd) {
		circuit->LOG("SETPIECE no go: %s", noGoText);
		End("no go", EndKind::ABANDON, frame);
	}
}

void CSetPiece::NoteNoGo(int frame)
{
	// Each group as the stage ends: at its point (out of any fight), fled, in a fight, or still on its way (the farthest
	// off its point); the power at the points against what the go needs (the start test's ratio x T), or the centre too
	// hot for it; and the groups let go before
	int staged = 0, fled = 0, fighting = 0, walking = 0;
	float farthest = 0.f;
	SPower p;
	const ISquadTask* strongest = nullptr;
	for (const auto& kv : commits) {
		const SCommit& c = kv.second;
		ISquadTask* task = c.task;
		CCircuitUnit* lead = task->GetLeader();
		if (task->IsFleeing(frame)) {
			++fled;
		} else if (task->IsFighting()) {
			++fighting;
		} else if (c.isStaged) {
			++staged;
			if (!c.isAntiHeavy) {
				p.Add(task);
				if ((GetCommAttack(task) == nullptr) && ((strongest == nullptr) || (GetBase(task) > GetBase(strongest)))) {
					strongest = task;
				}
			}
		} else {
			++walking;
			if ((lead != nullptr) && utils::is_valid(c.stage)) {
				farthest = std::max(farthest, lead->GetPos(frame).distance2D(c.stage));
			}
		}
	}
	const float ratio = GetStartRatio(shape);
	const float power = p.Get(circuit->GetThreatMap());
	const float need = ratio * shape.danger;
	char buf[96];
	snprintf(buf, sizeof(buf), "%i of %i groups at their points (power %.0f vs %.0f needed", staged,
			static_cast<int>(commits.size()), power, need);
	std::string text = buf;
	if ((power > need) && (strongest != nullptr) && strongest->IsRejectedAt(shape.centre, power / ratio)) {
		text += ", the centre too hot";
	}
	text += ")";
	if (fled > 0) {
		snprintf(buf, sizeof(buf), ", %i fled", fled);
		text += buf;
	}
	if (fighting > 0) {
		snprintf(buf, sizeof(buf), ", %i in a fight", fighting);
		text += buf;
	}
	if (walking > 0) {
		snprintf(buf, sizeof(buf), ", %i still walking (up to %.0f elmos off)", walking, farthest);
		text += buf;
	}
	const std::string before = GetRevertText();
	if (!before.empty()) {
		text += "; let go before: " + before;
	}
	snprintf(noGoText, sizeof(noGoText), "%s", text.c_str());
}

std::string CSetPiece::GetRevertText() const
{
	std::string text;
	char buf[48];
	auto add = [&text, &buf](int count, const char* what) {
		if (count > 0) {
			snprintf(buf, sizeof(buf), "%s%i %s", text.empty() ? "" : ", ", count, what);
			text += buf;
		}
	};
	add(reverts.late, "late");
	add(reverts.engaged, "caught in a fight");
	add(reverts.pick, "pulled off by other enemies");
	add(reverts.protect, "to protect");
	add(reverts.lost, "lost");
	return text;
}

void CSetPiece::UpdateGo(const SFlags& flags, int frame)
{
	// The fight: some group in contact or walking in, or one waiting for its time; else a stall (a failed plan, as an
	// abandon)
	if (flags.isContact || flags.isApproach || flags.isPending) {
		stallFrame = frame;
	} else if (frame - stallFrame >= cfg.stallFrames) {
		End("stall", EndKind::ABANDON, frame);
		return;
	}
	if ((shape.centre.SqDistance2D(startCentre) > SQUARE(LEFT_DIST)) && (!shape.isHome || !IsHeldAt(shape.centre))) {
		End("left", EndKind::OTHER, frame);
	}
}

bool CSetPiece::IsWaveStrong(int frame, bool isStagedOnly, const IFighterTask* except) const
{
	// The start test (IsStrongEnough) on the committed groups (the staged ones: isStagedOnly) but except; anti-heavy
	// squads and fleeing groups add nothing. The strongest: a group that isn't a commander attack
	SPower p;
	const ISquadTask* strongest = nullptr;
	for (const auto& kv : commits) {
		const SCommit& c = kv.second;
		if ((kv.first == except) || (isStagedOnly && !c.isStaged) || c.isAntiHeavy || c.task->IsFleeing(frame)) {
			continue;
		}
		p.Add(c.task);
		if ((GetCommAttack(c.task) == nullptr) && ((strongest == nullptr) || (GetBase(c.task) > GetBase(strongest)))) {
			strongest = c.task;
		}
	}
	return IsStrongEnough(p.Get(circuit->GetThreatMap()), shape, strongest);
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
	c.task->SetHoldFire(false);
	ForceUpdate(c.task, frame);
}

int CSetPiece::GetWalkFrames(const SCommit& c, const AIFloat3& from) const
{
	return static_cast<int>(GetContactSec(shape, c.task->GetLeader(), from, GetPace(c.task)) * FRAMES_PER_SEC);
}

int CSetPiece::GetBackFrames(const SCommit& c, int frame) const
{
	if (c.isStaged) {
		return 0;
	}
	return static_cast<int>(c.task->GetLeader()->GetPos(frame).distance2D(c.stage) / GetPace(c.task) * FRAMES_PER_SEC);
}

int CSetPiece::GetReleaseFrame(const SCommit& c, int frame, int pause) const
{
	return std::max(c.planFrame - GetWalkFrames(c, c.stage), frame + GetBackFrames(c, frame) + pause);
}

int CSetPiece::Time(int frame)
{
	// Each group's walk to contact from where it stands (its route, at its pace): all arrive after the longest + 1 s,
	// ground raid groups 2 s after the rest of the ground wave (if any), gunships 3 s after it; till its time each
	// waits where it stands. Not one in the fight already, nor a fleeing one (it isn't on its way: it goes now,
	// untimed). Returns the staged count
	int longest = -1;
	int longestAir = -1;
	int staged = 0;
	bool isMain = false;  // a ground group that isn't a raid group: the raid groups come after it
	auto isUntimed = [frame](const SCommit& c) {
		return (c.task->GetLeader() == nullptr) || (c.arriveFrame >= 0) || c.task->IsFleeing(frame);
	};
	for (const auto& kv : commits) {
		const SCommit& c = kv.second;
		if (isUntimed(c)) {
			continue;
		}
		CCircuitUnit* lead = c.task->GetLeader();
		int& slot = c.isGunship ? longestAir : longest;
		slot = std::max(slot, GetWalkFrames(c, lead->GetPos(frame)));
		staged += c.isStaged ? 1 : 0;
		isMain |= !c.isGunship && !c.isRaid;
	}
	arriveFrame = frame + std::max(longest, (longest < 0) ? longestAir : 0) + ARRIVE_SLACK;
	const int raidArrive = isMain ? (arriveFrame + RAID_LAG) : arriveFrame;
	const int airArrive = (longest < 0) ? arriveFrame : (arriveFrame + GUNSHIP_LAG);
	for (auto& kv : commits) {
		SCommit& c = kv.second;
		c.planFrame = -1;
		c.releaseFrame = frame;
		if (!isUntimed(c)) {
			c.planFrame = c.isGunship ? airArrive : c.isRaid ? raidArrive : arriveFrame;
			c.stage = c.task->GetLeader()->GetPos(frame);
			c.isStaged = true;  // at its point (where it stands) till its time
			c.releaseFrame = GetReleaseFrame(c, frame, 0);
			c.holdFrames = std::max(GetWalkFrames(c, c.stage), HOLD_MIN_FRAMES);  // the ring (Close)
			c.shiftFrame = -1;
		}
		if ((c.releaseFrame <= frame) && !c.isReleased) {
			Release(c, frame);
		}
	}
	UpdateBoosts(frame);  // the wave counts from now
	return staged;
}

void CSetPiece::Go(const char* reason, int frame)
{
	phase = Phase::GO;
	goFrame = stallFrame = frame;
	++stats.goes;
	rejoins.clear();  // a group reverted before the go doesn't come back after it
	const int staged = Time(frame);
	circuit->LOG("SETPIECE go (%s) after %.1f s: %i staged of %i groups, T %.1f, arrival in %.1f s", reason,
			float(frame - startFrame) / FRAMES_PER_SEC, staged, static_cast<int>(commits.size()), shape.danger,
			float(arriveFrame - frame) / FRAMES_PER_SEC);
	SetLabel();
}

void CSetPiece::Restage(int frame)
{
	// A staged target on the move: each group's point made again (FindStage: where it stands if it is out of reach and
	// nearer than the staging distance, so a group the target comes to stays put); one with none keeps its old point
	stageCentre = shape.centre;
	std::vector<AIFloat3> taken;
	int moved = 0;
	for (auto& kv : commits) {
		SCommit& c = kv.second;
		ISquadTask* task = c.task;
		CCircuitUnit* lead = task->GetLeader();
		if ((lead == nullptr) || IsSteppingBack(c, frame)) {
			continue;  // a step back's point is out of reach already
		}
		if (c.isStaged && IsStageKept(c, frame)) {
			taken.push_back(c.stage);  // at its point, still a good one: it stays (no chase after every move)
			continue;
		}
		const AIFloat3 stage = FindStage(task, nullptr, lead, shape, taken, frame);
		if (!utils::is_valid(stage) || ((GetCommAttack(task) != nullptr) && (shape.GetEdgeDist(stage) > cfg.commReach))) {
			continue;
		}
		taken.push_back(stage);
		if (stage.SqDistance2D(c.stage) > SQUARE(STAGED_DIST)) {
			c.stage = stage;
			c.isStaged = false;
			ForceUpdate(task, frame);
			++moved;
			// Time to get there: the stage end moves back for its walk, up to twice the first budget in all
			stageEndFrame = std::max(stageEndFrame, std::min(maxStageEndFrame,
					frame + static_cast<int>(STAGE_WALK_MOD * GetBackFrames(c, frame)) + STAGE_SLACK));
		}
	}
	circuit->LOG("SETPIECE restage: the target moved, %i of %i groups to new points", moved,
			static_cast<int>(commits.size()));
}

bool CSetPiece::IsStageKept(const SCommit& c, int frame) const
{
	CCircuitUnit* lead = c.task->GetLeader();
	const AIFloat3 front = GetFrontPos(c.task, lead, shape.centre, frame);
	return !IsInMemberReach(shape, front, STAGE_HOLD) && (shape.GetEdgeDist(front) <= GetStageDist(shape) + RESTAGE_KEEP)
			&& IsSafeStage(c.task, nullptr, lead, shape, c.stage);
}

bool CSetPiece::StepBack(SCommit& c, int frame)
{
	// Out of the target's reach (FindStage: where it stands if that is, else on its side), to come back in with the
	// rest: at the go (staging: which waits for it, stage end too), else at its time, no sooner than its walk back +
	// STEP_PAUSE (its later arrival then moves the wave's plan: Retime). It fights nothing on the way (IsSteppingBack).
	// Up to MAX_STEPS; a commander attack's point within comm_reach
	if (c.steps >= MAX_STEPS) {
		return false;
	}
	ISquadTask* task = c.task;
	CCircuitUnit* lead = task->GetLeader();
	const AIFloat3 stage = FindStage(task, nullptr, lead, shape, GetStages(task), frame);
	if (!utils::is_valid(stage) || ((GetCommAttack(task) != nullptr) && (shape.GetEdgeDist(stage) > cfg.commReach))) {
		return false;
	}
	++c.steps;
	++stats.steps;
	c.stepFrame = frame;
	c.stage = stage;
	c.isStaged = false;
	char when[48] = "before the go";
	if (phase == Phase::STAGE) {  // the go waits for it: time to get there
		stageEndFrame = std::max(stageEndFrame,
				frame + static_cast<int>(STAGE_WALK_MOD * GetBackFrames(c, frame)) + STAGE_SLACK);
	} else {
		snprintf(when, sizeof(when), "%.1f s early", float(c.planFrame - frame) / FRAMES_PER_SEC);
		c.isReleased = false;
		c.releaseFrame = GetReleaseFrame(c, frame, STEP_PAUSE);
	}
	ForceUpdate(task, frame);  // it turns back now
	circuit->LOG("SETPIECE step back: a group of %i (%.1f) in contact %s, back to (%.0f, %.0f) to come in with the rest",
			static_cast<int>(task->GetAssignees().size()), task->GetRallyStrength(), when, stage.x, stage.z);
	return true;
}

void CSetPiece::Retime(int frame)
{
	// A timed group that can't make its planned arrival even if it goes now (its route from where it stands; one
	// stepping back: from its point, after its walk there) moves the whole wave's plan back by its delay: the others
	// wait longer (Close holds the ones on their way now early). Late: by SLIP_FRAMES, or SLIP_SHARE of its walk if
	// longer (a long walk's estimate runs further off). Up to MAX_SLIP in all, then a late group is just late; one stuck
	// past it by STUCK_FRAMES more is let go while the rest still pass the start test. Fleeing groups have no plan
	// (UpdateCommits); after a rush, none
	if (rushFrame >= 0) {
		return;
	}
	int slip = 0;
	const IFighterTask* worst = nullptr;
	for (const auto& kv : commits) {
		const SCommit& c = kv.second;
		CCircuitUnit* lead = c.task->GetLeader();
		if ((c.planFrame < 0) || (c.arriveFrame >= 0) || (lead == nullptr) || c.task->IsFleeing(frame)
			|| c.isReinforce)
		{
			continue;
		}
		const bool isBack = !c.isReleased && IsSteppingBack(c, frame);
		const int walk = GetWalkFrames(c, isBack ? c.stage : lead->GetPos(frame));
		const int late = frame + (isBack ? GetBackFrames(c, frame) : 0) + walk - c.planFrame;
		if ((late > slip) && (late >= std::max(SLIP_FRAMES, static_cast<int>(SLIP_SHARE * walk)))) {
			slip = late;
			worst = kv.first;
		}
	}
	if (worst == nullptr) {
		return;
	}
	const ISquadTask* worstTask = commits.find(worst)->second.task;
	const int worstSize = static_cast<int>(worstTask->GetAssignees().size());  // copied: a revert below erases it
	const float worstStrength = worstTask->GetRallyStrength();
	const int budget = MAX_SLIP - slipFrames;
	if ((slip > budget + STUCK_FRAMES) && IsWaveStrong(frame, false, worst)) {
		circuit->LOG("SETPIECE slip: a group of %i (%.1f) %.1f s behind the plan, stuck past the %.0f s cap: let go, the"
				" rest keep their time", worstSize, worstStrength, float(slip) / FRAMES_PER_SEC,
				float(MAX_SLIP) / FRAMES_PER_SEC);
		Revert(worst, "late", frame);
		return;
	}
	slip = std::min(slip, budget);
	if (slip <= 0) {
		return;  // the cap is used: it arrives late
	}
	slipFrames += slip;
	arriveFrame += slip;
	++stats.slips;
	for (auto& kv : commits) {
		SCommit& c = kv.second;
		if ((c.planFrame >= 0) && (c.arriveFrame < 0) && (c.task->GetLeader() != nullptr) && !c.isReinforce) {
			c.planFrame += slip;
		}
	}
	circuit->LOG("SETPIECE slip: a group of %i (%.1f) %.1f s behind the plan, the wave waits for it, arrival in %.1f s",
			worstSize, worstStrength, float(slip) / FRAMES_PER_SEC, float(arriveFrame - frame) / FRAMES_PER_SEC);
	SetLabel();
}

void CSetPiece::Close(int frame)
{
	// The closing ring, from the go: each timed group that hasn't arrived holds its time to contact at the plan's clock
	// (its planned contact - now) or its hold (its walk at the go, HOLD_MIN_FRAMES at least), the less. So it keeps its
	// distance, in time, as the target moves, till the clock comes down to it, then it closes with the slowest group.
	// Waiting, it leaves once its walk from where it stands reaches the clock (sooner when the target moved off it).
	// Its point off its hold by the slip margin (too near: the target came to it; too far: it moved off) moves back or
	// in by the difference, along the line from the centre (straight: the next second corrects it; ~30 degrees round
	// where that isn't safe or is in the members' reach); on its way and early by that much, it stops where it stands
	// (where safe) and waits again. Once per SHIFT_FRAMES a group at most; not a fleeing group, one stepping back, one
	// in contact, nor any after a rush
	if (rushFrame >= 0) {
		return;
	}
	for (auto& kv : commits) {
		SCommit& c = kv.second;
		ISquadTask* task = c.task;
		CCircuitUnit* lead = task->GetLeader();
		if ((c.planFrame < 0) || (c.arriveFrame >= 0) || (lead == nullptr) || task->IsFleeing(frame) || c.isReinforce
			|| IsSteppingBack(c, frame) || IsInContact(task, GetFrontPos(task, lead, shape.centre, frame)))
		{
			continue;
		}
		const AIFloat3& pos = lead->GetPos(frame);
		const int clock = c.planFrame - frame;
		if (!c.isReleased) {
			c.releaseFrame = c.planFrame - GetWalkFrames(c, pos);
			if (c.releaseFrame <= frame) {
				continue;  // its time: it goes (UpdateCommits)
			}
		}
		if ((c.shiftFrame >= 0) && (frame - c.shiftFrame < SHIFT_FRAMES)) {
			continue;
		}
		const AIFloat3& from = c.isReleased ? pos : c.stage;
		const int walk = GetWalkFrames(c, from);
		const int margin = std::max(SLIP_FRAMES, static_cast<int>(SLIP_SHARE * walk));
		if (c.isReleased) {
			if ((walk >= clock - margin) || !IsSafeStage(task, nullptr, lead, shape, pos)) {
				continue;  // on time (late: Retime), or no spot to stop on
			}
			c.isReleased = false;
			c.stage = pos;
			c.isStaged = true;
			c.releaseFrame = c.planFrame - walk;
			c.shiftFrame = frame;
			++ring.stops;
			++stats.ringStops;
			ForceUpdate(task, frame);
			continue;
		}
		const int hold = std::min(clock, c.holdFrames);
		const int off = hold - walk;  // frames of walk to add (back: the target came nearer) or take off (in: it moved off)
		if ((off <= margin) && (off >= -margin)) {
			continue;
		}
		c.shiftFrame = frame;  // tried: not again for SHIFT_FRAMES, either way
		const float radius = GetGroupRadius(task->GetAssignees().size());
		const float dist = from.distance2D(shape.centre);
		const float dx = (from.x - shape.centre.x) / std::max(dist, 1.f);
		const float dz = (from.z - shape.centre.z) / std::max(dist, 1.f);
		const float d = std::max(dist + float(off) / FRAMES_PER_SEC * GetPace(task), 0.f);
		const bool isComm = (GetCommAttack(task) != nullptr);
		AIFloat3 point = -RgtVector;
		for (float angle : {0.f, 0.5f, -0.5f}) {
			const float cs = cosf(angle);
			const float sn = sinf(angle);
			AIFloat3 p(shape.centre.x + (dx * cs - dz * sn) * d, shape.centre.y, shape.centre.z + (dx * sn + dz * cs) * d);
			CTerrainManager::CorrectPosition(p);
			if (!IsInMemberReach(shape, p, CONTACT_SLACK + radius) && IsSafeStage(task, nullptr, lead, shape, p)
				&& (!isComm || (shape.GetEdgeDist(p) <= cfg.commReach)))
			{
				point = p;
				break;
			}
		}
		if (!utils::is_valid(point)) {
			continue;  // backing off: the contact rules see to it; moving in: it leaves sooner instead
		}
		c.stage = point;
		c.isStaged = false;
		ForceUpdate(task, frame);
		if (off > 0) {
			++ring.backs;
			++stats.ringBacks;
			circuit->LOG("SETPIECE ring: a group of %i (%.1f) back %.0f elmos, the target %.1f s nearer than its hold",
					static_cast<int>(task->GetAssignees().size()), task->GetRallyStrength(), point.distance2D(from),
					float(off) / FRAMES_PER_SEC);
		} else {
			++ring.ins;
			++stats.ringIns;
		}
	}
}

void CSetPiece::Join(int frame)
{
	// From the go: a group that has become a candidate since the start (MakeCandidate's tests; a commander through the
	// commander attack's gates) joins, once per run. One that can make the planned arrival (its walk to contact under
	// the clock, before any group arrived and with no rush) is timed into the ring, waiting where it stands; else it
	// walks straight in as a reinforcement on its own walk (in the wave on its way, GetBoost), rather than move the plan
	// back for all: no ring, no slip, no early contact for it. One in contact with the target before any group arrived
	// is left alone (a fight on pulls groups apart, as at the start); after that it joins where it stands. A candidate
	// on straight-line times asks for its maps and joins once they are ready
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	const bool isAnyArrived = std::any_of(commits.begin(), commits.end(), [](const auto& kv) {
		return kv.second.arriveFrame >= 0;
	});
	static std::vector<SCandidate> joins;  // NOTE: micro-opt
	static std::vector<CCircuitUnit*> unrouted;
	joins.clear();
	unrouted.clear();
	const std::vector<AIFloat3> taken;
	ForEachJoiner(frame, [&](ISquadTask* task, CCircuitUnit* lead, CScoutTask* scout) {
		if ((task != nullptr) && (Has(task) || (lateJoins.find(task) != lateJoins.end()))) {
			return;
		}
		if (!isAnyArrived && IsJoinerInContact(task, lead, members, shape, frame)) {
			return;
		}
		SCandidate c;
		if (!MakeCandidate(task, lead, scout, members, shape, false, taken, frame, c)
			|| ((task == nullptr) && (scout == nullptr) && !builderMgr->IsSetPieceFree(lead)))
		{
			return;
		}
		if (c.isRouted) {
			joins.push_back(c);
		} else {
			unrouted.push_back(lead);
		}
	});
	if (!unrouted.empty()) {
		RefreshRoutes(shape.centre, unrouted, frame);
	}
	for (const SCandidate& cand : joins) {
		ISquadTask* task = Commit(cand, frame);
		if (task == nullptr) {
			continue;
		}
		lateJoins.insert(task);
		SCommit& c = commits[task];
		c.stage = cand.lead->GetPos(frame);
		c.isStaged = true;
		const int walk = GetWalkFrames(c, c.stage);
		const int plan = arriveFrame + (c.isGunship ? GUNSHIP_LAG : c.isRaid ? RAID_LAG : 0);
		c.isReinforce = (rushFrame >= 0) || isAnyArrived || (frame + walk > plan);
		c.planFrame = c.isReinforce ? (frame + walk) : plan;
		c.holdFrames = std::max(walk, HOLD_MIN_FRAMES);
		c.shiftFrame = -1;
		c.releaseFrame = c.planFrame - walk;
		if (c.releaseFrame <= frame) {
			Release(c, frame);
		}
		++stats.lateJoins;
		circuit->LOG("SETPIECE join: a group of %i (%.1f), %s, contact in %.1f s",
				static_cast<int>(task->GetAssignees().size()), task->GetRallyStrength(),
				c.isReinforce ? "a reinforcement (it can't make the plan)" : "timed into the ring",
				float(walk) / FRAMES_PER_SEC);
	}
}

void CSetPiece::Rush(SCommit& chased, int frame)
{
	// A group caught after the go: every group goes now, each on its own walk (it stays in the wave: GetBoost), and the
	// ring and the slips stop
	rushFrame = frame;
	++stats.rushes;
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
		c.releaseFrame = frame;
		if (!c.isReleased) {
			Release(c, frame);
			released += (&c != &chased) ? 1 : 0;
		}
	}
	circuit->LOG("SETPIECE rush: a group of %i (%.1f) caught in contact after the go, every group goes now (%i more"
			" released)", static_cast<int>(chased.task->GetAssignees().size()), chased.task->GetRallyStrength(), released);
	SetLabel();
}

void CSetPiece::Revert(const IFighterTask* task, const char* reason, int frame)
{
	auto it = commits.find(task);
	if (it == commits.end()) {
		return;
	}
	ISquadTask* group = it->second.task;
	circuit->LOG("SETPIECE revert (%s): a group of %i (%.1f)", reason, static_cast<int>(group->GetAssignees().size()),
			group->GetRallyStrength());
	if (strcmp(reason, "late") == 0) {
		++reverts.late;
	} else if (strcmp(reason, "engaged") == 0) {
		++reverts.engaged;
	} else if (strcmp(reason, "pick") == 0) {
		++reverts.pick;
	} else if (strcmp(reason, "protect") == 0) {
		++reverts.protect;
	}
	if ((GetCommAttack(group) == nullptr) && (phase == Phase::STAGE) && !it->second.isRejoined) {
		rejoins[task] = group;
	} else if (phase == Phase::GO) {
		lateJoins.insert(task);  // let go after the go: no late join back in (Join)
	}
	commits.erase(it);
	LetGo(group, frame);
}

void CSetPiece::LetGo(ISquadTask* task, int frame)
{
	task->SetHoldFire(false);
	CAttackTask* attack = GetCommAttack(task);
	if (attack != nullptr) {
		attack->EndComm(CommEnd::SET_PIECE);  // the commander back to its jobs (at its next update)
	}
	ForceUpdate(task, frame);
}

void CSetPiece::End(const char* reason, EndKind kind, int frame)
{
	// Its members on cooldown: cooldown_sec, doubled after each abandon (no go, stall) in a row on this target (up to
	// 4x, away 8x), reset by a kill. This target's streak: the cooldown (or history) with half its threat
	float threat = 0.f;
	for (const auto& kv : seenThreats) {
		threat += kv.second;
	}
	int streak = 0;
	for (auto it = cooldowns.begin(); it != cooldowns.end(); ++it) {
		float shared = 0.f;
		for (const auto& kv : seenThreats) {
			if (it->threats.find(kv.first) != it->threats.end()) {
				shared += kv.second;
			}
		}
		if (shared >= SHARE * threat) {
			streak = it->streak;
			cooldowns.erase(it);
			break;
		}
	}
	if (kind == EndKind::KILL) {
		streak = 0;
	}
	const int cooldown = cfg.cooldownFrames << streak;
	if (kind == EndKind::ABANDON) {
		streak = std::min(streak + 1, shape.isHome ? MAX_STREAK : MAX_AWAY_STREAK);
	}
	cooldowns.push_back({std::move(seenThreats), frame + cooldown, streak});
	seenThreats.clear();
	++((kind == EndKind::KILL) ? stats.kills : (kind == EndKind::ABANDON) ? stats.abandons : stats.others);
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
	circuit->LOG("SETPIECE end (%s) after %.1f s: %s, %i groups left, %i members left (P %.1f vs T %.1f, %.1f of it from"
			" %i enemies around it; at the start P %.1f vs T %.1f, %.1f around), %i killed%s; ring: %i back, %i in, %i"
			" stopped%s; cooldown %.0f s", reason,
			float(frame - startFrame) / FRAMES_PER_SEC, (goFrame >= 0) ? "went" : "no go",
			static_cast<int>(commits.size()), static_cast<int>(members.size()), lastPower, shape.danger, shape.outside,
			shape.outsideCount, startPower, startDanger, startOutside, kills, spreadText, ring.backs, ring.ins, ring.stops,
			(rushFrame >= 0) ? ", rushed" : "", float(cooldown) / FRAMES_PER_SEC);
	if (cfg.isChat && IsLive()) {
		ChatEnd(reason, frame);
	}
	// Its groups decide again at once; its commanders go back to their jobs
	for (const auto& kv : commits) {
		LetGo(kv.second.task, frame);
	}
	commits.clear();
	rejoins.clear();
	members.clear();
	firstIds.clear();
	lateJoins.clear();
	phase = Phase::OFF;
	ClearLabel();
}

void CSetPiece::ChatEnd(const char* reason, int frame) const
{
	// Public chat, as the AI's other reports ("/say": Game_sendTextMessage only runs "/" commands). The engine sends it
	// as the player hosting the AI, so the text says whose it is. It cuts a message at CHAT_LEN: the outcome, then the
	// numbers, then (a no go, no groups) what its groups were doing, each a message of its own
	char why[96];
	const char* detail = nullptr;
	std::string revertText;
	if (strcmp(reason, "cleared") == 0) {
		snprintf(why, sizeof(why), "success, the target is cleared");
	} else if (strcmp(reason, "lost") == 0) {
		snprintf(why, sizeof(why), "ended, the target was lost from sight");
	} else if (strcmp(reason, "abandon") == 0) {
		snprintf(why, sizeof(why), "aborted, our power fell under %.2gx the threat", cfg.abandonRatio);
	} else if (strcmp(reason, "no go") == 0) {
		snprintf(why, sizeof(why), "aborted, not enough strength at the staging points in time");
		detail = noGoText;
	} else if (strcmp(reason, "stall") == 0) {
		snprintf(why, sizeof(why), "aborted, it stalled (no fight for %.0f s)",
				float(cfg.stallFrames) / FRAMES_PER_SEC);
	} else if (strcmp(reason, "left") == 0) {
		snprintf(why, sizeof(why), "aborted, the target moved away");
	} else if (strcmp(reason, "no groups") == 0) {
		snprintf(why, sizeof(why), "aborted, all its groups were let go or lost");
		revertText = GetRevertText();
		detail = revertText.c_str();
	} else if (strcmp(reason, "yield") == 0) {
		snprintf(why, sizeof(why), "aborted, it gave way to a target on our ground");
	} else {
		snprintf(why, sizeof(why), "ended (%s)", reason);
	}
	const int teamId = circuit->GetTeamId();
	auto say = [this](const char* line) {
		char text[CHAT_LEN + 8];
		snprintf(text, sizeof(text), "/say %.*s", CHAT_LEN, line);
		circuit->GetGame()->SendTextMessage(text, 0);
	};
	char line[256];
	snprintf(line, sizeof(line), "<CircuitAI> Team %i set piece attack: %s", teamId, why);
	say(line);
	snprintf(line, sizeof(line), "<CircuitAI> Team %i: power %.0f (start %.0f) vs threat %.0f (start %.0f; %.0f of it"
			" around the target), %i killed, %.0f s", teamId, lastPower, startPower, shape.danger, startDanger,
			shape.outside, kills, float(frame - startFrame) / FRAMES_PER_SEC);
	say(line);
	if ((detail != nullptr) && (detail[0] != '\0')) {
		snprintf(line, sizeof(line), "<CircuitAI> Team %i: %s", teamId, detail);
		say(line);
	}
}

bool CSetPiece::IsInContact(const ISquadTask* task, const AIFloat3& front) const
{
	// Fighting a member, or a member's weapons reach its front (+ slack). Not our reach of it: a waiting group holds
	// its fire on members out of theirs (IsHeldFire, and its units return fire only), and opens no fight
	const CEnemyInfo* target = task->GetTarget();
	return ((target != nullptr) && IsMember(target->GetId()) && task->IsFighting())
			|| IsInMemberReach(shape, front, CONTACT_SLACK);
}

bool CSetPiece::IsPulledAway(const ISquadTask* task, int frame) const
{
	// Its pick: an armed enemy outside the target. In passing while the armed enemies outside it around the group (its
	// range + PICK_REACH of the leader; the pick itself wherever it is) stay under pass_share of its strength
	const CEnemyInfo* target = task->GetTarget();
	if ((target == nullptr) || IsMember(target->GetId()) || (target->GetThreat() <= 0.f)) {
		return false;
	}
	CCircuitUnit* lead = task->GetLeader();
	const AIFloat3& pos = lead->GetPos(frame);
	const float sqReach = SQUARE(lead->GetCircuitDef()->GetMaxRange() + PICK_REACH);
	float outside = (pos.SqDistance2D(target->GetPos()) < sqReach) ? 0.f : target->GetThreat();
	for (const auto& kv : circuit->GetEnemyInfos()) {
		const CEnemyInfo* e = kv.second;
		if (!e->IsHidden() && (e->GetThreat() > 0.f) && !IsMember(kv.first) && (pos.SqDistance2D(e->GetPos()) < sqReach)) {
			outside += e->GetThreat();
		}
	}
	return outside >= cfg.passShare * GetBase(task);
}

bool CSetPiece::IsOutsideInReach(const ISquadTask* task, CCircuitUnit* lead, int frame) const
{
	// Armed, seen, of known type (as members are), not one of the target's; its weapons (air: for a flying group) to
	// the group: its leader + a group radius, + CONTACT_SLACK
	const AIFloat3& pos = lead->GetPos(frame);
	const float slack = GetGroupRadius(task->GetAssignees().size()) + CONTACT_SLACK;
	const CCircuitDef::RangeType type = lead->GetCircuitDef()->IsAbleToFly() ? CCircuitDef::RangeType::AIR
			: CCircuitDef::RangeType::LAND;
	for (const auto& kv : circuit->GetEnemyInfos()) {
		const CEnemyInfo* e = kv.second;
		const CCircuitDef* edef = e->GetCircuitDef();
		if (e->IsHidden() || (e->GetThreat() <= 0.f) || (edef == nullptr) || IsMember(kv.first)) {
			continue;
		}
		if (pos.SqDistance2D(e->GetPos()) < SQUARE(edef->GetMaxRange(type) + slack)) {
			return true;
		}
	}
	return false;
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
				" %i:%02i", code(color.r), code(color.g), code(color.b), teamId, startPower, shape.danger, sec / 60, sec % 60);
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
	if ((stats.starts == 0) && (stats.contactSkips == 0) && (phase == Phase::OFF)) {
		return;
	}
	circuit->LOG("SETPIECE minute: %i starts (%i staged), %i goes; ends: %i cleared, %i abandoned, %i other; %i"
			" arrivals, %i step backs, %i slips; ring: %i back, %i in, %i stopped, %i rushes; %i late joins; arrival"
			" spread %.1f s average, %.1f s max over %i; %i target-seconds skipped (one of ours in contact)%s",
			stats.starts, stats.staged, stats.goes, stats.kills, stats.abandons, stats.others, stats.arrivals, stats.steps,
			stats.slips, stats.ringBacks, stats.ringIns, stats.ringStops, stats.rushes, stats.lateJoins,
			(stats.spreads > 0) ? stats.spreadSum / stats.spreads : 0.f, stats.spreadMax, stats.spreads,
			stats.contactSkips, (phase != Phase::OFF) ? "; one running" : "");
	stats = SStats();
}

} // namespace circuit
