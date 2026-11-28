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
#include <numeric>

namespace circuit {

using namespace springai;

static constexpr int SEEN_FRAMES = FRAMES_PER_SEC * 10;  // a mobile counts seen this recently; members drop out after
static constexpr size_t MAX_BLOBS = 8;
static constexpr float MERGE_DIST = 1600.f;  // blobs with seeds this close are one target
static constexpr float JOIN_DIST = 800.f;  // an armed enemy this near the centre joins the target
static constexpr int ABANDON_GRACE = FRAMES_PER_SEC * 3;  // P under abandon_ratio x T this long abandons
static constexpr float SHARE = 0.5f;  // the same target as a cooldown (or a raid incident) from this share on; half of T
static constexpr float STAGE_MARGIN = 200.f;  // staging points stand this far outside the target's reach
static constexpr float STAGE_REACH = 2000.f;  // staging points stand within this past the target's reach
static constexpr float STAGE_WALK_MOD = 1.5f;  // a staged set piece not gone by this x the slowest walk ...
static constexpr int STAGE_SLACK = FRAMES_PER_SEC * 10;  // ... + this is abandoned (paths run past the straight line)
static constexpr float STAGED_DIST = 200.f;  // a group this near its staging point has staged
static constexpr float PARKED_DIST = 200.f;  // a target that moves less than this ...
static constexpr int PARKED_FRAMES = FRAMES_PER_SEC * 5;  // ... in this long is parked
static constexpr int MOVED_FRAMES = FRAMES_PER_SEC * 2;  // a parked target on the move this long: the go (staging)
static constexpr float LEFT_DIST = 1500.f;  // it ends once this far from its start (one on our ground: and off it)
static constexpr float MIN_RADIUS = 1000.f;  // R from the target's edge: at least this ...
static constexpr float RADIUS_MARGIN = 250.f;  // ... and its range + this; a present group keeps R + this
static constexpr int ARRIVE_SLACK = FRAMES_PER_SEC;  // the planned arrival: after the longest walk + this
static constexpr int RAID_LAG = FRAMES_PER_SEC * 2;  // ground raid groups (raiders, scouts) this long after the rest
static constexpr int GUNSHIP_LAG = FRAMES_PER_SEC * 3;  // gunships arrive this long after the ground wave
static constexpr int LATE_FRAMES = FRAMES_PER_SEC * 5;  // an arrival this late is logged as late
static constexpr int EARLY_FRAMES = FRAMES_PER_SEC * 3;  // a contact this long before its plan, none there yet: early
static constexpr int MAX_STEPS = 2;  // step backs per group (early contacts); the next early contact starts the fight
static constexpr int STEP_PAUSE = FRAMES_PER_SEC * 2;  // a group stepping back waits at least this at its new point
static constexpr int STEP_GRACE = FRAMES_PER_SEC * 10;  // its contacts on the way back don't count, up to this long
static constexpr int SLIP_FRAMES = FRAMES_PER_SEC * 3;  // a timed group this far behind the plan moves the wave's ...
static constexpr int MAX_SLIP = FRAMES_PER_SEC * 30;  // ... by its delay, up to this in all
static constexpr float CONTACT_SLACK = 100.f;  // contact: within the longer range of the two + this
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
	for (const auto& kv : circuit->GetTeamUnits()) {
		if (kv.second->GetCircuitDef()->IsRoleComm() && !kv.second->IsDead()) {
			fn(static_cast<ISquadTask*>(nullptr), kv.second, static_cast<CScoutTask*>(nullptr));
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
	auto it = commits.find(task);
	if (it == commits.end()) {
		return -RgtVector;
	}
	const bool isWaiting = (phase == Phase::STAGE) || (circuit->GetLastFrame() < it->second.releaseFrame);
	return isWaiting ? it->second.stage : AIFloat3(-RgtVector);
}

AIFloat3 CSetPiece::GetGoal(const IFighterTask* task) const
{
	return Has(task) ? shape.centre : AIFloat3(-RgtVector);
}

bool CSetPiece::IsTargetMember(const IFighterTask* task, const CEnemyInfo* enemy) const
{
	return IsMember(enemy->GetId()) && Has(task) && !utils::is_valid(GetWait(task));
}

float CSetPiece::GetPresentStrength(const IFighterTask* task) const
{
	// Raw strength (GetRallyStrength), as the commander's flee weighs its cover
	auto it = commits.find(task);
	if ((phase != Phase::GO) || (it == commits.end())) {
		return 0.f;
	}
	float sum = it->second.isPresent ? 0.f : it->second.task->GetRallyStrength();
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
	commits.erase(task);
	rejoins.erase(task);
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
		}
		if (m.isTurret && (ePos.distance2D(s.centre) < s.reach + m.range + STAGE_REACH)) {
			s.turrets.emplace_back(ePos, m.range);
		}
	}
	return s;
}

void CSetPiece::AddJoiners(Members& list, const AIFloat3& centre, int frame) const
{
	if (!utils::is_valid(centre)) {
		return;
	}
	for (const auto& kv : circuit->GetEnemyInfos()) {
		SMember m;
		if ((list.find(kv.first) == list.end()) && (kv.second->GetPos().SqDistance2D(centre) < SQUARE(JOIN_DIST))
			&& GetMemberInfo(kv.second, frame, m))
		{
			m.isJoiner = true;
			list.emplace(kv.first, m);
		}
	}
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
	for (size_t i = 0; i < targets.size(); ++i) {
		if (!targets[i].empty()) {
			AddJoiners(targets[i], MakeShape(targets[i], frame).centre, frame);  // as the first second of its run would
			picks.emplace_back(&targets[i], MakeShape(targets[i], frame));
			picks.back().second.isHome = (i < homeCount);
		}
	}
	std::sort(picks.begin(), picks.end(), [](const auto& a, const auto& b) {
		return (a.second.isHome != b.second.isHome) ? a.second.isHome : (a.second.danger > b.second.danger);
	});
	const AIFloat3& basePos = circuit->GetSetupManager()->GetBasePos();
	const float baseRange = circuit->GetMilitaryManager()->GetBaseDefRange();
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
		const bool isStagedPick = s.isParked && (s.range + STAGE_MARGIN <= cfg.stageDist)
				&& (s.centre.SqDistance2D(basePos) > SQUARE(baseRange));
		TouchRoutes(s.centre, frame);  // its maps (if any) are read: kept, not made again
		float power;
		if (!CollectCandidates(list, s, isStagedPick, frame, groups, power)) {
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
	float base = 0.f;
	size_t count = 0;
	for (const SJoiner& j : ours) {
		if (!(j.isComm && !s.isHome) && (s.GetEdgeDist(j.pos) <= (j.isComm ? cfg.commReach : cfg.reach))) {
			base += j.base;
			count += j.count;
		}
	}
	return base * circuit->GetThreatMap()->GetCountMod(count);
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
		std::vector<SCandidate>& out, float& outP) const
{
	out.clear();
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	ForEachJoiner(frame, [&](ISquadTask* task, CCircuitUnit* lead, CScoutTask* scout) {
		SCandidate c;
		if (MakeCandidate(task, lead, scout, list, s, isStagedPick, frame, c)
			&& ((task != nullptr) || (scout != nullptr) || builderMgr->IsSetPieceFree(lead)))  // commanders: through the
		{                                                                                    // commander attack's gates
			out.push_back(c);
		}
	});
	// Some group's own pick would take it: not a set piece. P: one count bonus for all their units
	float base = 0.f;
	size_t count = 0;
	bool isAnyGroup = false;
	for (const SCandidate& c : out) {
		if (c.isAntiHeavy) {
			continue;
		}
		base += c.base;
		count += c.count;
		if (c.task != nullptr) {
			if (!c.task->IsRejectedAt(s.centre, c.task->GetSafeThreat())) {
				return false;
			}
			isAnyGroup = true;
		}
	}
	outP = base * circuit->GetThreatMap()->GetCountMod(count);
	return isAnyGroup;
}

bool CSetPiece::MakeCandidate(ISquadTask* task, CCircuitUnit* lead, CScoutTask* scout, const Members& list,
		const SShape& s, bool isStagedPick, int frame, SCandidate& out) const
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
	// Its point within gather_sec at its pace: its staging point (a commander's within comm_reach too: its leash), else
	// contact (GetContactSec)
	const float speed = std::max(isUnit ? cdef->GetSpeed() : task->GetLowestSpeed(), 1.f);
	const float range = cdef->GetMaxRange();
	out.stage = -RgtVector;
	if (isStagedPick) {
		out.stage = FindStage(task, scout, lead, isUnit ? range : task->GetHighestRange(), s, frame);
		if (!utils::is_valid(out.stage) || (isComm && (s.GetEdgeDist(out.stage) > cfg.commReach))) {
			return false;
		}
		// Both off its route to the centre (the staging point is on its side): to the point, the route there less the
		// rest of it; from there to contact
		const float stageSec = GetCentreSec(s, lead, out.stage, speed);
		out.walkSec = std::max(GetCentreSec(s, lead, pos, speed) - stageSec, pos.distance2D(out.stage) / speed);
		out.goSec = GetContactSec(s, lead, out.stage, speed);
	} else {
		out.walkSec = out.goSec = GetContactSec(s, lead, pos, speed);
	}
	if (out.walkSec > cfg.gatherSec) {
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

AIFloat3 CSetPiece::FindStage(const ISquadTask* task, const CScoutTask* scout, CCircuitUnit* lead, float range,
		const SShape& s, int frame) const
{
	// On its side, STAGE_MARGIN outside both the target's reach and its own range of the target's edge (it opens no
	// fight from there), else up to ~60 degrees round either way: a spot it can stand on, out of every outside enemy
	// turret's range + STAGE_MARGIN, and safe for its own strength (a scout: its scout task's danger test; a
	// commander: its commander attack's gates)
	const AIFloat3& pos = lead->GetPos(frame);
	const float dist = std::max(pos.distance2D(s.centre), 1.f);
	const float stageDist = std::max(s.reach, s.spread + range) + STAGE_MARGIN;
	const float dx = (pos.x - s.centre.x) / dist;
	const float dz = (pos.z - s.centre.z) / dist;
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	for (float angle : {0.f, 0.5f, -0.5f, 1.f, -1.f}) {
		const float c = cosf(angle);
		const float sn = sinf(angle);
		AIFloat3 p(s.centre.x + (dx * c - dz * sn) * stageDist, s.centre.y, s.centre.z + (dx * sn + dz * c) * stageDist);
		CTerrainManager::CorrectPosition(p);
		const bool isCovered = std::any_of(s.turrets.begin(), s.turrets.end(), [&p](const auto& t) {
			return p.SqDistance2D(t.first) < SQUARE(t.second + STAGE_MARGIN);
		});
		if (!isCovered && terrainMgr->CanMoveToPos(lead->GetArea(), p)
			&& ((task == nullptr) || !task->IsRejectedAt(p, task->GetSafeThreat()))
			&& ((scout == nullptr) || !scout->IsInDanger(lead, p)))
		{
			return p;
		}
	}
	return -RgtVector;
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
	members = list;
	shape = s;
	startCentre = s.centre;
	isStaged = isStagedPick;
	phase = isStaged ? Phase::STAGE : Phase::GO;
	startFrame = frame;
	goFrame = isStaged ? -1 : frame;
	stallFrame = frame;
	movedFrame = -1;
	minLate = maxLate = 0;
	timedArrivals = kills = 0;
	slipFrames = 0;
	startPower = lastPower = power;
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
	// The wave's arrival: staged, the last to its point then the longest walk in; straight in, the longest walk in
	const float etaSec = (isStaged ? walkSec + goSec : walkSec) + float(ARRIVE_SLACK) / FRAMES_PER_SEC;
	arriveFrame = frame + static_cast<int>(etaSec * FRAMES_PER_SEC);
	stageEndFrame = frame + static_cast<int>(STAGE_WALK_MOD * walkSec * FRAMES_PER_SEC) + STAGE_SLACK;
	++stats.starts;
	if (isStaged) {
		++stats.staged;
	}
	circuit->LOG("SETPIECE start%s: %s, %s, P %.1f vs T %.1f (x%.2f), %i groups (%i scouts), %i members (range %.0f,"
			" %s) at (%.0f, %.0f), arrival in %.0f s", cfg.isLogOnly ? " (log only)" : "", s.isHome ? "home" : "away",
			isStaged ? "staged" : "straight in", power, s.danger, GetStartRatio(s), static_cast<int>(groups.size()),
			scouts, static_cast<int>(members.size()), s.range, s.isParked ? "parked" : "moving", s.centre.x, s.centre.z,
			etaSec);
	if (IsLive()) {
		for (const SCandidate& c : groups) {
			Commit(c, frame);
		}
		if (!isStaged) {
			Time(false, frame);  // the nearer groups wait where they stand, so the wave arrives together
		}
	}
	SetLabel();
}

void CSetPiece::Commit(const SCandidate& c, int frame)
{
	ISquadTask* task = c.task;
	if (c.scout != nullptr) {  // a scout: a raid group of its own (a raid stint)
		task = c.scout->StartRaidStint(c.lead);
	} else if (task == nullptr) {  // a commander: a commander attack of its own, with no target yet
		task = circuit->GetBuilderManager()->StartSetPieceAttack(c.lead);
		if (task == nullptr) {
			return;
		}
	}
	SCommit& commit = commits[task];
	commit = SCommit();
	commit.task = task;
	commit.stage = isStaged ? c.stage : c.lead->GetPos(frame);  // straight in: it waits where it stands till its time
	commit.isStaged = !isStaged;
	commit.lastDist = c.lead->GetPos(frame).distance2D(shape.centre);
	commit.isGunship = c.isGunship;
	commit.isRaid = !c.isGunship && (task->GetFightType() == IFighterTask::FightType::RAID);
	commit.isScout = commit.isRaid && circuit->GetMilitaryManager()->IsScoutStint(task->GetLeader());
	commit.isAntiHeavy = c.isAntiHeavy;
	ForceUpdate(task, frame);  // its next decision is the set piece's: to its staging point, or wait for its time
}

void CSetPiece::UpdateTarget(int frame)
{
	// Members: a destroyed one leaves the enemy list at once (a kill); one unseen for SEEN_FRAMES drops out
	for (auto it = members.begin(); it != members.end();) {
		const CEnemyInfo* e = circuit->GetEnemyInfo(it->first);
		if (e == nullptr) {
			++kills;
			it = members.erase(it);
		} else if (!GetMemberInfo(e, frame, it->second)) {
			it = members.erase(it);
		} else {
			++it;
		}
	}
	if (members.empty()) {
		if (kills > 0) {
			End("cleared", EndKind::KILL, frame);
		} else {
			End("lost", EndKind::OTHER, frame);
		}
		return;
	}
	AddJoiners(members, shape.centre, frame);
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
	// The wave's plan first: a timed group behind it moves it back, and the ones now early wait (Retime)
	if (phase == Phase::GO) {
		Retime(frame);
	}
	// Each group: the protect took it, or its pick pulls it away (before its first contact); its contact (early, while
	// no group is there yet: it steps back), staging, release and presence
	static std::vector<std::pair<const IFighterTask*, const char*>> gone;  // NOTE: micro-opt
	gone.clear();
	const bool isAnyArrived = std::any_of(commits.begin(), commits.end(), [](const auto& kv) {
		return kv.second.arriveFrame >= 0;
	});
	bool isContact = false;
	bool isFightOn = false;  // an early contact that can't step back: the fight starts, everyone goes
	bool isApproach = false;
	bool isPending = false;  // a timed group waiting for its time (held, or back from a step back)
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
		bool isTouch = IsInContact(task, frame);
		if ((c.arriveFrame < 0) && !isTouch && !c.isAntiHeavy && !c.isScout && IsPulledAway(task, frame)) {
			gone.emplace_back(task, "pick");
			continue;
		}
		if (isTouch && (c.stepFrame >= 0) && !c.isStaged && (frame - c.stepFrame < STEP_GRACE)) {
			isTouch = false;  // stepping back: still leaving the contact it stepped back from
		}
		if (isTouch && (c.arriveFrame < 0) && !isAnyArrived
			&& ((phase == Phase::STAGE) || (c.isTimed && (frame < c.planFrame - EARLY_FRAMES))))
		{
			if (StepBack(c, frame)) {
				isTouch = false;  // not the fight's start: it comes back in with the rest
			} else {
				isFightOn = true;
			}
		}
		if (isTouch && (phase == Phase::GO) && (frame < c.releaseFrame)) {
			c.releaseFrame = frame;  // waiting and in contact near its time: it joins now
		}
		const bool isWaiting = (phase == Phase::STAGE) || (frame < c.releaseFrame);
		if (!isWaiting && !c.isReleased) {
			Release(c, frame);  // a timed one, at its time
		}
		if (isTouch && !isWaiting && (c.arriveFrame < 0)) {
			c.arriveFrame = frame;
			++stats.arrivals;
			const int late = frame - ((c.planFrame >= 0) ? c.planFrame : arriveFrame);
			if (c.isTimed) {
				minLate = (timedArrivals == 0) ? late : std::min(minLate, late);
				maxLate = (timedArrivals == 0) ? late : std::max(maxLate, late);
				++timedArrivals;
			}
			circuit->LOG("SETPIECE arrive%s: a group of %i (%.1f) after %.1f s, %+.1f s from the plan",
					(c.isTimed && (late > LATE_FRAMES)) ? " late" : "", static_cast<int>(task->GetAssignees().size()),
					task->GetRallyStrength(), float(frame - startFrame) / FRAMES_PER_SEC, float(late) / FRAMES_PER_SEC);
		}
		const AIFloat3& pos = lead->GetPos(frame);
		const float dist = pos.distance2D(shape.centre);
		c.isStaged = utils::is_valid(c.stage) && (pos.SqDistance2D(c.stage) < SQUARE(STAGED_DIST));
		c.isPresent = !isWaiting && !task->IsFleeing(frame)
				&& shape.IsInZone(pos, c.isPresent ? RADIUS_MARGIN : 0.f);
		isPending |= (phase == Phase::GO) && isWaiting && c.isTimed;
		isContact |= isTouch;
		isApproach |= !isWaiting && (isTouch || (dist < c.lastDist - APPROACH_DIST));
		c.lastDist = dist;
	}
	for (const auto& g : gone) {
		Revert(g.first, g.second, frame);
	}
	if (commits.empty()) {
		End("no groups", EndKind::OTHER, frame);
		return;
	}
	// The routes, while a walk is still read: the rejoins and the go's timing while staging, then the re-timing till
	// every timed group has arrived
	std::vector<CCircuitUnit*> leads;
	for (const auto& kv : commits) {
		const SCommit& c = kv.second;
		if ((c.task->GetLeader() != nullptr) && ((phase == Phase::STAGE) || (c.isTimed && (c.arriveFrame < 0)))) {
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
		// A group reverted once may come back, before the go
		for (auto it = rejoins.begin(); it != rejoins.end();) {
			ISquadTask* task = it->second;
			SCandidate c;
			if (!MakeCandidate(task, task->GetLeader(), nullptr, members, shape, true, frame, c)) {
				++it;
				continue;
			}
			Commit(c, frame);
			commits[task].isRejoined = true;
			circuit->LOG("SETPIECE rejoin: a group of %i (%.1f)", static_cast<int>(task->GetAssignees().size()),
					task->GetRallyStrength());
			it = rejoins.erase(it);
		}
		// An early contact that can't step back starts the fight: everyone goes at once
		if (isFightOn) {
			Go("contact", true, frame);
			return;
		}
		// A parked target on the move for MOVED_FRAMES: the plan's points are off, so all go now, timed from where they
		// stand
		if (!shape.isParked) {
			if (movedFrame < 0) {
				movedFrame = frame;
			} else if (frame - movedFrame >= MOVED_FRAMES) {
				Go("moved", false, frame);
				return;
			}
		} else {
			movedFrame = -1;
		}
		// The go: every group at its staging point, and the staged groups pass the start test. At stage end the groups
		// not there yet are let go, and the rest go if they pass it, else no go
		const bool isStageEnd = (frame >= stageEndFrame);
		std::vector<const IFighterTask*> late;
		CThreatMap* threatMap = circuit->GetThreatMap();
		float stagedBase = 0.f;
		size_t stagedCount = 0;
		const ISquadTask* strongest = nullptr;
		for (const auto& kv : commits) {
			const SCommit& c = kv.second;
			if (!c.isStaged) {
				late.push_back(kv.first);
				continue;
			}
			if (c.isAntiHeavy || c.task->IsFleeing(frame)) {
				continue;
			}
			stagedBase += GetBase(c.task);
			stagedCount += c.task->GetAssignees().size();
			if ((GetCommAttack(c.task) == nullptr) && ((strongest == nullptr) || (GetBase(c.task) > GetBase(strongest)))) {
				strongest = c.task;
			}
		}
		if (!late.empty() && !isStageEnd) {
			return;  // waiting for the rest
		}
		for (const IFighterTask* task : late) {
			Revert(task, "late", frame);
		}
		if (commits.empty()) {
			End("no groups", EndKind::OTHER, frame);
		} else if (IsStrongEnough(stagedBase * threatMap->GetCountMod(stagedCount), shape, strongest)) {
			Go(late.empty() ? "ready" : "ready, late ones let go", false, frame);
		} else if (isStageEnd) {
			End("no go", EndKind::ABANDON, frame);
		}
		return;
	}

	if (isFightOn) {  // an early contact that can't step back: the fight is on, everyone still waiting goes
		int sent = 0;
		for (auto& kv : commits) {
			SCommit& c = kv.second;
			if (!c.isReleased) {
				c.releaseFrame = frame;
				Release(c, frame);
				++sent;
			}
		}
		circuit->LOG("SETPIECE fight on: an early contact with no step back left, %i waiting groups sent in", sent);
		UpdateBoosts(frame);
	}
	// The fight: some group in contact or walking in, or one waiting for its time; else a stall (a failed plan, as an
	// abandon)
	if (isContact || isApproach || isPending) {
		stallFrame = frame;
	} else if (frame - stallFrame >= cfg.stallFrames) {
		End("stall", EndKind::ABANDON, frame);
		return;
	}
	if ((shape.centre.SqDistance2D(startCentre) > SQUARE(LEFT_DIST)) && (!shape.isHome || !IsHeldAt(shape.centre))) {
		End("left", EndKind::OTHER, frame);
	}
}

float CSetPiece::UpdateBoosts(int frame)
{
	// P: every committed group (anti-heavy squads add none), one stepping back too: its escape is brief, and an abandon
	// on that dip would rout the rest. The wave: the released groups present and, from the go, the timed ones on their
	// way, so the first one released (the farthest) doesn't judge the target alone; gunships count gunships only
	auto isWave = [frame](const SCommit& c) {
		return c.isPresent || (c.isTimed && !c.task->IsFleeing(frame));
	};
	CThreatMap* threatMap = circuit->GetThreatMap();
	float base = 0.f, waveBase = 0.f, airBase = 0.f;
	size_t count = 0, waveCount = 0, airCount = 0;
	for (const auto& kv : commits) {
		const SCommit& c = kv.second;
		if (c.isAntiHeavy) {
			continue;
		}
		const float b = GetBase(c.task);
		const size_t n = c.task->GetAssignees().size();
		base += b;
		count += n;
		if (isWave(c)) {
			waveBase += b;
			waveCount += n;
			if (c.isGunship) {
				airBase += b;
				airCount += n;
			}
		}
	}
	for (auto& kv : commits) {
		SCommit& c = kv.second;
		c.boost = 1.f;
		if (c.isAntiHeavy || !c.isReleased) {
			continue;
		}
		float sum = c.isGunship ? airBase : waveBase;
		size_t n = c.isGunship ? airCount : waveCount;
		if (!isWave(c)) {  // always with itself
			sum += GetBase(c.task);
			n += c.task->GetAssignees().size();
		}
		c.boost = std::max(sum * threatMap->GetCountMod(n) / std::max(c.task->GetSafeThreat(), 1e-3f), 1.f);
	}
	return base * threatMap->GetCountMod(count);
}

void CSetPiece::Release(SCommit& c, int frame)
{
	c.isReleased = true;
	ForceUpdate(c.task, frame);
}

int CSetPiece::GetWalkFrames(const SCommit& c, const AIFloat3& from) const
{
	CCircuitUnit* lead = c.task->GetLeader();
	const float speed = std::max(c.task->GetLowestSpeed(), 1.f);
	return static_cast<int>(GetContactSec(shape, lead, from, speed) * FRAMES_PER_SEC);
}

int CSetPiece::GetBackFrames(const SCommit& c, int frame) const
{
	if (c.isStaged) {
		return 0;
	}
	const float speed = std::max(c.task->GetLowestSpeed(), 1.f);
	return static_cast<int>(c.task->GetLeader()->GetPos(frame).distance2D(c.stage) / speed * FRAMES_PER_SEC);
}

int CSetPiece::Time(bool isNow, int frame)
{
	// Each group's walk to contact from where it stands (its route, at its pace; staged: from its staging point): all
	// arrive after the longest + 1 s, ground raid groups 2 s after the rest of the ground wave (if any), gunships 3 s
	// after it. isNow: all go at once
	int longest = -1;
	int longestAir = -1;
	int staged = 0;
	bool isMain = false;  // a ground group that isn't a raid group: the raid groups come after it
	for (const auto& kv : commits) {
		const SCommit& c = kv.second;
		CCircuitUnit* lead = c.task->GetLeader();
		if ((lead == nullptr) || c.task->IsFleeing(frame)) {
			continue;  // a fleeing group isn't on its way: it doesn't set the wave's time
		}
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
		CCircuitUnit* lead = c.task->GetLeader();
		c.isTimed = !isNow && (lead != nullptr);
		c.planFrame = c.isGunship ? airArrive : c.isRaid ? raidArrive : arriveFrame;
		c.releaseFrame = c.isTimed ? std::max(c.planFrame - GetWalkFrames(c, lead->GetPos(frame)), frame) : frame;
		if (c.isTimed) {
			c.stage = lead->GetPos(frame);  // till its time it waits where it stands
		}
		if (c.releaseFrame <= frame) {
			Release(c, frame);
		}
	}
	UpdateBoosts(frame);  // the wave counts from now
	return staged;
}

void CSetPiece::Go(const char* reason, bool isNow, int frame)
{
	const int staged = Time(isNow, frame);
	phase = Phase::GO;
	goFrame = stallFrame = frame;
	++stats.goes;
	const float etaSec = float(arriveFrame - frame) / FRAMES_PER_SEC;
	circuit->LOG("SETPIECE go (%s) after %.1f s: %i staged of %i groups, T %.1f, %s %.1f s", reason,
			float(frame - startFrame) / FRAMES_PER_SEC, staged, static_cast<int>(commits.size()), shape.danger,
			isNow ? "all at once, contact in" : "arrival in", etaSec);
	SetLabel();
}

bool CSetPiece::StepBack(SCommit& c, int frame)
{
	// Out of the target's reach on its side (FindStage), to come back in with the rest: at the go (staging), else at
	// its time, no sooner than its walk back + STEP_PAUSE (its later arrival then moves the wave's plan: Retime). Up
	// to MAX_STEPS; a commander attack's point within comm_reach
	if (c.steps >= MAX_STEPS) {
		return false;
	}
	ISquadTask* task = c.task;
	CCircuitUnit* lead = task->GetLeader();
	const AIFloat3 stage = FindStage(task, nullptr, lead, task->GetHighestRange(), shape, frame);
	if (!utils::is_valid(stage) || ((GetCommAttack(task) != nullptr) && (shape.GetEdgeDist(stage) > cfg.commReach))) {
		return false;
	}
	++c.steps;
	++stats.steps;
	c.stepFrame = frame;
	c.stage = stage;
	c.isStaged = false;
	char when[48] = "before the go";
	if (phase == Phase::GO) {
		snprintf(when, sizeof(when), "%.1f s early", float(c.planFrame - frame) / FRAMES_PER_SEC);
		c.isTimed = true;
		c.isReleased = false;
		c.releaseFrame = std::max(c.planFrame - GetWalkFrames(c, stage), frame + GetBackFrames(c, frame) + STEP_PAUSE);
	}
	ForceUpdate(task, frame);  // it turns back now
	circuit->LOG("SETPIECE step back: a group of %i (%.1f) in contact %s, back to (%.0f, %.0f) to come in with the rest",
			static_cast<int>(task->GetAssignees().size()), task->GetRallyStrength(), when, stage.x, stage.z);
	return true;
}

void CSetPiece::Retime(int frame)
{
	// A timed group on its way (or waiting) that can't make its planned arrival by SLIP_FRAMES or more moves the
	// whole wave's plan back by its delay: the ones waiting leave later, and the ones on their way now early stop where
	// they stand till their new time. Up to MAX_SLIP in all; fleeing groups don't count (they aren't on their way)
	if (slipFrames >= MAX_SLIP) {
		return;
	}
	int slip = 0;
	const SCommit* worst = nullptr;
	for (const auto& kv : commits) {
		const SCommit& c = kv.second;
		CCircuitUnit* lead = c.task->GetLeader();
		if (!c.isTimed || (c.arriveFrame >= 0) || (lead == nullptr) || c.task->IsFleeing(frame)) {
			continue;
		}
		const int eta = c.isReleased ? (frame + GetWalkFrames(c, lead->GetPos(frame)))
				: (std::max(c.releaseFrame, frame + GetBackFrames(c, frame)) + GetWalkFrames(c, c.stage));
		if (eta - c.planFrame > slip) {
			slip = eta - c.planFrame;
			worst = &c;
		}
	}
	if ((worst == nullptr) || (slip < SLIP_FRAMES)) {
		return;
	}
	slip = std::min(slip, MAX_SLIP - slipFrames);
	slipFrames += slip;
	arriveFrame += slip;
	++stats.slips;
	const int worstSize = static_cast<int>(worst->task->GetAssignees().size());
	const float worstStrength = worst->task->GetRallyStrength();
	int held = 0;
	for (auto& kv : commits) {
		SCommit& c = kv.second;
		CCircuitUnit* lead = c.task->GetLeader();
		if (!c.isTimed || (c.arriveFrame >= 0) || (lead == nullptr)) {
			continue;
		}
		c.planFrame += slip;
		if (!c.isReleased) {
			c.releaseFrame = std::max(c.planFrame - GetWalkFrames(c, c.stage), frame + GetBackFrames(c, frame));
			continue;
		}
		// On its way: early now; it stops where it stands till its new time, if that's worth a stop
		const AIFloat3& pos = lead->GetPos(frame);
		const int release = c.planFrame - GetWalkFrames(c, pos);
		if (release - frame >= SLIP_FRAMES) {
			c.stage = pos;
			c.isReleased = false;
			c.releaseFrame = release;
			ForceUpdate(c.task, frame);
			++held;
		}
	}
	circuit->LOG("SETPIECE slip: a group of %i (%.1f) %.1f s behind the plan, the wave waits for it (%i on their way"
			" held), arrival in %.1f s", worstSize, worstStrength, float(slip) / FRAMES_PER_SEC, held,
			float(arriveFrame - frame) / FRAMES_PER_SEC);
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
	if ((GetCommAttack(group) == nullptr) && (phase == Phase::STAGE) && !it->second.isRejoined) {
		rejoins[task] = group;
	}
	commits.erase(it);
	LetGo(group, frame);
}

void CSetPiece::LetGo(ISquadTask* task, int frame)
{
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
	circuit->LOG("SETPIECE end (%s) after %.1f s: %s, %i groups left, %i members left (P %.1f vs T %.1f), %i killed%s;"
			" cooldown %.0f s", reason, float(frame - startFrame) / FRAMES_PER_SEC, (goFrame >= 0) ? "went" : "no go",
			static_cast<int>(commits.size()), static_cast<int>(members.size()), lastPower, shape.danger, kills,
			spreadText, float(cooldown) / FRAMES_PER_SEC);
	// Its groups decide again at once; its commanders go back to their jobs
	for (const auto& kv : commits) {
		LetGo(kv.second.task, frame);
	}
	commits.clear();
	rejoins.clear();
	members.clear();
	phase = Phase::OFF;
	ClearLabel();
}

bool CSetPiece::IsInContact(const ISquadTask* task, int frame) const
{
	// Fighting a member, or a member's weapons reach the leader (+ slack). Not our reach of it: a waiting group that
	// outranges the target stages beyond its own range (FindStage), and opens no fight
	const CEnemyInfo* target = task->GetTarget();
	if ((target != nullptr) && IsMember(target->GetId()) && task->IsFighting()) {
		return true;
	}
	const AIFloat3& pos = task->GetLeader()->GetPos(frame);
	for (const auto& kv : members) {
		const CEnemyInfo* e = circuit->GetEnemyInfo(kv.first);
		if ((e != nullptr) && (pos.SqDistance2D(e->GetPos()) < SQUARE(kv.second.range + CONTACT_SLACK))) {
			return true;
		}
	}
	return false;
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

float CSetPiece::GetGoBoost(const IFighterTask* task, const AIFloat3& pos) const
{
	auto it = commits.find(task);
	if ((it == commits.end()) || (it->second.boost <= 1.f)) {
		return 1.f;
	}
	return shape.IsInZone(pos, it->second.isPresent ? RADIUS_MARGIN : 0.f) ? it->second.boost : 1.f;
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
	if ((stats.starts == 0) && (phase == Phase::OFF)) {
		return;
	}
	circuit->LOG("SETPIECE minute: %i starts (%i staged), %i goes; ends: %i cleared, %i abandoned, %i other; %i"
			" arrivals, %i step backs, %i slips; arrival spread %.1f s average, %.1f s max over %i%s", stats.starts,
			stats.staged, stats.goes, stats.kills, stats.abandons, stats.others, stats.arrivals, stats.steps, stats.slips,
			(stats.spreads > 0) ? stats.spreadSum / stats.spreads : 0.f, stats.spreadMax, stats.spreads,
			(phase != Phase::OFF) ? "; one running" : "");
	stats = SStats();
}

} // namespace circuit
