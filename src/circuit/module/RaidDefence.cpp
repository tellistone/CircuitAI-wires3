/*
 * RaidDefence.cpp
 *
 *  Created on: Nov 27, 2026
 *      Author: Claude
 */

#include "module/RaidDefence.h"
#include "module/AttackBalance.h"
#include "module/BuilderManager.h"
#include "module/ClusterPlanner.h"
#include "module/EconomyManager.h"
#include "module/FactoryManager.h"
#include "module/MilitaryManager.h"
#include "module/Protect.h"
#include "module/SetPiece.h"
#include "setup/SetupManager.h"
#include "map/InfluenceMap.h"
#include "map/MapManager.h"
#include "map/ThreatMap.h"
#include "resource/MetalManager.h"
#include "task/builder/BuilderTask.h"
#include "task/fighter/DefendTask.h"
#include "task/fighter/GuardTask.h"
#include "task/fighter/RaidDefendTask.h"
#include "task/fighter/SquadTask.h"
#include "terrain/ChokeMap.h"
#include "terrain/TerrainManager.h"
#include "unit/CircuitUnit.h"
#include "unit/ally/AllyUnit.h"
#include "unit/enemy/EnemyManager.h"
#include "unit/enemy/EnemyUnit.h"
#include "CircuitAI.h"
#include "util/Utils.h"

#include "Log.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <numeric>
#include <tuple>
#include <utility>

namespace circuit {

using namespace springai;

static constexpr float FLOAT_MAX = std::numeric_limits<float>::max();
static constexpr float NONE_SEC = FLOAT_MAX;  // no raid gets there

// A counted enemy this second
struct CRaidDefence::SCounted {
	CEnemyManager::SBlobMember m;  // threat x raid_thr_mod and the raid view's count weight, faded
	float speed;
	float range;
	float unseenSec;
	bool isRush;  // a commander or a mobile riot
};

// The index under count that passes isOk with the biggest key (the first of equals); -1: none
template<typename IsOk, typename Key>
static int FindBest(size_t count, IsOk isOk, Key key)
{
	int best = -1;
	decltype(key(0)) bestKey{};
	for (size_t i = 0; i < count; ++i) {
		if (!isOk(i)) {
			continue;
		}
		const auto k = key(i);
		if ((best < 0) || (bestKey < k)) {
			best = i;
			bestKey = k;
		}
	}
	return best;
}

// The frame a condition has held since (this one when it starts); -1: it doesn't hold
static int GetSince(bool isTrue, int since, int frame)
{
	return !isTrue ? -1 : (since < 0) ? frame : since;
}

static bool IsHeld(int since, int frame, int frames)
{
	return (since >= 0) && (frame - since >= frames);
}

static float GetStraightSec(const AIFloat3& pos, const AIFloat3& to, float speed)
{
	return pos.distance2D(to) / std::max(speed, 1.f);
}

template<typename IsOk>
int CRaidDefence::FindNearestSite(const std::vector<SSite>& list, const AIFloat3& pos, IsOk isOk)
{
	return FindBest(list.size(), [&](size_t i) { return isOk(list[i]); },
			[&](size_t i) { return -list[i].pos.SqDistance2D(pos); });
}

CRaidDefence::CRaidDefence(CCircuitAI* circuit, const SConfig& cfg)
		: circuit(circuit)
		, cfg(cfg)
		, isOver(!cfg.isEnabled)
		, threatT(0.f)
		, threatBmax(0.f)
		, oneRaider(0.f)
		, needD(0.f)
		, floorD(0.f)
		, riotsD(0.f)
		, reserveR(0.f)
		, raiderCount(0)
		, raiderPower(0.f)
		, defendingCount(0)
		, oneOurs(0.f)
		, rep(nullptr)
		, repMobileId(-1)
		, repSpeed(0.f)
		, repRange(0.f)
		, nextRaidId(1)
		, isStandby(true)
		, coverFrame(-COVER_FRAMES)
		, siteFrame(-SITE_FRAMES)
		, nextSiteId(1)
		, oneSiege(0.f)
		, outnumberedFrame(-1)
		, stateLogFrame(-STATE_LOG_FRAMES)
		, shortFrame(-1)
		, surplusFrame(-1)
		, calmFrame(-1)
		, lostMetal(0.f)
		, defendKills(0.f)
		, raidKills(0.f)
		, groundKills(0.f)
		, shareSum(0.f)
		, shareSamples(0)
		, convergeStarts(0)
		, convergeBare(0)
{
}

CRaidDefence::~CRaidDefence()
{
}

bool CRaidDefence::IsRole(const CCircuitDef* cdef) const
{
	const CCircuitDef::RoleT mainRole = cdef->GetMainRole();
	const CCircuitDef::RoleM mask = CCircuitDef::GetMask(mainRole)
			| CCircuitDef::GetMask(circuit->GetBindedRole(mainRole));
	// solo_hunt: a riot; no_raid_defence: never ours
	return !cdef->IsAbleToFly() && !IsScout(cdef) && !cdef->IsAttrSoloHunt() && !cdef->IsAttrNoRaidDef()
			&& ((cfg.roleMask & mask) != 0);
}

bool CRaidDefence::IsScout(const CCircuitDef* cdef) const
{
	const CCircuitDef::RoleT mainRole = cdef->GetMainRole();
	return (mainRole == ROLE_TYPE(SCOUT)) || (circuit->GetBindedRole(mainRole) == ROLE_TYPE(SCOUT));
}

bool CRaidDefence::IsOurGround(const AIFloat3& pos) const
{
	AIFloat3 p = pos;
	CTerrainManager::CorrectPosition(p);
	if (circuit->GetInflMap()->IsAllyTerritory(p, INFL_EPS)) {
		return true;
	}
	const CChokeMap* chokeMap = circuit->GetChokeMap();
	if (!chokeMap->IsReady()) {
		return false;
	}
	const int region = chokeMap->GetRegionAt(p);
	return (region != CRegionGraph::NO_REGION) && chokeMap->IsOurGround(region);
}

void CRaidDefence::Update()
{
	if (!IsOn()) {
		return;
	}
	const int frame = circuit->GetLastFrame();
	CheckWindow(frame);
	if (isOver) {
		return;
	}
	// The approaches and our held ground: builds the choke map if nothing else asked
	circuit->GetChokeMap()->Request();
	std::erase_if(attackers, [frame](const auto& kv) { return frame - kv.second > ATTACKER_FRAMES; });
	std::erase_if(releasedFrames, [frame](const auto& kv) { return frame - kv.second > RELEASE_IMMUNE_FRAMES; });

	// Measure
	ScanRaiders();
	if (frame - coverFrame >= COVER_FRAMES) {
		coverFrame = frame;
		UpdateCover(frame);
	}
	if (frame - siteFrame >= SITE_FRAMES) {
		siteFrame = frame;
		UpdateSites(frame);
	}
	for (SSite& s : sites) {
		if (rep != nullptr) {
			s.map.Refresh(circuit, rep, s.pos, MAP_FRAMES, MAP_MOVE_DIST);
		} else {
			s.map.Poll();
		}
	}
	static std::vector<SCounted> counted;  // NOTE: micro-opt
	UpdateBlips();
	CollectEnemies(frame, counted);
	UpdateRaids(frame, counted);
	UpdatePhantoms();
	UpdateSiege(frame);
	UpdateFreeRaiders(counted);
	CollectGroups(frame);
	if (circuit->IsDebugLog()) {
		NoteTracked(frame);
	}
	MeasureSites();
	UpdateNeed();

	// Command
	UpdateConverge(frame);
	UpdatePickets();
	UpdateAnchors();
	UpdateCall(frame);
	UpdateFortify();
	OrderGroups();
	UpdateReserve(frame);
	LogState(frame);
}

/*
 * Measure
 */

void CRaidDefence::CheckWindow(int frame)
{
	// One-off, as quota.solo_hunt's switch: once the ally team's finished mexes reach mex_share of the map's spots,
	// or at max_sec
	CMetalManager* metalMgr = circuit->GetMetalManager();
	metalMgr->MarkAllyMexes();
	const int spotCount = metalMgr->GetSpots().size();
	const float share = (spotCount > 0) ? (float)metalMgr->GetMexCount() / spotCount : 1.f;
	const bool isTimeUp = (cfg.maxFrames > 0) && (frame >= cfg.maxFrames);
	if ((share < cfg.mexShare) && !isTimeUp) {
		return;
	}
	isOver = true;
	circuit->DLOG("RAIDDEF over at %i s (%s): ally mexes %i / %i = %.2f, mex_share %.2f", frame / FRAMES_PER_SEC,
			isTimeUp ? "max_sec" : "mex", metalMgr->GetMexCount(), spotCount, share, cfg.mexShare);
	ReleaseAll(frame);
	raids.clear();
	phantoms.clear();
	sites.clear();
	detachments.clear();
	convergeEnds.clear();
	anchors.clear();
	call = SCall();
	siege = SSiege();
	threatT = needD = floorD = riotsD = 0.f;
}

void CRaidDefence::ScanRaiders()
{
	// Our raiders of the roles: how many, how many defend (the minute line), and one of their most common movement
	// type, which the site maps are made for (none yet: the commander)
	std::map<int, std::pair<int, CCircuitUnit*>> byMobile;  // mobile id -> count, its first unit
	raiderCount = defendingCount = 0;
	raiderPower = 0.f;
	const CClusterPlanner* planner = circuit->GetMilitaryManager()->GetClusterPlanner();
	for (CCircuitUnit* unit : circuit->GetMilitaryManager()->GetArmy()) {
		const CCircuitDef* cdef = unit->GetCircuitDef();
		if (!IsRole(cdef)) {
			continue;
		}
		++raiderCount;
		raiderPower += GetOurPower(unit);
		// A defender on loan to a cluster attack (quota.cluster) still defends
		defendingCount += (IFighterTask::IsOnFightTask(unit, IFighterTask::FightType::RAID_DEFEND)
				|| planner->IsLentFrom(unit, IFighterTask::FightType::RAID_DEFEND)) ? 1 : 0;
		std::pair<int, CCircuitUnit*>& entry = byMobile[cdef->GetMobileId()];
		entry.second = (entry.second == nullptr) ? unit : entry.second;
		++entry.first;
	}
	if (raiderCount > 0) {
		shareSum += (float)defendingCount / raiderCount;
		++shareSamples;
	}
	// The current type is kept till another outnumbers it REP_SWITCH times: a new type makes every site's map again
	auto best = std::max_element(byMobile.begin(), byMobile.end(), [](const auto& a, const auto& b) {
		return a.second.first < b.second.first;
	});
	auto kept = byMobile.find(repMobileId);
	if ((kept != byMobile.end()) && (kept->second.first * REP_SWITCH >= best->second.first)) {
		best = kept;
	}
	rep = (best != byMobile.end()) ? best->second.second : nullptr;
	rep = (rep == nullptr) ? GetCommander() : rep;
	const CCircuitDef* rdef = (rep != nullptr) ? rep->GetCircuitDef() : nullptr;
	repMobileId = (rdef != nullptr) ? rdef->GetMobileId() : -1;
	repSpeed = (rdef != nullptr) ? rdef->GetSpeed() : 0.f;
	repRange = (rdef != nullptr) ? rdef->GetMaxRange() : 0.f;
}

void CRaidDefence::UpdateCover(int frame)
{
	// Our and allied finished ground turrets (the threat map's static defences that hit land)
	turrets.clear();
	for (auto& kv : circuit->GetFriendlyUnits()) {
		CAllyUnit* ally = kv.second;
		CCircuitDef* adef = ally->GetCircuitDef();
		if ((adef == nullptr) || adef->IsMobile() || !IFighterTask::IsStaticDefence(adef) || !adef->HasAntiLand()) {
			continue;
		}
		const float power = GetOurPower(ally);  // 0 for a nanoframe
		if (power > 0.f) {
			turrets.push_back({ally->GetPos(frame), adef->GetMaxRange(CCircuitDef::RangeType::LAND), power});
		}
	}
}

void CRaidDefence::UpdateSites(int frame)
{
	// Our finished statics: each factory its own site, mexes by metal cluster; energy and our ground constructors (the
	// commander aside: a strongpoint of its own; each where it stands) join the nearest site within SITE_JOIN_DIST (a
	// constructor builder_join_dist; else their own); then the two nearest sites merge till max_sites are left. A site
	// keeps the id, map, poor mark and watch of an old one within SITE_KEEP_DIST
	CMetalManager* metalMgr = circuit->GetMetalManager();
	CEconomyManager* economyMgr = circuit->GetEconomyManager();
	const CMetalData::Metals& spots = metalMgr->GetSpots();
	std::vector<SSite> next;
	// Half the metal cost, + a mex spot's income x INCOME_SEC
	auto valueOf = [metalMgr, &spots](const CCircuitDef* cdef, const AIFloat3& pos) {
		const int spot = cdef->IsMex() ? metalMgr->FindNearestSpot(pos) : -1;
		return cdef->GetCostM() * COST_SHARE + ((spot >= 0) ? spots[spot].income * INCOME_SEC : 0.f);
	};
	auto addStatic = [](SSite& s, CCircuitUnit* unit, const AIFloat3& pos, float value) {
		s.statics.push_back(std::make_pair(unit->GetId(), pos));
		s.value += value;
	};
	auto addSite = [&next](const AIFloat3& pos) -> SSite& {
		next.emplace_back();
		next.back().pos = pos;
		return next.back();
	};
	for (CCircuitUnit* factory : circuit->GetFactoryManager()->GetFactoryUnits()) {
		const AIFloat3& pos = factory->GetPos(frame);
		SSite& s = addSite(pos);
		s.factoryId = factory->GetId();
		addStatic(s, factory, pos, factory->GetCircuitDef()->GetCostM() * COST_SHARE);
	}
	std::map<int, size_t> clusterSites;  // metal cluster -> its site
	struct SJoin {
		CCircuitUnit* unit;
		AIFloat3 pos;
		float value;
		float dist;  // it joins a site this near
	};
	std::vector<SJoin> joins;
	for (auto& kv : circuit->GetTeamUnits()) {
		CCircuitUnit* unit = kv.second;
		CCircuitDef* cdef = unit->GetCircuitDef();
		const AIFloat3& pos = unit->GetPos(frame);
		if (unit->GetUnit()->IsBeingBuilt()) {
			continue;
		}
		if (economyMgr->IsEnergyDef(cdef)) {
			joins.push_back({unit, pos, valueOf(cdef, pos), SITE_JOIN_DIST});
			continue;
		}
		const int spot = cdef->IsMex() ? metalMgr->FindNearestSpot(pos) : -1;
		if (spot < 0) {
			continue;
		}
		const int cluster = metalMgr->GetCluster(spot);
		auto it = clusterSites.find(cluster);
		if (it == clusterSites.end()) {
			it = clusterSites.emplace(cluster, next.size()).first;
			addSite(metalMgr->GetClusters()[cluster].position);
		}
		addStatic(next[it->second], unit, pos, valueOf(cdef, pos));
	}
	// A constructor is worth its full cost + its job's value (a mex it builds as much as a finished one)
	for (CCircuitUnit* unit : circuit->GetBuilderManager()->GetWorkers()) {
		CCircuitDef* cdef = unit->GetCircuitDef();
		const IUnitTask* task = unit->GetTask();
		if (cdef->IsRoleComm() || cdef->IsAbleToFly() || (task == nullptr)) {
			continue;
		}
		const IBuilderTask* job = (task->GetType() == IUnitTask::Type::BUILDER)
				? static_cast<const IBuilderTask*>(task) : nullptr;
		const bool isAt = (job != nullptr) && utils::is_valid(job->GetPosition());
		const CCircuitDef* jobDef = isAt ? job->GetBuildDef() : nullptr;  // none: a repair, reclaim, ...
		const float jobValue = (jobDef != nullptr) ? valueOf(jobDef, job->GetPosition()) : 0.f;
		joins.push_back({unit, unit->GetPos(frame), cdef->GetCostM() + jobValue, cfg.builderJoinDist});
	}
	for (const SJoin& j : joins) {
		const int i = FindNearestSite(next, j.pos, [&j](const SSite& s) {
			return s.pos.SqDistance2D(j.pos) < SQUARE(j.dist);
		});
		addStatic((i >= 0) ? next[i] : addSite(j.pos), j.unit, j.pos, j.value);
	}
	// The two nearest (not two factories) merge, into the factory's or the more valuable one, while there are more than
	// max_sites or they are within site_merge_dist: the sites stay spread over our ground, and an outlying expansion
	// keeps a site of its own (riots anchor at sites)
	while (true) {
		size_t a = 0, b = 0;
		float minSqDist = FLOAT_MAX;
		for (size_t i = 0; i < next.size(); ++i) {
			for (size_t j = i + 1; j < next.size(); ++j) {
				const float sqDist = next[i].pos.SqDistance2D(next[j].pos);
				if ((sqDist < minSqDist) && ((next[i].factoryId < 0) || (next[j].factoryId < 0))) {
					minSqDist = sqDist;
					a = i;
					b = j;
				}
			}
		}
		if ((a == b) || ((next.size() <= cfg.maxSites) && (minSqDist > SQUARE(cfg.siteMergeDist)))) {
			break;  // only factories left, or few enough and none too near
		}
		if ((next[a].factoryId < 0) && ((next[b].factoryId >= 0) || (next[b].value > next[a].value))) {
			std::swap(a, b);  // a: the one kept
		}
		next[a].statics.insert(next[a].statics.end(), next[b].statics.begin(), next[b].statics.end());
		next[a].value += next[b].value;
		next.erase(next.begin() + b);
	}
	for (SSite& s : next) {
		const int old = FindNearestSite(sites, s.pos, [&s](const SSite& o) {
			return (o.id >= 0) && (o.pos.SqDistance2D(s.pos) < SQUARE(SITE_KEEP_DIST));
		});
		if (old < 0) {
			s.id = nextSiteId++;
			continue;
		}
		s.id = std::exchange(sites[old].id, -1);  // taken: no other new site gets it
		s.map = sites[old].map;
		s.isPoor = sites[old].isPoor;
		s.isWatch = sites[old].isWatch;
	}
	sites.swap(next);
}

void CRaidDefence::UpdateBlips()
{
	// A radar blip never in sight has no type. One on the ground that has gone faster than blip_speed counts as
	// blip_as till it is seen (raiders outrun constructors); once fast it stays counted, as raiders stop to shoot
	if (cfg.blipDef == nullptr) {
		return;
	}
	CMap* map = circuit->GetMap();
	std::set<ICoreUnit::Id> next;
	for (const auto& kv : circuit->GetMapManager()->GetHostileUnits()) {
		const CEnemyUnit* e = kv.second;
		if ((e->GetCircuitDef() != nullptr) || e->IsHidden() || e->IsFake()) {
			continue;
		}
		const bool isKept = blips.contains(e->GetId());
		const bool isFast = e->IsInRadar() && (e->GetVel().Length2D() * FRAMES_PER_SEC >= cfg.blipSpeed)
				&& !ISquadTask::IsHighBlip(map, e->GetPos());
		if (isKept || isFast) {
			next.insert(e->GetId());
		}
		if (isFast && !isKept) {
			circuit->DLOG("RAIDDEF blip %i counted as %s: %.0f elmos/s at (%.0f, %.0f)", e->GetId(),
					cfg.blipDef->GetDef()->GetName(), e->GetVel().Length2D() * FRAMES_PER_SEC, e->GetPos().x,
					e->GetPos().z);
		}
	}
	blips.swap(next);
}

const CCircuitDef* CRaidDefence::GetGuessDef(const CEnemyUnit* e) const
{
	const CCircuitDef* edef = e->GetCircuitDef();
	return ((edef == nullptr) && blips.contains(e->GetId())) ? cfg.blipDef : edef;
}

float CRaidDefence::GetGuessThreat(const CEnemyUnit* e) const
{
	return (e->GetCircuitDef() == nullptr) ? cfg.blipDef->GetThrDamage() : e->GetThreat();
}

void CRaidDefence::CollectEnemies(int frame, std::vector<SCounted>& out)
{
	// Known enemies of the counted roles, commanders and mobile riots (a rush): mobile, not flying, armed against land
	// or water, finished and not hidden, seen within horizon_sec (a raid lost longer is forgotten: it would close on
	// every site); out of sight they fade to half weight every FADE_FRAMES
	out.clear();
	const int lostFrames = int(cfg.horizonSec * FRAMES_PER_SEC);
	CThreatMap* threatMap = circuit->GetThreatMap();
	for (const auto& kv : circuit->GetMapManager()->GetHostileUnits()) {
		const CEnemyUnit* e = kv.second;
		const CCircuitDef* edef = GetGuessDef(e);  // a fast unknown blip as blip_as
		if ((edef == nullptr) || !edef->IsMobile() || edef->IsAbleToFly()
			|| !(edef->HasAntiLand() || edef->HasAntiWater()) || e->IsHidden() || e->IsBeingBuilt()
			|| (GetGuessThreat(e) <= 0.f) || !e->IsRecentlySeen(frame, lostFrames))
		{
			continue;
		}
		const bool isRush = edef->IsRoleComm() || edef->IsEnemyRoleAny(CCircuitDef::RoleMask::RIOT);
		if (!isRush && !edef->IsEnemyRoleAny(cfg.enemyRoleMask)) {
			continue;
		}
		const float threat = GetGuessThreat(e) * edef->GetRaidThrMod();
		const float count = (e->GetCircuitDef() == nullptr) ? edef->GetRaidCountWeight() : e->GetRaidCountWeight();
		if (!isRush) {
			oneRaider = std::max(oneRaider, threat * threatMap->GetCountMod(count));
		}
		const int unseen = e->IsInRadarOrLOS() ? 0 : (frame - e->GetLastSeen());
		const float fade = std::exp2(-unseen / FADE_FRAMES);
		SCounted c;
		c.m.pos = e->GetPos();
		c.m.threat = threat * fade;
		c.m.count = count * fade;
		c.m.id = e->GetId();
		c.speed = edef->GetSpeed();
		c.range = edef->GetMaxRange();
		c.unseenSec = (float)unseen / FRAMES_PER_SEC;
		c.isRush = isRush;
		out.push_back(c);
	}
}

void CRaidDefence::UpdateRaids(int frame, const std::vector<SCounted>& counted)
{
	// The enemy groups: MakeBlobs over the counted enemies, each with the count bonus
	static std::vector<CEnemyManager::SBlobMember> members;  // NOTE: micro-opt
	static std::vector<CEnemyManager::SEnemyBlob> blobs;  // NOTE: micro-opt
	members.clear();
	for (size_t i = 0; i < counted.size(); ++i) {
		members.push_back(counted[i].m);
		members.back().id = i;  // its counted one
	}
	CEnemyManager::MakeBlobs(members, members.size(), blobs);
	CThreatMap* threatMap = circuit->GetThreatMap();
	std::vector<SRaid> next(blobs.size());
	for (size_t i = 0; i < blobs.size(); ++i) {
		next[i].pos = blobs[i].pos;
		next[i].threat = blobs[i].threat * threatMap->GetCountMod(blobs[i].count);
		next[i].unseenSec = NONE_SEC;
	}
	for (const CEnemyManager::SBlobMember& m : members) {
		const SCounted& c = counted[m.id];
		SRaid& r = next[m.blob];
		r.members.push_back(c.m.id);
		r.speed = std::max(r.speed, c.speed);
		r.range = std::max(r.range, c.range);
		r.unseenSec = std::min(r.unseenSec, c.unseenSec);
		r.isRush |= c.isRush;
	}
	std::sort(next.begin(), next.end(), [](const SRaid& a, const SRaid& b) { return a.threat > b.threat; });

	// Each pair that shares at least half of the smaller one's members, the most shared first: a raid we cut down keeps
	// its id (2 left of 5 share all 2), and of a split raid the bigger part does; and whether it was tracked
	struct SMatch { size_t next, prev, shared; };
	std::vector<SMatch> matches;
	std::vector<ICoreUnit::Id> shared;
	for (size_t i = 0; i < next.size(); ++i) {
		std::sort(next[i].members.begin(), next[i].members.end());
		for (size_t j = 0; j < raids.size(); ++j) {
			shared.clear();
			std::set_intersection(next[i].members.begin(), next[i].members.end(), raids[j].members.begin(),
					raids[j].members.end(), std::back_inserter(shared));
			if (!shared.empty() && (shared.size() * 2 >= std::min(next[i].members.size(), raids[j].members.size()))) {
				matches.push_back({i, j, shared.size()});
			}
		}
	}
	std::stable_sort(matches.begin(), matches.end(), [](const SMatch& a, const SMatch& b) {
		return a.shared > b.shared;  // ties: the bigger raid (next is sorted by threat)
	});
	std::vector<bool> isPrevTaken(raids.size(), false);
	for (const SMatch& m : matches) {
		if ((next[m.next].id < 0) && !isPrevTaken[m.prev]) {
			isPrevTaken[m.prev] = true;
			next[m.next].id = raids[m.prev].id;
			next[m.next].isTracked = raids[m.prev].isTracked;  // MeasureRaid's keep
			next[m.next].hist = raids[m.prev].hist;
		}
	}

	// Each against the sites: its time to each (tE), tracked when it reaches one within horizon_sec; Bmax: the biggest
	// raid seen (not a rush), a peak halving every BMAX_HALF_FRAMES, never below one raider's
	float biggest = 0.f;
	isStandby = true;
	for (SRaid& r : next) {
		r.id = (r.id < 0) ? nextRaidId++ : r.id;
		r.force = GetForceAt(r.pos);
		MeasureRaid(r);
		isStandby &= !r.isTracked || r.isRush;
		biggest = r.isRush ? biggest : std::max(biggest, r.threat);
	}
	raids.swap(next);
	threatBmax = std::max({threatBmax * std::exp2(-FRAMES_PER_SEC / BMAX_HALF_FRAMES), biggest, oneRaider});
}

void CRaidDefence::MeasureRaid(SRaid& r) const
{
	// tE: the site's map at its spot and speed, less the time it has been out of sight at the lost_share of the sites
	// it is nearest (at least one; a lost raid closes on those, not on every site). Tracked: a site within
	// horizon_sec; once tracked, within TRACK_KEEP x that (no flicker at the edge); or hitting our assets (a merged
	// site's far mex is far from its site's spot)
	r.siteSec.resize(sites.size());
	for (size_t i = 0; i < sites.size(); ++i) {
		r.siteSec[i] = GetSec(sites[i], r.pos, r.speed);
	}
	if ((r.unseenSec > 0.f) && !sites.empty()) {
		std::vector<float> secs = r.siteSec;
		const size_t n = static_cast<size_t>(std::ceil(cfg.lostShare * secs.size()));
		const size_t k = std::clamp<size_t>(n, 1, secs.size()) - 1;
		std::nth_element(secs.begin(), secs.begin() + k, secs.end());
		for (float& sec : r.siteSec) {
			sec = (sec <= secs[k]) ? std::max(sec - r.unseenSec, 0.f) : sec;
		}
	}
	float soonest = NONE_SEC;
	for (float sec : r.siteSec) {
		soonest = std::min(soonest, sec);
	}
	r.isTracked = (soonest <= cfg.horizonSec * (r.isTracked ? TRACK_KEEP : 1.f)) || IsHitting(r);
}

void CRaidDefence::UpdatePhantoms()
{
	// One per approach: the chokes out of our held ground (the choke map's current line), the busiest first, at most
	// MAX_APPROACHES; each as strong as Bmax, with our raiders' speed and range
	phantoms.clear();
	const CChokeMap* chokeMap = circuit->GetChokeMap();
	if (!chokeMap->IsReady()) {
		return;
	}
	std::vector<int> line = chokeMap->GetCurrentLine();
	std::sort(line.begin(), line.end(), [chokeMap](int a, int b) {
		return chokeMap->GetChokeTraffic(a) > chokeMap->GetChokeTraffic(b);
	});
	line.resize(std::min(line.size(), MAX_APPROACHES));
	for (int choke : line) {
		SRaid p;
		p.pos = chokeMap->GetCellPos(chokeMap->GetGraph().GetChokes()[choke].centre);
		p.threat = p.force = threatBmax;
		p.speed = repSpeed;
		p.range = repRange;
		MeasureRaid(p);
		p.isTracked = true;
		phantoms.push_back(p);
	}
}

void CRaidDefence::UpdateSiege(int frame)
{
	// E: known enemy raiders and scouts (and blips counted as blip_as), in sight or out of it for under siege_lost_sec,
	// wherever last seen, per player of the ally team. A siege needs at least siege_min x the strongest one seen so
	// far, whatever the share
	float enemy = 0.f;
	for (const auto& kv : circuit->GetMapManager()->GetHostileUnits()) {
		const CEnemyUnit* e = kv.second;
		const CCircuitDef* edef = GetGuessDef(e);  // a fast unknown blip as blip_as
		if ((edef == nullptr) || edef->IsAbleToFly() || e->IsDead() || e->IsIgnore() || e->IsBeingBuilt()
			|| (GetGuessThreat(e) <= 0.f)
			|| !edef->IsRaiderOrScout()
			|| !(e->IsInRadarOrLOS() || (frame - std::max(e->GetLastSeen(), e->GetLastLos()) < cfg.siegeLostFrames)))
		{
			continue;
		}
		enemy += GetGuessThreat(e);
		oneSiege = std::max(oneSiege, GetGuessThreat(e));
	}
	SSiege next;
	next.enemy = enemy / std::max(circuit->GetAllyTeam()->GetAliveSize(), 1);
	for (CCircuitUnit* unit : circuit->GetMilitaryManager()->GetArmy()) {
		const CCircuitDef* cdef = unit->GetCircuitDef();
		if (cdef->IsMobile() && cdef->HasAntiLand() && !cdef->IsRoleComm()) {
			next.mobile += IFighterTask::GetCoverPower(unit);
		}
	}
	// Held siege_hold_sec after the test last passed, so a raider stepping out of sight doesn't flip it
	if ((next.enemy > next.mobile) && (enemy >= cfg.siegeMin * oneSiege)) {
		outnumberedFrame = frame;
	}
	next.isOutnumbered = (outnumberedFrame >= 0) && (frame - outnumberedFrame <= cfg.siegeHoldFrames);
	if (next.isOutnumbered != siege.isOutnumbered) {
		circuit->DLOG("RAIDDEF siege: E %.1f (%.1f / %i players, min %.1f) vs mobiles %.1f: outnumbered %i", next.enemy,
				enemy, circuit->GetAllyTeam()->GetAliveSize(), cfg.siegeMin * oneSiege, next.mobile,
				next.isOutnumbered);
	}
	siege = next;
	// The enemies by our factories: thr_mod 0 for target picks (GetFreeThreatAt)
	freeEnemies.clear();
	if (cfg.siegeZeroDist <= 0.f) {
		return;
	}
	const std::vector<CCircuitUnit*> factories = circuit->GetFactoryManager()->GetFactoryUnits();
	for (const auto& kv : circuit->GetEnemyInfos()) {
		const CCircuitDef* edef = kv.second->GetCircuitDef();
		const AIFloat3& ePos = kv.second->GetPos();
		if ((edef != nullptr) && edef->IsMobile() && !kv.second->IsHidden()
			&& std::any_of(factories.begin(), factories.end(), [this, frame, &ePos](CCircuitUnit* f) {
				return f->GetPos(frame).SqDistance2D(ePos) < SQUARE(cfg.siegeZeroDist);
			}))
		{
			freeEnemies.push_back(kv.first);
		}
	}
}

float CRaidDefence::GetFreeThreatAt(CCircuitUnit* unit, const AIFloat3& pos) const
{
	return IsOn() ? GetThreatOf(freeEnemies, unit, pos) : 0.f;
}

void CRaidDefence::UpdateFreeRaiders(const std::vector<SCounted>& counted)
{
	// riot_ignore_raiders: the counted raiders (not a rush), less those by our factories (GetFreeThreatAt has them)
	freeRaiders.clear();
	if (!cfg.isRiotFree) {
		return;
	}
	for (const SCounted& c : counted) {
		if (!c.isRush && (std::find(freeEnemies.begin(), freeEnemies.end(), c.m.id) == freeEnemies.end())) {
			freeRaiders.push_back(c.m.id);
		}
	}
}

bool CRaidDefence::IsAnchoredRiot(const CCircuitUnit* unit) const
{
	return unit->GetCircuitDef()->IsRoleRiot() && (FindAnchor(unit) != nullptr);
}

float CRaidDefence::GetRiotFreeThreatAt(CCircuitUnit* unit, const AIFloat3& pos) const
{
	return (!freeRaiders.empty() && IsAnchoredRiot(unit)) ? GetThreatOf(freeRaiders, unit, pos) : 0.f;
}

bool CRaidDefence::IsRiotFreeEnemy(const CCircuitUnit* unit, ICoreUnit::Id enemyId) const
{
	return !freeRaiders.empty() && (std::find(freeRaiders.begin(), freeRaiders.end(), enemyId) != freeRaiders.end())
			&& IsAnchoredRiot(unit);
}

bool CRaidDefence::IsFreeEnemy(ICoreUnit::Id enemyId) const
{
	return IsOn() && (std::find(freeEnemies.begin(), freeEnemies.end(), enemyId) != freeEnemies.end());
}

float CRaidDefence::GetThreatOf(const std::vector<ICoreUnit::Id>& ids, CCircuitUnit* unit, const AIFloat3& pos) const
{
	// These enemies' threat at pos as unit sees it, as the map drew them (CThreatMap::GetDrawnThreatAt: not from where
	// they are now, which would take off more than was drawn where they moved)
	CThreatMap* threatMap = circuit->GetThreatMap();
	float threat = 0.f;
	for (ICoreUnit::Id id : ids) {
		threat += threatMap->GetDrawnThreatAt(unit, id, pos);
	}
	return threat;
}

void CRaidDefence::CollectGroups(int frame)
{
	// The defence groups this second: those committed by quota.protect are protect's (counted in R, no orders)
	groups.clear();
	reserveR = 0.f;
	for (IFighterTask* t : circuit->GetMilitaryManager()->GetTasks(IFighterTask::FightType::RAID_DEFEND)) {
		CRaidDefendTask* task = static_cast<CRaidDefendTask*>(t);
		if (task->IsDead() || (task->GetLeader() == nullptr)) {
			continue;
		}
		const float strength = task->GetSafeThreat();
		reserveR += strength;
		if (!task->IsCommitted()) {
			groups.push_back({task, task->GetLeaderPos(frame), strength, task->GetOrder().body,
					task->IsFleeing(frame)});
		}
	}
	// Defenders on loan to a cluster attack (quota.cluster): still in the reserve (counted, no orders), or the need
	// would pull more raiders into defence while they fight, and let them go when they come back
	circuit->GetMilitaryManager()->GetClusterPlanner()->ForEachLent(IFighterTask::FightType::RAID_DEFEND,
			[this](CCircuitUnit* unit) { reserveR += GetOurPower(unit); });
}

void CRaidDefence::MeasureSites()
{
	// Per site: its earliest raid (rushes too), and with the phantoms in standby; its post spot and that raid's time to
	// it; the cover at its weakest static, the enemy's force, and our strength there in time, interposed at the post
	// before the raid: the riots it holds, the called commander, its pickets. Poor: its cover, anchors and called
	// commander beat the biggest tracked raid that reaches it within horizon_sec (Bmax when none), kept down to
	// POOR_KEEP of that. A bare builder: a constructor of ours there out of turret cover (the riots' tiers). Its
	// pickets watch while no raid in sight (or radar) reaches it within horizon_sec (once back, till none within
	// TRACK_KEEP x that): watch_dist out toward its soonest approach (at most at it), to see a raid coming; else they
	// are back at the post. A raid lost from sight under WATCH_LOST_SEC still counts. The post's hop is off the
	// earliest raid's time only when the post faces that raid
	for (size_t i = 0; i < sites.size(); ++i) {
		SSite& s = sites[i];
		const SRaid* first = nullptr;
		const SRaid* phantom = nullptr;
		s.early = GetEarliest(raids, i, true, &first);
		const float earlyPhantom = GetEarliest(phantoms, i, true, &phantom);
		s.earlyPos = (first != nullptr) ? first->pos : AIFloat3(-RgtVector);
		s.earlyAny = isStandby ? std::min(s.early, earlyPhantom) : s.early;
		s.earlyAnyPos = (s.earlyAny < s.early) ? phantom->pos : s.earlyPos;
		float seenSec = NONE_SEC;
		s.biggest = -1.f;
		for (const SRaid& r : raids) {
			seenSec = (r.unseenSec < WATCH_LOST_SEC) ? std::min(seenSec, r.siteSec[i]) : seenSec;
			s.biggest = (r.siteSec[i] <= cfg.horizonSec) ? std::max(s.biggest, r.force) : s.biggest;
		}
		s.biggest = (s.biggest < 0.f) ? threatBmax : s.biggest;
		const float watchSec = cfg.horizonSec * (s.isWatch ? 1.f : TRACK_KEEP);
		s.isWatch = (cfg.watchDist > 0.f) && (phantom != nullptr) && (seenSec > watchSec);
		s.post = GetPostSpot(s);
		s.watch = s.isWatch ? GetOuterSpot(s, phantom->pos, cfg.watchDist, 1.f) : s.post;
		const bool isFacing = (first != nullptr) && (s.earlyAny >= s.early);
		s.postEarly = isFacing ? std::max(s.early - GetStraightSec(s.post, s.pos, first->speed), 0.f) : s.early;
		s.cover = FLOAT_MAX;
		s.isBareBuilder = false;
		for (const auto& st : s.statics) {
			const float cover = GetCoverAt(st.second);
			s.cover = std::min(s.cover, cover);
			const CCircuitUnit* unit = (cover <= 0.f) ? circuit->GetTeamUnit(st.first) : nullptr;
			s.isBareBuilder |= (unit != nullptr) && unit->GetCircuitDef()->IsMobile();  // a constructor: the mobile one
		}
		s.cover = s.statics.empty() ? 0.f : s.cover;
		s.force = GetForceAt(s.pos);
		s.anchors = 0.f;
		for (const auto& kv : anchors) {
			s.anchors += (kv.second.siteId == s.id) ? GetPowerInTime(s, kv.first, kv.second.spot) : 0.f;
		}
		s.comm = (call.post.siteId == s.id) ? GetPowerInTime(s, call.commId, call.post.spot) : 0.f;
		s.pickets = GetBodyAt(s, PicketBody(s.id));
		s.riots = s.guards = 0.f;
		s.riotCount = 0;
		s.isTarget = false;
		const float strong = s.cover + s.anchors + s.comm;
		s.isPoor = (strong > 0.f) && (strong >= (s.isPoor ? POOR_KEEP : 1.f) * s.biggest);
	}
	// Our riots at each site by plain power, wherever they stand: anchored, and guarding (the site nearest them,
	// FindGuardSite); the other guards
	auto addRiot = [this](int i, CCircuitUnit* unit) {
		sites[i].riots += GetOurPower(unit);
		++sites[i].riotCount;
	};
	for (const auto& kv : anchors) {
		CCircuitUnit* unit = circuit->GetTeamUnit(kv.first);
		const int i = (unit != nullptr) ? FindSite(kv.second.siteId) : -1;
		if (i >= 0) {
			addRiot(i, unit);
		}
	}
	auto addGuard = [&](CCircuitUnit* unit) {
		const int i = FindGuardSite(unit);
		if ((i >= 0) && unit->GetCircuitDef()->IsRoleRiot()) {
			addRiot(i, unit);
		} else if (i >= 0) {
			sites[i].guards += GetOurPower(unit);
		}
	};
	for (IFighterTask* t : circuit->GetMilitaryManager()->GetTasks(IFighterTask::FightType::GUARD)) {
		for (CCircuitUnit* unit : t->GetAssignees()) {
			addGuard(unit);
		}
	}
	// Guards on loan to a cluster attack (quota.cluster) still guard their sites (they fight nearby, and come back)
	circuit->GetMilitaryManager()->GetClusterPlanner()->ForEachLent(IFighterTask::FightType::GUARD, addGuard);
	// A target: a tracked raid reaches it within horizon_sec, and no later than the attractive site it reaches soonest
	// (converge's guess of its target)
	for (const SRaid& r : raids) {
		const float maxSec = r.isTracked ? std::min(cfg.horizonSec, GetSoonestAttractive(r)) : -1.f;
		for (size_t i = 0; i < sites.size(); ++i) {
			sites[i].isTarget |= (r.siteSec[i] <= maxSec);
		}
	}
}

void CRaidDefence::UpdateNeed()
{
	// T: the tracked raids (not rushes) that reach an attractive site within TRACK_KEEP x horizon_sec. D: margin x T
	// less riot_cut x the plain power (no raid_thr_mod) of the anchored riots, wherever they stand; at most max_share
	// of our raid groups' strength (no cap while outnumbered), never below the standing pickets: min_share of all our
	// raiders of the roles, rounded up to whole units (one while we have any), each at a defending unit's mean strength
	threatT = 0.f;
	for (const SRaid& r : raids) {
		const bool isThreat = r.isTracked && !r.isRush && (GetSoonestAttractive(r) <= TRACK_KEEP * cfg.horizonSec);
		threatT += isThreat ? r.threat : 0.f;
	}
	oneOurs = (defendingCount > 0) ? reserveR / defendingCount : (raiderCount > 0) ? raiderPower / raiderCount : 0.f;
	floorD = std::max(std::ceil(cfg.minShare * raiderCount - 0.01f), 0.f) * oneOurs;
	riotsD = 0.f;
	for (const auto& kv : anchors) {
		CCircuitUnit* unit = circuit->GetTeamUnit(kv.first);
		riotsD += (unit != nullptr) ? cfg.riotCut * IFighterTask::GetCoverPower(unit) : 0.f;
	}
	const float cap = siege.isOutnumbered ? FLOAT_MAX : cfg.maxShare * GetRaidStrength();
	needD = std::max(std::min(cfg.margin * threatT - riotsD, cap), floorD);
}

/*
 * Time and strength
 */

float CRaidDefence::GetSec(const SSite& site, const AIFloat3& pos, float speed) const
{
	// The site's map, else the straight line (no map yet, or a spot our raiders can't reach: a hover on water)
	const float sec = site.map.GetSec(pos, speed);
	return (sec >= 0.f) ? sec : GetStraightSec(pos, site.pos, speed);
}

float CRaidDefence::GetSecTo(const AIFloat3& pos, float speed, const AIFloat3& spot) const
{
	// The map of the site nearest spot, then the straight hop
	const int i = FindNearestSite(sites, spot, [](const SSite&) { return true; });
	return (i < 0) ? GetStraightSec(pos, spot, speed)
			: GetSec(sites[i], pos, speed) + GetStraightSec(sites[i].pos, spot, speed);
}

float CRaidDefence::GetArriveSec(const SSite& site, CCircuitUnit* unit) const
{
	return GetArriveSec(site, unit->GetPos(circuit->GetLastFrame()), unit->GetCircuitDef()->GetSpeed());
}

float CRaidDefence::GetArriveSec(const SSite& site, const AIFloat3& pos, float speed) const
{
	// 0 there already (within 1.5 x anchor_leash), else its walk
	return (pos.SqDistance2D(site.pos) <= SQUARE(cfg.anchorLeash * 1.5f)) ? 0.f : GetSec(site, pos, speed);
}

void CRaidDefence::NoteTracked(int frame)
{
	// A raid first tracked: its time then to the site it reaches soonest, and our nearest group's (the loss log)
	for (SRaid& r : raids) {
		if (r.isTracked && (r.hist.trackFrame < 0) && !r.siteSec.empty()) {
			const size_t i = std::min_element(r.siteSec.begin(), r.siteSec.end()) - r.siteSec.begin();
			r.hist = {frame, sites[i].id, r.siteSec[i], GetGroupSec(sites[i]), -1};
		}
	}
}

float CRaidDefence::GetGroupSec(const SSite& site) const
{
	float minSec = NONE_SEC;
	for (const SGroup& g : groups) {
		minSec = std::min(minSec, GetSec(site, g.pos, repSpeed));
	}
	return minSec;
}

float CRaidDefence::GetOurPower(CAllyUnit* unit) const
{
	return IFighterTask::GetCoverPower(unit) * GetUnitPowerMod(unit->GetCircuitDef());
}

float CRaidDefence::GetInterposeSec(const SSite& site, const AIFloat3& pos, float speed) const
{
	// 0 at the post spot already, else to the site (its map) and out to the spot: one on the raid's side of the site is
	// counted later than it is, never earlier
	return (pos.SqDistance2D(site.post) <= SQUARE(ANCHOR_MOVE_DIST)) ? 0.f
			: GetSec(site, pos, speed) + GetStraightSec(site.pos, site.post, speed);
}

bool CRaidDefence::IsInterposed(const SSite& site, CCircuitUnit* unit) const
{
	return IsInterposed(site, unit->GetPos(circuit->GetLastFrame()), unit->GetCircuitDef()->GetSpeed());
}

float CRaidDefence::GetPowerInTime(const SSite& site, ICoreUnit::Id id, const AIFloat3& spot) const
{
	// Interposed in time, or (an anchored riot) at its own spot already
	CCircuitUnit* unit = circuit->GetTeamUnit(id);
	if (unit == nullptr) {
		return 0.f;
	}
	const bool isAtSpot = utils::is_valid(spot)
			&& (unit->GetPos(circuit->GetLastFrame()).SqDistance2D(spot) <= SQUARE(ANCHOR_MOVE_DIST));
	return (isAtSpot || IsInterposed(site, unit)) ? GetOurPower(unit) : 0.f;
}

float CRaidDefence::GetEarliest(const std::vector<SRaid>& list, size_t site, bool isRush, const SRaid** outRaid) const
{
	const SRaid* best = nullptr;
	float earliest = NONE_SEC;
	for (const SRaid& r : list) {
		if ((isRush || !r.isRush) && (r.siteSec[site] < earliest)) {
			earliest = r.siteSec[site];
			best = &r;
		}
	}
	if (outRaid != nullptr) {
		*outRaid = best;
	}
	return earliest;
}

int CRaidDefence::FindGuardSite(CCircuitUnit* unit) const
{
	// A guard's (guard slots): the site nearest it within anchor_leash; -1: none (one out on the map with its unit)
	const AIFloat3& pos = unit->GetPos(circuit->GetLastFrame());
	return FindNearestSite(sites, pos, [this, &pos](const SSite& s) {
		return s.pos.SqDistance2D(pos) <= SQUARE(cfg.anchorLeash);
	});
}

float CRaidDefence::GetSoonestAttractive(const SRaid& r) const
{
	float soonest = NONE_SEC;
	for (size_t i = 0; i < sites.size(); ++i) {
		soonest = sites[i].isPoor ? soonest : std::min(soonest, r.siteSec[i]);
	}
	return soonest;
}

float CRaidDefence::GetCoverAt(const AIFloat3& pos) const
{
	float cover = 0.f;
	for (const STurret& t : turrets) {
		cover += (t.pos.SqDistance2D(pos) <= SQUARE(t.range)) ? t.power : 0.f;
	}
	return cover;
}

int CRaidDefence::CountTurrets(const AIFloat3& pos, float radius) const
{
	return std::count_if(turrets.begin(), turrets.end(), [&](const STurret& t) {
		return t.pos.SqDistance2D(pos) <= SQUARE(radius);
	});
}

float CRaidDefence::GetForceAt(const AIFloat3& pos) const
{
	// The force balance's enemy force, aircraft aside: our raiders and turrets fight on the ground
	CAttackBalance::SForce force;
	circuit->GetMilitaryManager()->GetAttackBalance()->GetForceAt(pos, nullptr, false, force);
	return force.enemy - force.air;
}

float CRaidDefence::GetAnchorsNear(const AIFloat3& pos, float radius, int siteId) const
{
	// The anchored hunters and the called commander standing within radius of pos (siteId >= 0: only that site's)
	const int frame = circuit->GetLastFrame();
	auto powerOf = [this, frame, &pos, radius, siteId](ICoreUnit::Id id, int itsSiteId) {
		CCircuitUnit* unit = ((siteId < 0) || (itsSiteId == siteId)) ? circuit->GetTeamUnit(id) : nullptr;
		return ((unit != nullptr) && (unit->GetPos(frame).SqDistance2D(pos) <= SQUARE(radius)))
				? GetOurPower(unit) : 0.f;
	};
	float power = (call.commId >= 0) ? powerOf(call.commId, call.post.siteId) : 0.f;
	for (const auto& kv : anchors) {
		power += powerOf(kv.first, kv.second.siteId);
	}
	return power;
}

float CRaidDefence::GetCofAt(float strength, const AIFloat3& pos) const
{
	// Our strength there with the turret cover and strongpoints standing there, over the enemy's force there
	return (strength + GetCoverAt(pos) + GetAnchorsNear(pos, FIGHT_RADIUS)) / std::max(GetForceAt(pos), THREAT_MIN);
}

float CRaidDefence::GetDefencePower(const ISquadTask* g) const
{
	// GetSafeThreat in raid defence's measure: a raid group's (not the plan's yet) with each unit x GetUnitPowerMod, as
	// a defence group counts its own
	if (!cfg.isRaidFactor || (g->GetFightType() == IFighterTask::FightType::RAID_DEFEND)) {
		return g->GetSafeThreat();
	}
	const float mod = g->GetSafeThreat() / std::max(g->GetRallyStrength(), THREAT_MIN);
	float sum = 0.f;
	for (CCircuitUnit* unit : g->GetAssignees()) {
		sum += GetOurPower(unit) * mod;
	}
	return sum;
}

float CRaidDefence::GetRaidStrength() const
{
	float sum = 0.f;
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	for (IFighterTask::FightType type : {IFighterTask::FightType::RAID, IFighterTask::FightType::RAID_DEFEND}) {
		for (const IFighterTask* t : militaryMgr->GetTasks(type)) {
			const ISquadTask* g = static_cast<const ISquadTask*>(t);
			if (!g->IsDead() && (g->GetLeader() != nullptr)) {
				sum += GetDefencePower(g);
			}
		}
	}
	return sum;
}

const CRaidDefence::SRaid* CRaidDefence::FindRaid(int id) const
{
	auto it = std::find_if(raids.begin(), raids.end(), [id](const SRaid& r) { return r.id == id; });
	return (it != raids.end()) ? &*it : nullptr;
}

const CRaidDefence::SRaid* CRaidDefence::FindRaidOf(ICoreUnit::Id enemyId) const
{
	auto it = std::find_if(raids.begin(), raids.end(), [enemyId](const SRaid& r) {
		return std::binary_search(r.members.begin(), r.members.end(), enemyId);
	});
	return (it != raids.end()) ? &*it : nullptr;
}

int CRaidDefence::FindSite(int id) const
{
	auto it = std::find_if(sites.begin(), sites.end(), [id](const SSite& s) { return s.id == id; });
	return (it != sites.end()) ? std::distance(sites.begin(), it) : -1;
}

int CRaidDefence::DefendedSite(const SGroup& g) const
{
	auto it = detachments.find(g.body);
	return (it != detachments.end()) ? FindSite(it->second.siteId) : PostOf(g);
}

/*
 * Pickets and converge
 */

std::vector<int> CRaidDefence::GetPosts() const
{
	std::vector<int> posts;
	for (size_t i = 0; i < sites.size(); ++i) {
		if (!sites[i].isPoor) {
			posts.push_back(i);
		}
	}
	if (posts.empty()) {  // every site
		posts.resize(sites.size());
		std::iota(posts.begin(), posts.end(), 0);
	}
	return posts;
}

float CRaidDefence::GetDwellSec(const SRaid& r, const SSite& site) const
{
	// dwell_share x the raid's time to kill all of the site's statics (it stands there to shoot them): their full
	// health over the members' DPS (blip_as for a fast blip); 0: off, no statics or no known DPS
	if ((cfg.dwellShare <= 0.f) || site.statics.empty()) {
		return 0.f;
	}
	const CEnemyManager::EnemyUnits& hostiles = circuit->GetMapManager()->GetHostileUnits();
	float dps = 0.f;
	for (ICoreUnit::Id id : r.members) {
		auto it = hostiles.find(id);
		const CCircuitDef* edef = (it != hostiles.end()) ? GetGuessDef(it->second) : nullptr;
		dps += (edef != nullptr) ? edef->GetDps() : 0.f;
	}
	if (dps <= 0.f) {
		return 0.f;
	}
	float health = 0.f;
	for (const auto& st : site.statics) {
		const CCircuitUnit* unit = circuit->GetTeamUnit(st.first);
		health += (unit != nullptr) ? unit->GetCircuitDef()->GetHealth() : 0.f;
	}
	return cfg.dwellShare * health / dps;
}

int CRaidDefence::FindSoonestHeld(const SRaid& r) const
{
	// The attractive site the raid reaches soonest; -1: none
	return FindBest(sites.size(), [this](size_t i) { return !sites[i].isPoor; },
			[&r](size_t i) { return -r.siteSec[i]; });
}

void CRaidDefence::UpdateConverge(int frame)
{
	// A tracked raid (not a rush) whose attractive site it reaches soonest holds under cof_ideal of it in time (its
	// pickets, cover, anchors and commander) gets the pickets of the other posts (not one a tracked raid reaches
	// soonest), and with converge_guards the free raider guards (GetFreeGuard: as tier 2 takes them), those that get to
	// the site before it first (or within dwell_share of its time to kill the site's statics: GetDwellSec), till the
	// site holds cof_ideal or none is left in time; not when all of them would leave it under cof_attack (the pickets
	// keep their own escape). They are a detachment: they head for the post of the attractive site the raid reaches
	// soonest (it follows the raid, switching site once another is FOLLOW_SEC sooner) and fight the raid; back to the
	// posts (UpdatePickets: free, with escape, once calm) once it is gone, untracked, left to the strongpoints or no
	// longer beaten by all of them (COF under cof_fight where it is). That raid gets no new converge for
	// converge_cooldown_sec
	for (auto it = detachments.begin(); it != detachments.end();) {
		const int id = it->first;
		float total = 0.f;
		for (const SGroup& g : groups) {
			total += ((g.body == id) && !g.isFleeing) ? g.strength : 0.f;
		}
		const SRaid* r = FindRaid(id);
		if ((total > 0.f) && (r != nullptr) && IsTarget(*r, true) && (GetCofAt(total, r->pos) >= cfg.cofFight)) {
			SDetachment& d = it->second;
			const int i = FindSoonestHeld(*r);
			const int own = FindSite(d.siteId);
			if ((i >= 0) && ((own < 0) || (i == own) || (r->siteSec[i] + FOLLOW_SEC < r->siteSec[own]))) {
				d.siteId = sites[i].id;
				d.goal = sites[i].post;
			}
			++it;
			continue;
		}
		circuit->DLOG("RAIDDEF converge #%i ends: %.1f back to the posts", id, total);
		for (SGroup& g : groups) {
			if ((g.body == id) && !g.task->IsDead()) {
				g.task->SetOrder(SOrder());  // no raid, no fight (its escape back); it waits there till dealt
			}
			g.body = (g.body == id) ? 0 : g.body;
		}
		convergeEnds[id] = frame;
		it = detachments.erase(it);
	}
	emptied.clear();
	std::erase_if(convergeEnds, [this, frame](const auto& kv) { return frame - kv.second >= cfg.convergeCoolFrames; });
	// Debug: why each raid gets no pickets (the loss line shows it)
	const bool isLog = circuit->IsDebugLog();
	convergeWhy.clear();
	auto note = [this, isLog](const SRaid& r, int i, const std::string& why) {
		if (isLog) {
			convergeWhy[r.id] = utils::string_format("post #%i, ", (i >= 0) ? sites[i].id : -1) + why;
		}
	};
	std::vector<bool> isRaided(sites.size(), false);
	for (const SRaid& r : raids) {
		const int i = (r.isTracked && !r.isRush) ? FindSoonestHeld(r) : -1;
		if (i >= 0) {
			isRaided[i] = true;
		}
	}
	for (const SRaid& r : raids) {
		const int i = FindSoonestHeld(r);
		if (!r.isTracked || r.isRush || (i < 0) || detachments.contains(r.id) || convergeEnds.contains(r.id)
			|| !IsTarget(r))
		{
			note(r, i, !r.isTracked ? "untracked" : r.isRush ? "a rush" : (i < 0) ? "no post"
					: detachments.contains(r.id) ? "converging" : convergeEnds.contains(r.id) ? "cooling down"
					: (r.unseenSec > 0.f) ? "out of sight" : "not a target (strongpoints hold it)");
			continue;
		}
		const SSite& s = sites[i];
		const float held = s.GetHeld();
		if (held >= cfg.cofIdeal * r.force) {
			note(r, i, utils::string_format("its post holds it (%.1f of force %.1f)", held, r.force));
			continue;
		}
		std::vector<std::pair<float, IFighterTask*>> lenders;  // arrival, picket group or guard
		std::vector<int> lent;  // the posts it may take pickets from (the minute line)
		const float deadline = r.siteSec[i] + GetDwellSec(r, s);  // the raid there, and its time on target
		float total = 0.f;
		float raided = 0.f;  // debug: pickets left out at raided posts ...
		float slow = 0.f;  // ... and too slow to beat the raid there
		auto lend = [&](IFighterTask* task, float sec, float strength) {
			if (sec < deadline) {
				lenders.push_back({sec, task});
				total += strength;
			} else {
				slow += strength;
			}
		};
		for (const SGroup& g : groups) {
			const int k = PostOf(g);
			if ((k < 0) || g.isFleeing || g.task->IsDead()) {
				continue;
			}
			if (isRaided[k]) {
				raided += (k != i) ? g.strength : 0.f;
				continue;
			}
			lend(g.task, GetArriveSec(s, g.pos, g.task->GetLowestSpeed()), g.strength);
			lent.push_back(k);
		}
		for (IFighterTask* t : circuit->GetMilitaryManager()->GetTasks(IFighterTask::FightType::GUARD)) {
			CCircuitUnit* unit = cfg.isConvergeGuards ? GetFreeGuard(t, frame) : nullptr;
			if (unit != nullptr) {
				lend(t, GetArriveSec(s, unit), GetGuardStrength(unit));
			}
		}
		if (held + total < cfg.cofAttack * r.force) {
			note(r, i, utils::string_format("too few: held %.1f + %.1f in time < %.1f (%.1f at raided posts, %.1f too "
					"slow for its %.0f s)", held, total, cfg.cofAttack * r.force, raided, slow, deadline));
			continue;
		}
		std::sort(lenders.begin(), lenders.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
		std::vector<IFighterTask*> from;
		for (const auto& l : lenders) {
			from.push_back(l.second);
		}
		const float taken = Detach(r, from, s, cfg.cofIdeal * r.force - held, frame);
		if (taken > 0.f) {
			// The posts it took every picket from (the minute line; emptied once each)
			int bare = 0;
			for (int k : lent) {
				size_t left = 0;
				for (const SGroup& g : groups) {
					left += ((PostOf(g) == k) && !g.task->IsDead()) ? g.task->GetAssignees().size() : 0;
				}
				if ((left == 0) && (std::find(emptied.begin(), emptied.end(), k) == emptied.end())) {
					emptied.push_back(k);
					++bare;
				}
			}
			++convergeStarts;
			circuit->DLOG("RAIDDEF converge #%i: raid (force %.1f) on site #%i (held %.1f), %.1f from other posts and "
					"guards, %i posts emptied", r.id, r.force, s.id, held, taken, bare);
		} else {
			note(r, i, "no units to take");
		}
	}
}

float CRaidDefence::Detach(const SRaid& r, const std::vector<IFighterTask*>& from, const SSite& site, float need,
		int frame)
{
	// A detachment against r of the groups and guards from, in that order (TakeFrom), till it takes need:
	// it heads for the site's post and fights r (the plan's fight: their escape off). The strength taken; 0: none
	std::vector<CCircuitUnit*> units;
	float taken = 0.f;
	for (size_t k = 0; (k < from.size()) && (taken < need); ++k) {
		float strength;
		const std::vector<CCircuitUnit*> some = TakeFrom(from[k], site.pos, need - taken, 1.f, strength);
		units.insert(units.end(), some.begin(), some.end());
		taken += strength;
	}
	if (units.empty()) {
		return 0.f;
	}
	SOrder order;
	order.goal = site.post;
	order.body = order.raidId = r.id;
	order.isFight = true;
	MoveUnits(units, order);
	SDetachment& d = detachments[r.id];
	d.goal = site.post;
	d.siteId = site.id;
	d.strength = taken;
	NoteAttack(r.id, frame);
	return taken;
}

void CRaidDefence::UpdatePickets()
{
	// The free defence units (a new recruit, back from a converge, a gone post's; calm) go a unit at a time to the post
	// with the fewest, the soonest raided first, each the unit that gets there soonest. Then the rebalance: while the
	// post with the most that no raid makes for is 2 apart from the fewest (1 when that one is a raid's target), its
	// calm picket nearest that one moves there, at most rebalance_share of the posts' pickets a second (at least one;
	// 0: none). Then the rotation (help and rotate): the calm pickets standing at the quiet posts (no raid due within
	// horizon_sec) join those moves, and two trade posts while one of them moves, no post that isn't quiet gets its
	// unit later, and that cuts the sum of their squared arrival times: a gap is filled by its neighbour's picket, that
	// one's by the next, and none crosses the base.
	// picket_shortfall counts what a post holds steadily by power (GetSteady and its units, in our raiders' mean), the
	// fewest in whole pickets. With concentration the fewest and the most are against each post's share
	// (GetPicketShares). A post with a bare builder (SSite::isBareBuilder) and no riot or picket goes first. No posts
	// (no sites): they keep their orders
	const int frame = circuit->GetLastFrame();
	const std::vector<int> posts = GetPosts();
	if (posts.empty()) {
		emptied.clear();
		return;
	}
	const float one = (cfg.isPicketShortfall && (raiderPower > 0.f)) ? raiderPower / raiderCount : 0.f;
	// A type that goes in squads ("squad") is a whole picket only with that many: the fewest is by whole pickets, the
	// soonest raided first, so a post begun gets the rest of its squad before another post gets its first
	auto weight = [this, one](CCircuitUnit* unit) {
		return (one > 0.f) ? GetOurPower(unit) / one : 1.f / unit->GetCircuitDef()->GetSquadSize();
	};
	auto whole = [](float value) { return std::floor(value + 1e-3f); };  // whole pickets (three thirds are one)
	std::vector<float> load(sites.size(), 0.f);
	std::vector<size_t> count(sites.size(), 0);  // pickets
	std::vector<bool> isPost(sites.size(), false);
	for (int i : posts) {
		isPost[i] = true;
		load[i] = (one > 0.f) ? sites[i].GetSteady() / one : 0.f;
	}
	std::vector<CCircuitUnit*> free;
	std::vector<std::pair<int, CCircuitUnit*>> standing;  // the calm pickets at their posts
	for (const SGroup& g : groups) {
		if (g.task->IsDead()) {
			continue;
		}
		const int i = PostOf(g);
		if ((i >= 0) && isPost[i]) {
			const bool isCalm = IsCalm(g.task, frame);
			count[i] += g.task->GetAssignees().size();
			for (CCircuitUnit* unit : g.task->GetAssignees()) {
				load[i] += weight(unit);
				if (isCalm) {
					standing.emplace_back(i, unit);
				}
			}
		} else if (!detachments.contains(g.body) && IsCalm(g.task, frame)) {
			// not in a fight nor fleeing (one that is goes when it is over), nor converging
			free.insert(free.end(), g.task->GetAssignees().begin(), g.task->GetAssignees().end());
		}
	}
	float total = 0.f;  // what the posts hold, the free units too
	for (int i : posts) {
		total += load[i];
	}
	for (CCircuitUnit* unit : free) {
		total += weight(unit);
	}
	const std::vector<float> share = GetPicketShares(posts);
	// How much more post a holds over its share than post b; equal shares cancel exactly (the loads' difference)
	auto gap = [&](int a, int b) { return (load[a] - load[b]) - (share[a] - share[b]) * total; };
	auto fewest = [&]() {
		return posts[FindBest(posts.size(), [](size_t) { return true; }, [&](size_t k) {
			const SSite& s = sites[posts[k]];
			const float held = whole(load[posts[k]]);
			const bool isBare = s.isBareBuilder && (s.riotCount == 0) && ((count[posts[k]] == 0) || (held < 1.f));
			return std::make_tuple(isBare, share[posts[k]] * total - held, -s.earlyAny);
		})];
	};
	// A unit's move: to post 'to' from its own post 'home' (-1: a free unit); it moves while they differ
	struct SMove {
		CCircuitUnit* unit;
		int home;
		int to;
	};
	std::vector<SMove> moves;
	auto add = [&](CCircuitUnit* unit, int from, int to) {
		moves.push_back({unit, from, to});
		load[to] += weight(unit);
		++count[to];
		if (from >= 0) {
			load[from] -= weight(unit);
			--count[from];
		}
	};
	while (!free.empty()) {
		const int i = fewest();
		auto it = std::min_element(free.begin(), free.end(), [&](CCircuitUnit* a, CCircuitUnit* b) {
			return GetArriveSec(sites[i], a) < GetArriveSec(sites[i], b);
		});
		add(*it, -1, i);
		free.erase(it);
	}
	// The rebalance leaves the giver no worse off than the taker: 2 apart, in the moving unit's weight. 1 apart when a
	// tracked raid (not a rush) makes for the taker (converge's guess, within horizon_sec), FOLLOW_SEC before the
	// giver (one wavering between the two moves nothing), and the unit gets there by converge's deadline (its arrival
	// and dwell): a target never gives, and once the raid is gone 2 apart holds the unit there. A squad begun at the
	// taker is finished: the giver's begun squad counts as whole, the taker's not at all
	auto isFill = [&](int from, int to, CCircuitUnit* unit) {
		const float sec = GetArriveSec(sites[to], unit);
		return std::any_of(raids.begin(), raids.end(), [&](const SRaid& r) {
			return r.isTracked && !r.isRush && (r.siteSec[to] <= cfg.horizonSec) && (FindSoonestHeld(r) == to)
					&& (r.siteSec[to] + FOLLOW_SEC <= r.siteSec[from])
					&& (sec <= r.siteSec[to] + GetDwellSec(r, sites[to]));
		});
	};
	size_t pickets = 0;
	for (int i : posts) {
		pickets += count[i];
	}
	const size_t maxMoves = (cfg.rebalanceShare > 0.f)
			? std::max<size_t>(size_t(cfg.rebalanceShare * pickets), 1) : 0;
	std::vector<CCircuitUnit*> rebalanced;
	while (rebalanced.size() < maxMoves) {
		const int to = fewest();
		const int k = FindBest(posts.size(), [&](size_t k) { return !sites[posts[k]].isTarget; }, [&](size_t k) {
			return gap(posts[k], to);
		});
		const int from = (k >= 0) ? posts[k] : to;
		const float begun = (one > 0.f) ? 0.f : load[to] - whole(load[to]);
		const float diff = gap(from, to) + ((begun > 1e-3f) ? begun - whole(-load[from]) - load[from] : 0.f);
		CCircuitUnit* nearest = (diff > 0.f) ? GetNearestPicket(from, sites[to].pos, rebalanced) : nullptr;
		const float picket = ((nearest != nullptr) && (one > 0.f)) ? weight(nearest) : 1.f;
		if ((nearest == nullptr) || (diff + 1e-3f < (isFill(from, to, nearest) ? 1.f : 2.f) * picket)) {
			break;
		}
		circuit->DLOG("RAIDDEF rebalance: %s %i from site #%i to #%i (holding %.1f of %.1f and %.1f of %.1f)",
				nearest->GetCircuitDef()->GetDef()->GetName(), nearest->GetId(), sites[from].id, sites[to].id,
				load[from], share[from] * total, load[to], share[to] * total);
		add(nearest, from, to);
		rebalanced.push_back(nearest);
	}
	// The rotation: the calm pickets standing at the quiet posts join (not one the rebalance moves)
	auto isQuiet = [this](int i) { return sites[i].early > cfg.horizonSec; };
	const size_t firstStanding = moves.size();
	for (const auto& [i, unit] : standing) {
		if (isQuiet(i) && (std::find(rebalanced.begin(), rebalanced.end(), unit) == rebalanced.end())) {
			moves.push_back({unit, i, i});
		}
	}
	std::vector<std::vector<float>> secs(moves.size(), std::vector<float>(sites.size(), -1.f));
	auto sec = [&](size_t m, int i) {  // read once
		float& s = secs[m][i];
		s = (s < 0.f) ? GetArriveSec(sites[i], moves[m].unit) : s;
		return s;
	};
	float dealLongest = 0.f;  // debug: the longest walk without the rotation
	for (size_t m = 0; m < firstStanding; ++m) {
		dealLongest = std::max(dealLongest, sec(m, moves[m].to));
	}
	bool isTraded = true;
	for (int pass = 0; isTraded && (pass < ROTATE_PASSES); ++pass) {
		isTraded = false;
		for (size_t a = 0; a < moves.size(); ++a) {
			for (size_t b = a + 1; b < moves.size(); ++b) {
				SMove& ma = moves[a];
				SMove& mb = moves[b];
				if ((ma.to == mb.to) || ((ma.to == ma.home) && (mb.to == mb.home))
					|| (weight(ma.unit) != weight(mb.unit)))
				{
					continue;  // the same post, two standing at home, or a trade that would break up a squad
				}
				const float aa = sec(a, ma.to), bb = sec(b, mb.to), ab = sec(a, mb.to), ba = sec(b, ma.to);
				const bool isNoLater = (isQuiet(ma.to) || (ba <= aa)) && (isQuiet(mb.to) || (ab <= bb));
				if (isNoLater && (SQUARE(ab) + SQUARE(ba) < SQUARE(aa) + SQUARE(bb))) {
					std::swap(ma.to, mb.to);
					isTraded = true;
				}
			}
		}
	}
	std::vector<std::vector<CCircuitUnit*>> sends(sites.size());
	std::vector<CCircuitUnit*> moving;  // no arrival joins a group led by one of these (it is leaving)
	int passed = 0;  // debug: standing pickets passing along
	float longest = 0.f;
	for (size_t m = 0; m < moves.size(); ++m) {
		if (moves[m].to != moves[m].home) {
			sends[moves[m].to].push_back(moves[m].unit);
			moving.push_back(moves[m].unit);
			passed += (m >= firstStanding) ? 1 : 0;
			longest = std::max(longest, sec(m, moves[m].to));
		}
	}
	if (passed > 0) {
		circuit->DLOG("RAIDDEF rotate: %i moves, %i of them standing pickets passing along, longest %.0f s (a plain "
				"deal: %.0f s)", (int)firstStanding + passed, passed, longest, dealLongest);
	}
	for (size_t i = 0; i < sites.size(); ++i) {
		if (!sends[i].empty()) {
			MoveUnits(sends[i], GetPicketOrder(i), moving);
		}
	}
	// The minute line: posts a converge emptied this second that this deal left without a picket
	for (int k : emptied) {
		convergeBare += (isPost[k] && (count[k] == 0)) ? 1 : 0;
	}
	emptied.clear();
}

std::vector<float> CRaidDefence::GetPicketShares(const std::vector<int>& posts) const
{
	// Each post's share of the pickets: concentration of them by the threat that reaches it (T's raids: tracked, not
	// rushes, each at every post within TRACK_KEEP x horizon_sec), the rest evenly; no such raid: evenly
	std::vector<float> threat(sites.size(), 0.f);
	float sum = 0.f;
	for (const SRaid& r : raids) {
		for (int i : posts) {
			if (r.isTracked && !r.isRush && (r.siteSec[i] <= TRACK_KEEP * cfg.horizonSec)) {
				threat[i] += r.threat;
				sum += r.threat;
			}
		}
	}
	const float c = (sum > 0.f) ? cfg.concentration : 0.f;
	std::vector<float> share(sites.size(), 0.f);
	for (int i : posts) {
		share[i] = (1.f - c) / posts.size() + c * threat[i] / std::max(sum, THREAT_MIN);
	}
	return share;
}

CCircuitUnit* CRaidDefence::GetNearestPicket(int site, const AIFloat3& pos,
		const std::vector<CCircuitUnit*>& skip) const
{
	// The calm picket of the post nearest pos, not one of skip
	const int frame = circuit->GetLastFrame();
	CCircuitUnit* nearest = nullptr;
	float minSqDist = FLOAT_MAX;
	for (const SGroup& g : groups) {
		if ((g.body != PicketBody(sites[site].id)) || g.task->IsDead() || !IsCalm(g.task, frame)) {
			continue;
		}
		for (CCircuitUnit* unit : g.task->GetAssignees()) {
			const float sqDist = unit->GetPos(frame).SqDistance2D(pos);
			if ((sqDist < minSqDist) && (std::find(skip.begin(), skip.end(), unit) == skip.end())) {
				minSqDist = sqDist;
				nearest = unit;
			}
		}
	}
	return nearest;
}

CRaidDefence::SOrder CRaidDefence::GetPicketOrder(size_t site) const
{
	// Watch toward the approach while no raid comes, else wait at the post's spot; free to attack the raid that reaches
	// it soonest; its own escape
	const SRaid* raid = nullptr;
	GetEarliest(raids, site, false, &raid);
	SOrder order;
	order.goal = sites[site].watch;
	order.body = PicketBody(sites[site].id);
	order.raidId = ((raid != nullptr) && raid->isTracked) ? raid->id : -1;
	return order;
}

float CRaidDefence::GetBodyAt(const SSite& site, int body) const
{
	float sum = 0.f;
	for (const SGroup& g : groups) {
		const bool isIn = (g.body == body) && !g.isFleeing && IsInterposed(site, g.pos, g.task->GetLowestSpeed());
		sum += isIn ? g.strength : 0.f;
	}
	return sum;
}

bool CRaidDefence::IsTarget(const SRaid& r, bool isCurrent) const
{
	// A raid a converge may go for: real, in sight or radar (the current one: out of both too, till
	// it is forgotten: a raid that killed a mex and left our sight goes on to the next one), tracked, and not one the
	// strongpoints there beat on their own (turrets, anchored riots, the called commander: COF without us of cof_fight;
	// the current one: cof_attack), which is left to them while it isn't hitting our assets: one that is shows they
	// don't hold it. A rush is the set piece's: ours only engaged at a strongpoint, while the set piece isn't on it
	const float held = isCurrent ? cfg.cofAttack : cfg.cofFight;
	const bool isHeld = (GetCofAt(0.f, r.pos) >= held) && !IsHitting(r);
	if (r.members.empty() || ((r.unseenSec > 0.f) && !isCurrent) || !r.isTracked || isHeld) {
		return false;
	}
	const CSetPiece* setPiece = circuit->GetMilitaryManager()->GetSetPiece();
	auto isSetPiece = [setPiece](ICoreUnit::Id id) { return setPiece->IsMember(id); };
	return !r.isRush || (IsEngaged(r)
			&& !(setPiece->IsLive() && std::any_of(r.members.begin(), r.members.end(), isSetPiece)));
}

bool CRaidDefence::IsEngaged(const SRaid& r) const
{
	// At a strongpoint: in turret range, or within its range of an anchored riot or the called commander
	return (GetCoverAt(r.pos) > 0.f) || (GetAnchorsNear(r.pos, r.range + ENGAGED_SLACK) > 0.f);
}

bool CRaidDefence::IsHitting(const SRaid& r) const
{
	// Fixed on our assets: it shows the strongpoints don't hold it
	const int frame = circuit->GetLastFrame();
	return std::any_of(r.members.begin(), r.members.end(), [this, frame](ICoreUnit::Id id) {
		return IsRecentAttacker(id, frame);
	});
}

AIFloat3 CRaidDefence::GetLeadPos(const CEnemyInfo* enemy, const AIFloat3& from, float speed,
		const AIFloat3& goal) const
{
	// Where it meets it; from interpose_near_sec of our travel time to it now, more and more toward goal instead, all
	// of the way from interpose_far_sec on: a far raid isn't chased, it is waited for between it and our statics
	const AIFloat3 lead = enemy->GetInterceptPos(from, speed, cfg.leadSec, cfg.leadFullSec, cfg.leadNoneSec);
	if (!utils::is_valid(goal)) {
		return lead;
	}
	const float sec = from.distance2D(enemy->GetPos()) / std::max(speed, 1.f);
	return goal + (lead - goal) * utils::smooth_fade(sec, cfg.interposeNearSec, cfg.interposeFarSec);
}

void CRaidDefence::NoteAttack(int raidId, int frame)
{
	for (SRaid& r : raids) {
		if ((r.id == raidId) && (r.hist.attackFrame < 0)) {
			r.hist.attackFrame = frame;
		}
	}
}

void CRaidDefence::OrderGroups()
{
	// A picket its post's order (UpdatePickets has moved the rest); a converging one its detachment's: to the raided
	// site's post, free to attack the raid, the plan's fight (its escape off), boosted by the strength the plan counts
	// there. Each also fights with its partners near it (GetShareBoosts). A new recruit keeps its own till
	// UpdatePickets deals it out
	const int frame = circuit->GetLastFrame();
	for (auto& kv : detachments) {
		UpdateBoost(kv.second, kv.first);
	}
	const std::vector<float> shares = GetShareBoosts();
	for (size_t k = 0; k < groups.size(); ++k) {
		const SGroup& g = groups[k];
		if (g.task->IsDead()) {
			continue;
		}
		if ((shares[k] > 1.f) && (g.task->GetOrder().shareBoost <= 1.f) && (g.task->GetLeader() != nullptr)) {
			circuit->DLOG("RAIDDEF share: the group led by %i (body %i, strength %.1f) fights with x%.2f",
					g.task->GetLeader()->GetId(), g.body, g.strength, shares[k]);
		}
		auto it = detachments.find(g.body);
		if (it != detachments.end()) {
			const SDetachment& d = it->second;
			const bool isThere = g.pos.SqDistance2D(d.goal) <= SQUARE(FIGHT_RADIUS);
			SOrder order;
			order.goal = d.goal;
			order.body = order.raidId = g.body;
			order.isFight = true;
			const float present = d.boostTotal + (isThere ? 0.f : g.strength);
			order.boost = std::max(1.f, present / std::max(g.strength, THREAT_MIN));
			order.shareBoost = shares[k];
			g.task->SetOrder(order);
			continue;
		}
		const int i = PostOf(g);
		if (i >= 0) {
			SOrder order = GetPicketOrder(i);
			order.shareBoost = shares[k];
			g.task->SetOrder(order);
			const CEnemyInfo* target = g.task->GetTarget();
			if ((target != nullptr) && IsRaidMember(order.raidId, target->GetId())) {
				NoteAttack(order.raidId, frame);  // its pickets are on it
			}
		}
	}
}

void CRaidDefence::UpdateBoost(SDetachment& d, int raidId)
{
	// The strength the plan counts at the detachment's goal: its groups and its site's pickets (not fleeing) within
	// FIGHT_RADIUS, the cover and strongpoints there; changed by more than BOOST_CHANGE
	const int site = FindSite(d.siteId);
	float total = GetCoverAt(d.goal) + GetAnchorsNear(d.goal, FIGHT_RADIUS);
	for (const SGroup& g : groups) {
		const bool isOurs = (g.body == raidId) || ((site >= 0) && (DefendedSite(g) == site) && !g.isFleeing);
		total += (isOurs && (g.pos.SqDistance2D(d.goal) <= SQUARE(FIGHT_RADIUS))) ? g.strength : 0.f;
	}
	if (std::fabs(total - d.boostTotal) > BOOST_CHANGE * d.boostTotal) {
		d.boostTotal = total;
	}
}

std::vector<float> CRaidDefence::GetShareBoosts() const
{
	// Each group's strength with its partners over its own. Partners: the groups (not fleeing) defending the same site
	// (its pickets, a converge on it) or ordered against the same raid (last second's orders: known before either
	// engages), each weighted by its distance from the leader (GetShareWeight), and the site's anchored riots and
	// called commander within FIGHT_RADIUS
	std::vector<int> defended;  // per group
	for (const SGroup& g : groups) {
		defended.push_back(DefendedSite(g));
	}
	std::vector<float> shares(groups.size(), 1.f);
	for (size_t i = 0; i < groups.size(); ++i) {
		const SGroup& g = groups[i];
		const int site = defended[i];
		const int raidId = g.task->GetOrder().raidId;
		float total = g.strength + ((site >= 0) ? GetAnchorsNear(g.pos, FIGHT_RADIUS, sites[site].id) : 0.f);
		for (size_t j = 0; j < groups.size(); ++j) {
			const SGroup& p = groups[j];
			const bool isSame = ((site >= 0) && (defended[j] == site))
					|| ((raidId >= 0) && (p.task->GetOrder().raidId == raidId));
			const bool isPartner = (j != i) && isSame && !p.isFleeing && !p.task->IsDead();
			total += isPartner ? p.strength * GetShareWeight(p.pos.SqDistance2D(g.pos)) : 0.f;
		}
		shares[i] = total / std::max(g.strength, THREAT_MIN);
	}
	return shares;
}

float CRaidDefence::GetShareWeight(float sqDist)
{
	const float dist = std::sqrt(sqDist);
	return std::min(std::max((SHARE_NONE_DIST - dist) / (SHARE_NONE_DIST - SHARE_FULL_DIST), 0.f), 1.f);
}

/*
 * Strongpoints
 */

void CRaidDefence::UpdateAnchors()
{
	// The solo hunters (quota.solo_hunt) anchor at sites, a new one at the best: riotless with a constructor out of
	// turret cover, then short (turrets, riots and the called commander don't hold the biggest raid reaching it), then
	// riotless and uncovered, then the fewest riots, then the soonest raided. Riots, and the called commander, count at
	// every site within riot_spread_dist. An anchored one moves only to a better tier, or as good, short and 2 riots
	// fewer, and never while a raid makes for its own site, or (riot_stay_sec) its own site is short without it and the
	// called commander and a raid reaches it within riot_stay_sec, no later than the better site; else it interposes
	// there (UpdateAnchor)
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	std::set<ICoreUnit::Id> hunters;
	if (!militaryMgr->IsSoloHuntOver()) {
		for (IFighterTask* t : militaryMgr->GetTasks(IFighterTask::FightType::DEFEND)) {
			const CDefendTask* task = static_cast<const CDefendTask*>(t);
			if (task->IsSolo() && !task->IsDead() && (task->GetLeader() != nullptr)
				&& !task->GetLeader()->GetCircuitDef()->IsAttrNoRaidDef())  // no_raid_defence: hunts, never anchored
			{
				hunters.insert(task->GetLeader()->GetId());
			}
		}
		// A solo hunter on loan to a cluster attack (quota.cluster; its own task waits dormant) keeps its anchor: the
		// cluster holds it to its spot (CClusterPlanner::IsAwayFromHome), and it comes back to it
		militaryMgr->GetClusterPlanner()->ForEachLoan(IFighterTask::FightType::DEFEND,
				[&hunters](CCircuitUnit* unit, const IFighterTask* prior) {
			if ((prior != nullptr) && static_cast<const CDefendTask*>(prior)->IsSolo()
				&& !unit->GetCircuitDef()->IsAttrNoRaidDef())
			{
				hunters.insert(unit->GetId());
			}
		});
	}
	std::erase_if(anchors, [this, &hunters](const auto& kv) {
		return (hunters.find(kv.first) == hunters.end()) || (FindSite(kv.second.siteId) < 0);
	});
	const size_t n = sites.size();
	std::vector<float> need(n);
	std::vector<int> count(n, 0);
	auto powerOf = [this](ICoreUnit::Id id) {
		CCircuitUnit* unit = circuit->GetTeamUnit(id);
		return (unit != nullptr) ? GetOurPower(unit) : 0.f;
	};
	auto spread = [this, n, &count](int j, int add) {
		for (size_t i = 0; i < n; ++i) {
			count[i] += (sites[i].pos.SqDistance2D(sites[j].pos) <= SQUARE(cfg.riotSpreadDist)) ? add : 0;
		}
	};
	// The riots anchored and guarding at each site (MeasureSites), so none parks beside a guard. With riot_bmax each
	// site is short against the bigger of its biggest raid and Bmax: one yardstick, so a raid's moves don't flip it
	for (size_t i = 0; i < n; ++i) {
		const float biggest = cfg.isRiotBmax ? std::max(sites[i].biggest, threatBmax) : sites[i].biggest;
		need[i] = biggest - sites[i].cover - sites[i].comm - sites[i].riots;
		spread(i, sites[i].riotCount);
	}
	const int called = FindSite(call.post.siteId);
	if ((cfg.riotSpreadDist > 0.f) && (call.commId >= 0) && (called >= 0)) {
		spread(called, 1);
	}
	auto isShort = [&need](int i) { return need[i] > 0.f; };
	auto tier = [&](int i) {
		const bool isEmpty = (count[i] == 0);
		return std::make_tuple(isEmpty && sites[i].isBareBuilder, isShort(i), isEmpty && (sites[i].cover <= 0.f));
	};
	for (ICoreUnit::Id id : hunters) {
		auto it = anchors.find(id);
		const int own = (it != anchors.end()) ? FindSite(it->second.siteId) : -1;
		if (own >= 0) {  // judged without it
			need[own] += powerOf(id);
			spread(own, -1);
		}
		const int best = FindBest(n, [](size_t) { return true; }, [this, &tier, &count](size_t i) {
			return std::make_tuple(tier(i), -count[i], -sites[i].earlyAny);
		});
		// One whose own site a raid makes for stays: it doesn't walk off the fight coming to it; nor one whose own
		// site, short without it and the called commander (a call counts the riots in), a raid reaches within
		// riot_stay_sec, no later than the best
		const bool isStay = (own >= 0) && (sites[own].isTarget || ((best >= 0) && (need[own] + sites[own].comm > 0.f)
				&& (sites[own].early < cfg.riotStaySec) && (sites[own].early <= sites[best].early)));
		const bool isMove = !isStay && (best >= 0) && ((own < 0) || (tier(own) < tier(best))
				|| (isShort(best) && (tier(own) == tier(best)) && (count[own] > count[best])));
		const int to = isMove ? best : own;
		if (to < 0) {
			continue;
		}
		if (isMove) {
			auto earlyOf = [this](int i) { return ((i >= 0) && (sites[i].early < NONE_SEC)) ? sites[i].early : -1.f; };
			circuit->DLOG("RAIDDEF anchor: %s %i to site #%i (from #%i) at (%.0f, %.0f); earliest raid there %.0f s, "
					"at its own %.0f s (-1: none)", circuit->GetTeamUnit(id)->GetCircuitDef()->GetDef()->GetName(), id,
					sites[to].id, (own >= 0) ? sites[own].id : -1, sites[to].pos.x, sites[to].pos.z, earlyOf(to),
					earlyOf(own));
			anchors[id] = SAnchor{sites[to].id};
		}
		need[to] -= powerOf(id);
		spread(to, 1);
	}
	ReleaseRiots(hunters);
	for (auto& kv : anchors) {
		CCircuitUnit* unit = circuit->GetTeamUnit(kv.first);
		if ((unit != nullptr) && UpdateAnchor(kv.second, unit->GetCircuitDef()->GetMaxRange())) {
			unit->ForceUpdate(circuit->GetLastFrame());  // it heads for the new spot at its task's next update
		}
	}
}

void CRaidDefence::ReleaseRiots(const std::set<ICoreUnit::Id>& hunters)
{
	// Calm: T under riot_release_raiders raiders for riot_release_sec, with no rush on our ground and not outnumbered
	// (T leaves rushes out). Then the riots past riot_keep join the army as attack-bound units, the unanchored and
	// those at the sites a raid reaches latest first; one with a target goes once its fight is over
	const int frame = circuit->GetLastFrame();
	const bool isCalm = ((threatT <= 0.f) || (threatT < cfg.riotCalmRaiders * oneRaider)) && !IsRushOn()
			&& !siege.isOutnumbered;
	calmFrame = GetSince(isCalm, calmFrame, frame);
	if ((cfg.riotCalmFrames <= 0) || (calmFrame < 0) || (frame - calmFrame < cfg.riotCalmFrames)
		|| ((int)hunters.size() <= cfg.riotKeep))
	{
		return;
	}
	auto soonest = [this](ICoreUnit::Id id) {
		auto it = anchors.find(id);
		const int i = (it != anchors.end()) ? FindSite(it->second.siteId) : -1;
		return (i >= 0) ? sites[i].earlyAny : FLOAT_MAX;
	};
	std::vector<ICoreUnit::Id> order(hunters.begin(), hunters.end());
	std::sort(order.begin(), order.end(), [&soonest](ICoreUnit::Id a, ICoreUnit::Id b) {
		return soonest(a) < soonest(b);
	});
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	for (size_t i = cfg.riotKeep; i < order.size(); ++i) {
		CCircuitUnit* unit = circuit->GetTeamUnit(order[i]);
		// In a cluster attack (quota.cluster): fighting too, on loan from its squad
		const bool isFighting = (unit != nullptr)
				&& ((IFighterTask::IsOnFightTask(unit, IFighterTask::FightType::DEFEND)
					&& (static_cast<IFighterTask*>(unit->GetTask())->GetTarget() != nullptr))
				|| IFighterTask::IsOnFightTask(unit, IFighterTask::FightType::CLUSTER));
		if (isFighting) {
			continue;
		}
		anchors.erase(order[i]);
		if (unit == nullptr) {
			continue;
		}
		circuit->DLOG("RAIDDEF riot release: %s %i, calm %i s (T %.1f, one raider %.1f), %i riots kept",
				unit->GetCircuitDef()->GetDef()->GetName(), order[i], (frame - calmFrame) / FRAMES_PER_SEC, threatT,
				oneRaider, cfg.riotKeep);
		militaryMgr->AssignTask(unit, militaryMgr->EnqueueAttackBound(unit));
	}
}

AIFloat3 CRaidDefence::GetPostSpot(const SSite& s) const
{
	// Outside the site toward the raid that reaches it soonest (in standby: the phantom, an approach): anchor_leash
	// past its outermost static or half the way left
	return utils::is_valid(s.earlyAnyPos) ? GetOuterSpot(s, s.earlyAnyPos, cfg.anchorLeash, 0.5f) : s.pos;
}

AIFloat3 CRaidDefence::GetOuterSpot(const SSite& s, const AIFloat3& front, float dist, float frac) const
{
	// External, not internal: every static of the site (mexes, constructors at their jobs) behind the spot as seen from
	// front, so a raid meets us before it meets them
	AIFloat3 dir = front - s.pos;
	dir.y = 0.f;
	const float len = dir.Length2D();
	if (len < 1.f) {
		return s.pos;
	}
	dir /= len;
	float outer = 0.f;
	for (const auto& st : s.statics) {
		outer = std::max(outer, (st.second.x - s.pos.x) * dir.x + (st.second.z - s.pos.z) * dir.z);
	}
	AIFloat3 spot = s.pos + dir * (outer + std::min(dist, frac * std::max(len - outer, 0.f)));
	CTerrainManager::CorrectPosition(spot);
	return spot;
}

bool CRaidDefence::UpdateAnchor(SAnchor& a, float range) const
{
	// Interposed, not chasing: half its range outside its site toward the site's earliest raid (a phantom in standby),
	// past its outermost static (at most half the way left), shifting as the raid moves; no raid: the site. Moved past
	// anchor_move_dist only; true when it moved
	const SSite& s = sites[FindSite(a.siteId)];
	const AIFloat3 spot = utils::is_valid(s.earlyAnyPos) ? GetOuterSpot(s, s.earlyAnyPos, 0.5f * range, 0.5f) : s.pos;
	if (utils::is_valid(a.spot) && (a.spot.SqDistance2D(spot) <= SQUARE(cfg.anchorMoveDist))) {
		return false;  // a site that moved a little (a constructor's next job) keeps it too
	}
	a.spot = spot;
	a.dash = utils::is_valid(s.earlyAnyPos) ? AIFloat3((s.pos + s.earlyAnyPos) * 0.5f) : spot;
	CTerrainManager::CorrectPosition(a.dash);
	return true;
}

const CRaidDefence::SAnchor* CRaidDefence::FindAnchor(const CCircuitUnit* hunter) const
{
	auto it = anchors.find(hunter->GetId());
	return (IsOn() && (it != anchors.end()) && utils::is_valid(it->second.spot)) ? &it->second : nullptr;
}

void CRaidDefence::UpdateCall(int frame)
{
	// The commander (not in a set piece): called to the site with a shortfall of at least one raider that a raid
	// reaches within horizon_sec, if it interposes there in time or else gets to the site before the raid; those it
	// interposes at first, then the factory's, then the biggest shortfall. Released once the shortfall without it is
	// under one raider, or no raid comes within TRACK_KEEP x horizon_sec, for CALL_RELEASE_FRAMES (it stays through a
	// raid's feints instead of walking back to its job; another site needing it takes it at once), and not called again
	// for posture_hold_sec after. Its spot there is an anchored riot's (UpdateAnchor, its own range), else the site
	// itself when it can't reach that (a spot over a cliff or water); a site it can reach neither of isn't called, and
	// the call is released at once
	CCircuitUnit* comm = GetCommander();
	const IUnitTask* task = (comm != nullptr) ? comm->GetTask() : nullptr;
	if ((comm == nullptr) || ((task != nullptr) && (task->GetType() == IUnitTask::Type::FIGHTER))) {
		if (call.commId >= 0) {
			circuit->DLOG("RAIDDEF call: commander released (set piece or gone)");
		}
		call = SCall();
		return;
	}
	const float minShort = std::max(oneRaider, THREAT_MIN);
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	auto canStand = [terrainMgr, comm](const AIFloat3& spot) {
		return terrainMgr->CanReachAt(comm, spot, comm->GetCircuitDef()->GetBuildDistance());
	};
	auto standSpot = [&canStand](const SSite& s, const AIFloat3& post) {  // invalid: neither in reach
		return canStand(post) ? post : canStand(s.pos) ? s.pos : AIFloat3(-RgtVector);
	};
	auto place = [&](const SSite& s) {  // its spot there
		UpdateAnchor(call.post, comm->GetCircuitDef()->GetMaxRange());
		call.post.spot = standSpot(s, call.post.spot);
	};
	// The site it would be called to now
	const int best = FindBest(sites.size(), [&](size_t i) {
		const SSite& s = sites[i];
		return (s.GetShortfall() >= minShort) && (s.early <= cfg.horizonSec)
				&& (IsInterposed(s, comm) || IsInTime(s, comm, s.early))
				&& utils::is_valid(standSpot(s, s.post));
	}, [this, comm](size_t i) {
		return std::make_tuple(IsInterposed(sites[i], comm), sites[i].factoryId >= 0, sites[i].GetShortfall());
	});
	const int called = FindSite(call.post.siteId);
	if ((call.commId == comm->GetId()) && (called >= 0)) {
		const SSite& s = sites[called];
		const bool isCovered = (s.GetShortfall() + s.comm < minShort) || (s.early > TRACK_KEEP * cfg.horizonSec);
		call.coveredFrame = GetSince(isCovered, call.coveredFrame, frame);
		place(s);
		// Covered while another site needs it: it goes there at once, not after CALL_RELEASE_FRAMES
		const bool isWanted = isCovered && (best >= 0) && (best != called);
		if (!IsHeld(call.coveredFrame, frame, CALL_RELEASE_FRAMES) && !isWanted && utils::is_valid(call.post.spot)) {
			return;
		}
		circuit->DLOG("RAIDDEF call: commander released from site #%i", s.id);
		call = SCall();
		call.releaseFrame = isWanted ? -1 : frame;
	} else if (call.commId >= 0) {
		call = SCall();  // its site is gone, or another commander: called afresh
	}
	if (((call.releaseFrame >= 0) && (frame - call.releaseFrame < cfg.holdFrames)) || (best < 0)) {
		return;
	}
	call = SCall();
	call.commId = comm->GetId();
	call.post.siteId = sites[best].id;
	place(sites[best]);
	circuit->DLOG("RAIDDEF call: commander to site #%i, shortfall %.1f, at (%.0f, %.0f)", call.post.siteId,
			sites[best].GetShortfall(), sites[best].pos.x, sites[best].pos.z);
}

CCircuitUnit* CRaidDefence::GetCommander() const
{
	// The builder manager's flee states hold every ground builder with the flee on, constructors too: the first
	// commander of them. nullptr: none
	const auto& comms = circuit->GetBuilderManager()->GetComms();
	auto it = std::find_if(comms.begin(), comms.end(), [](const auto& kv) {
		return kv.first->GetCircuitDef()->IsRoleComm();
	});
	return (it != comms.end()) ? it->first : nullptr;
}

bool CRaidDefence::IsCalled(const CCircuitUnit* comm) const
{
	return IsOn() && (comm->GetId() == call.commId);
}

AIFloat3 CRaidDefence::GetCallSpot(CCircuitUnit*& outFactory) const
{
	const int i = IsOn() ? FindSite(call.post.siteId) : -1;
	outFactory = ((i >= 0) && (sites[i].factoryId >= 0)) ? circuit->GetTeamUnit(sites[i].factoryId) : nullptr;
	return (i >= 0) ? call.post.spot : AIFloat3(-RgtVector);
}

void CRaidDefence::UpdateFortify()
{
	// Each factory with a shortfall of at least one raider (against fortify_share of the enemy force there) that a raid
	// reaches within horizon_sec gets a turret at its edge on the side with the least turret cover (GetFortifySide;
	// nearest the raid among equals), if the constructors that come can build it before the raid (each for the time it
	// has there: the free ones, the commander only called there), while fewer than fortify_max turrets stand within its
	// turret's range; once started it is finished. While a raid comes, the constructors that get there in time are
	// pulled to it
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	const float minShort = std::max(oneRaider, THREAT_MIN);
	for (const SSite& s : sites) {
		CCircuitUnit* factory = (s.factoryId >= 0) ? circuit->GetTeamUnit(s.factoryId) : nullptr;
		if ((factory == nullptr) || (s.early > cfg.horizonSec)) {
			continue;
		}
		IBuilderTask* job = builderMgr->FindSiegeDefence(factory);
		const bool isShort = (s.GetShortfall(cfg.fortifyShare) >= minShort);
		CCircuitDef* ddef = ((job == nullptr) && isShort) ? builderMgr->GetSiegeDefenceDef(s.pos) : nullptr;
		const AIFloat3& facPos = factory->GetPos(circuit->GetLastFrame());
		if ((ddef != nullptr) && (CountTurrets(facPos, ddef->GetMaxRange()) < cfg.fortifyMax)) {
			float work = 0.f;  // build power x the seconds each one that comes has there before the raid
			for (CCircuitUnit* worker : builderMgr->GetWorkers()) {
				const bool isComing = worker->GetCircuitDef()->CanBuild(ddef) && (worker->GetCircuitDef()->IsRoleComm()
						? (call.post.siteId == s.id) : CBuilderManager::IsPullable(worker->GetTask()));
				work += isComing ? worker->GetBuildSpeed() * std::max(s.early - GetArriveSec(s, worker), 0.f) : 0.f;
			}
			if (ddef->GetBuildTime() <= work) {
				const AIFloat3 side = GetFortifySide(facPos, s.earlyPos, ddef->GetMaxRange());
				job = builderMgr->MakeSiegeDefence(factory, ddef, side);
			}
		}
		if (job != nullptr) {
			builderMgr->PullSiegeBuilders(job, [this, &s](CCircuitUnit* worker) {
				return IsInTime(s, worker, s.early);
			});
		}
	}
}

AIFloat3 CRaidDefence::GetFortifySide(const AIFloat3& facPos, const AIFloat3& raidPos, float range) const
{
	auto side = [&](size_t k) {  // the 8 compass points, a turret's range out
		const float a = (float)k * (float)M_PI / 4;
		return AIFloat3(facPos.x + range * std::cos(a), facPos.y, facPos.z + range * std::sin(a));
	};
	auto isOnMap = [&](size_t k) {
		const AIFloat3 p = side(k);
		return (p.x >= 0.f) && (p.x <= AIFloat3::maxxpos) && (p.z >= 0.f) && (p.z <= AIFloat3::maxzpos);
	};
	const int k = FindBest(8, isOnMap, [&](size_t k) {
		const AIFloat3 p = side(k);
		return std::make_pair(-GetCoverAt(p), -p.SqDistance2D(raidPos));  // the least cover, then the nearest the raid
	});
	return (k >= 0) ? side(k) : raidPos;
}

/*
 * Reserve
 */

void CRaidDefence::UpdateReserve(int frame)
{
	// Recruit or release towards D
	shortFrame = GetSince(reserveR < RECRUIT_SHORT * needD, shortFrame, frame);
	if (IsHeld(shortFrame, frame, TIER2_FRAMES)) {
		Recruit(frame);
	}
	surplusFrame = GetSince(reserveR > needD / RELEASE_RATIO, surplusFrame, frame);
	if (IsHeld(surplusFrame, frame, RELEASE_FRAMES)) {
		Release(frame);
	}
}

void CRaidDefence::Recruit(int frame)
{
	// Tier 2: calm raid groups of the roles, and calm raider guards while a raid is on, nearest our base first, within
	// horizon_sec + the time R has been short of their travel to it (any distance while outnumbered). Release immunity
	// is off while a raid is on. A whole group while it is at most WHOLE_GROUP_MOD x the shortfall, else its units
	// nearest our base. UpdatePickets deals them out
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	const AIFloat3 home = circuit->GetSetupManager()->GetBasePos();
	const bool isRaid = IsRaidOn();
	const float maxSec = siege.isOutnumbered ? NONE_SEC : cfg.horizonSec + (float)(frame - shortFrame) / FRAMES_PER_SEC;
	auto isFree = [this, militaryMgr, frame, isRaid](CCircuitUnit* u) {
		return IsRole(u->GetCircuitDef()) && !militaryMgr->IsScouting(u)
				&& (isRaid || !IsReleased(u, frame));
	};
	struct SCand {
		IFighterTask* group;
		float sec;
	};
	std::vector<SCand> cands;
	for (IFighterTask* t : militaryMgr->GetTasks(IFighterTask::FightType::GUARD)) {
		CCircuitUnit* unit = isRaid ? GetFreeGuard(t, frame) : nullptr;
		if (unit == nullptr) {
			continue;
		}
		const float sec = GetSecTo(unit->GetPos(frame), unit->GetCircuitDef()->GetSpeed(), home);
		if (sec <= maxSec) {
			cands.push_back({t, sec});
		}
	}
	for (IFighterTask* t : militaryMgr->GetTasks(IFighterTask::FightType::RAID)) {
		CRaidTask* group = static_cast<CRaidTask*>(t);
		CCircuitUnit* leader = group->GetLeader();
		if (group->IsDead() || (leader == nullptr) || !IsCalm(group, frame)
			|| (militaryMgr->GetRaidRallyHost() == group) || militaryMgr->IsRaidRallyJoiner(group))
		{
			continue;
		}
		const std::set<CCircuitUnit*>& units = group->GetAssignees();
		const float sec = GetSecTo(leader->GetPos(frame), group->GetLowestSpeed(), home);
		if (std::all_of(units.begin(), units.end(), isFree) && (sec <= maxSec)) {
			cands.push_back({group, sec});
		}
	}
	std::sort(cands.begin(), cands.end(), [](const SCand& a, const SCand& b) { return a.sec < b.sec; });
	SOrder order;
	order.goal = home;
	for (const SCand& c : cands) {
		const float shortfall = needD - reserveR;
		if (shortfall <= 0.f) {
			break;
		}
		float strength;
		const std::vector<CCircuitUnit*> units = TakeFrom(c.group, home, shortfall, WHOLE_GROUP_MOD, strength);
		const size_t total = c.group->GetAssignees().size();
		MoveUnits(units, order);
		reserveR += strength;
		circuit->DLOG("RAIDDEF recruit: %i of %i units (%.1f) %.0f s away, R %.1f / D %.1f", (int)units.size(),
				(int)total, strength, c.sec, reserveR, needD);
	}
}

IFighterTask* CRaidDefence::MakeTask(CCircuitUnit* unit, bool isRaidNear)
{
	// Tier 1: a new raider of the roles joins the reserve while it is short; beside a raid, even a full one (Release
	// hands it back once the raid is over). UpdatePickets deals it out
	const CCircuitDef* cdef = unit->GetCircuitDef();
	if (!IsOn() || !IsRole(cdef) || !IFighterTask::IsArmedUnit(cdef)
		|| (!isRaidNear && (reserveR >= RECRUIT_SHORT * needD)))
	{
		return nullptr;
	}
	SOrder order;
	order.goal = circuit->GetSetupManager()->GetBasePos();
	CRaidDefendTask* group = NewGroup(order);
	// Counted until the next second as a one-unit group's GetSafeThreat
	reserveR += GetOurPower(unit) * group->GetPowerMod() * group->GetCountPowerMod(1);
	circuit->DLOG("RAIDDEF recruit: a new %s, R %.1f / D %.1f", cdef->GetDef()->GetName(), reserveR, needD);
	return group;
}

void CRaidDefence::Release(int frame)
{
	// Calm groups (pickets, new recruits) back to raiding while R stays at D or above: the weakest first
	std::vector<const SGroup*> cands;
	for (const SGroup& g : groups) {
		if (((g.body == 0) || IsPicketBody(g.body)) && !g.task->IsDead() && IsCalm(g.task, frame)) {
			cands.push_back(&g);
		}
	}
	std::sort(cands.begin(), cands.end(), [](const SGroup* a, const SGroup* b) { return a->strength < b->strength; });
	for (const SGroup* g : cands) {
		if ((needD > 0.f) && (reserveR - g->strength < needD)) {
			continue;
		}
		reserveR -= g->strength;
		ReleaseGroup(g->task, frame);
	}
}

void CRaidDefence::ReleaseAll(int frame)
{
	const std::set<IFighterTask*>& tasks =
			circuit->GetMilitaryManager()->GetTasks(IFighterTask::FightType::RAID_DEFEND);
	const std::vector<IFighterTask*> list(tasks.begin(), tasks.end());  // a group ends as its last unit leaves
	for (IFighterTask* t : list) {
		ReleaseGroup(static_cast<CRaidDefendTask*>(t), frame);
	}
	reserveR = 0.f;
}

void CRaidDefence::ReleaseGroup(CRaidDefendTask* group, int frame)
{
	// A new raid group of its units (fewer than their type's "squad": gathering for one). Not recruited again for
	// RELEASE_IMMUNE_FRAMES while no raid is on
	const std::vector<CCircuitUnit*> units(group->GetAssignees().begin(), group->GetAssignees().end());
	if (group->IsDead() || units.empty()) {
		return;
	}
	circuit->DLOG("RAIDDEF release: a group of %i (%.1f), R %.1f / D %.1f", (int)units.size(), group->GetSafeThreat(),
			reserveR, needD);
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	const bool isSquad = units.size() >= units.front()->GetCircuitDef()->GetSquadSize();
	IFighterTask* raid = isSquad ? militaryMgr->EnqueueTask(IFighterTask::FightType::RAID)
			: militaryMgr->EnqueueDefend(IFighterTask::FightType::RAID, militaryMgr->GetRaidMinPower());
	for (CCircuitUnit* unit : units) {
		releasedFrames[unit->GetId()] = frame;
		militaryMgr->AssignTask(unit, raid);
	}
}

CRaidDefendTask* CRaidDefence::NewGroup(const SOrder& order)
{
	CRaidDefendTask* group = static_cast<CRaidDefendTask*>(
			circuit->GetMilitaryManager()->EnqueueTask(IFighterTask::FightType::RAID_DEFEND));
	group->SetOrder(order);
	return group;
}

void CRaidDefence::MoveUnits(const std::vector<CCircuitUnit*>& units, const SOrder& order,
		const std::vector<CCircuitUnit*>& moving)
{
	// A post's picket joins a calm group of that post's whose leader is within SHARE_FULL_DIST of it (one that moves
	// like it); the rest go into a new group
	const int frame = circuit->GetLastFrame();
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	auto findHost = [&](CCircuitUnit* unit) -> CRaidDefendTask* {
		for (const SGroup& g : groups) {  // this second's groups, read as they stand now (earlier moves changed them)
			CCircuitUnit* leader = g.task->IsDead() ? nullptr : g.task->GetLeader();
			if (IsPicketBody(order.body) && (leader != nullptr) && (g.task->GetOrder().body == order.body)
				&& (std::find(moving.begin(), moving.end(), leader) == moving.end())
				&& IsCalm(g.task, frame)
				&& (leader->GetPos(frame).SqDistance2D(unit->GetPos(frame)) <= SQUARE(SHARE_FULL_DIST))
				&& g.task->IsMoveCompatible(unit, militaryMgr->GetAttackMerge().speedRatio))
			{
				return g.task;
			}
		}
		return nullptr;
	};
	CRaidDefendTask* group = nullptr;
	for (CCircuitUnit* unit : units) {
		CRaidDefendTask* host = findHost(unit);
		if (host == nullptr) {
			group = (group != nullptr) ? group : NewGroup(order);
			host = group;
		}
		militaryMgr->AssignTask(unit, host);  // the last unit leaving ends its old group
	}
}

CCircuitUnit* CRaidDefence::GetFreeGuard(IFighterTask* task, int frame) const
{
	// A guard's unit that tier 2 and converge may take: not busy with an enemy (interposing), of the roles, not
	// scouting, and its vip clear of raids; nullptr: none
	CFGuardTask* guard = static_cast<CFGuardTask*>(task);
	if (guard->GetAssignees().empty() || guard->IsInterposing()) {
		return nullptr;
	}
	CCircuitUnit* unit = *guard->GetAssignees().begin();
	CAllyUnit* vip = circuit->GetFriendlyUnit(guard->GetVipId());
	const bool isFree = IsRole(unit->GetCircuitDef()) && !circuit->GetMilitaryManager()->IsScouting(unit)
			&& ((vip == nullptr) || !IsRaidNear(vip->GetPos(frame)));
	return isFree ? unit : nullptr;
}

float CRaidDefence::GetGuardStrength(CCircuitUnit* unit) const
{
	return (oneOurs > 0.f) ? oneOurs : GetOurPower(unit);
}

std::vector<CCircuitUnit*> CRaidDefence::TakeFrom(IFighterTask* task, const AIFloat3& pos, float need, float wholeMod,
		float& outStrength) const
{
	// A guard's units (GetGuardStrength), else a squad's (TakeUnits)
	if (task->GetFightType() != IFighterTask::FightType::GUARD) {
		return TakeUnits(static_cast<ISquadTask*>(task), pos, need, wholeMod, outStrength);
	}
	std::vector<CCircuitUnit*> units(task->GetAssignees().begin(), task->GetAssignees().end());
	outStrength = GetGuardStrength(units.front());
	return units;
}

std::vector<CCircuitUnit*> CRaidDefence::TakeUnits(ISquadTask* group, const AIFloat3& pos, float need, float wholeMod,
		float& outStrength) const
{
	// The whole group while it is at most wholeMod x need; else its units nearest pos while their strength (a unit's
	// power x sqrt(health share), in the group's measure) is under need
	const int frame = circuit->GetLastFrame();
	std::vector<CCircuitUnit*> units(group->GetAssignees().begin(), group->GetAssignees().end());
	outStrength = GetDefencePower(group);
	if (outStrength <= wholeMod * need) {
		return units;
	}
	std::sort(units.begin(), units.end(), [frame, &pos](CCircuitUnit* a, CCircuitUnit* b) {
		return a->GetPos(frame).SqDistance2D(pos) < b->GetPos(frame).SqDistance2D(pos);
	});
	const float mod = outStrength / std::max(group->GetRallyStrength(), THREAT_MIN);
	outStrength = 0.f;
	size_t count = 0;
	while ((count < units.size()) && (outStrength < need)) {
		outStrength += GetOurPower(units[count++]) * mod;
	}
	units.resize(count);
	return units;
}

bool CRaidDefence::IsReleased(const CCircuitUnit* unit, int frame) const
{
	auto it = releasedFrames.find(unit->GetId());
	return (it != releasedFrames.end()) && (frame - it->second < RELEASE_IMMUNE_FRAMES);
}

bool CRaidDefence::IsCalm(const ISquadTask* group, int frame)
{
	return (group->GetTarget() == nullptr) && !group->IsFleeing(frame) && !group->IsCommitted();
}

/*
 * Queries
 */

bool CRaidDefence::IsRaidNear(const AIFloat3& pos) const
{
	if (!IsOn()) {
		return false;
	}
	const float zone = circuit->GetMilitaryManager()->GetProtect()->GetZone();
	return std::any_of(raids.begin(), raids.end(), [&pos, zone](const SRaid& r) {
		return r.isTracked && !r.isRush && (r.pos.SqDistance2D(pos) <= SQUARE(zone));
	});
}

bool CRaidDefence::IsNearSite(const AIFloat3& pos) const
{
	if (!IsOn()) {
		return false;
	}
	const float sqZone = SQUARE(circuit->GetMilitaryManager()->GetProtect()->GetZone());
	return std::any_of(sites.begin(), sites.end(), [&pos, sqZone](const SSite& s) {
		return s.pos.SqDistance2D(pos) <= sqZone;
	});
}

bool CRaidDefence::IsRushOn() const
{
	return IsOn() && std::any_of(raids.begin(), raids.end(), [this](const SRaid& r) {
		return r.isRush && (r.unseenSec <= 0.f) && IsOurGround(r.pos);
	});
}

bool CRaidDefence::IsRaidMember(int raidId, ICoreUnit::Id enemyId) const
{
	const SRaid* r = FindRaid(raidId);
	return (r != nullptr) && std::binary_search(r->members.begin(), r->members.end(), enemyId);
}

bool CRaidDefence::IsTrackedMember(ICoreUnit::Id enemyId) const
{
	return IsOn() && std::any_of(raids.begin(), raids.end(), [enemyId](const SRaid& r) {
		return r.isTracked && !r.isRush && std::binary_search(r.members.begin(), r.members.end(), enemyId);
	});
}

void CRaidDefence::FillFleeSpots(F3Vec& out) const
{
	if (!IsOn()) {
		return;
	}
	for (const SSite& s : sites) {
		if (s.IsSack()) {
			out.push_back(s.pos);
		}
	}
}

/*
 * Events
 */

bool CRaidDefence::IsAsset(const CCircuitDef* cdef)
{
	// Mexes, constructors and factories; not the commander, a strongpoint of its own that may fight far from our sites
	return cdef->IsMex() || (cdef->IsBuilder() && !cdef->IsRoleComm());
}

void CRaidDefence::OnUnitDamaged(CCircuitUnit* unit, CEnemyInfo* attacker)
{
	if (IsOn() && (attacker != nullptr) && IsAsset(unit->GetCircuitDef())) {
		if (circuit->IsDebugLog()) {
			LogLate(unit, attacker);
		}
		attackers[attacker->GetId()] = circuit->GetLastFrame();
	}
}

bool CRaidDefence::IsRecentAttacker(ICoreUnit::Id id, int frame) const
{
	auto it = attackers.find(id);
	return (it != attackers.end()) && (frame - it->second <= ATTACKER_FRAMES);
}

void CRaidDefence::OnUnitDestroyed(CCircuitUnit* unit, CEnemyInfo* attacker)
{
	// Metal of our assets lost to the counted enemy roles; each asset lost, to anything, logged
	const CCircuitDef* cdef = unit->GetCircuitDef();
	if (!IsOn() || !IsAsset(cdef)) {
		return;
	}
	const CCircuitDef* edef = (attacker != nullptr) ? attacker->GetCircuitDef() : nullptr;
	if ((edef != nullptr) && edef->IsEnemyRoleAny(cfg.enemyRoleMask)) {
		lostMetal += cdef->GetCostM();
	}
	if ((attacker != nullptr) || !unit->GetUnit()->IsBeingBuilt()) {  // not a frame cancelled, reclaimed or decayed
		LogLoss(unit, attacker);
	}
}

void CRaidDefence::OnEnemyKilled(const CEnemyInfo* enemy, int attackerId)
{
	// Enemy raiders killed on our ground by anything, and by defence groups anywhere; what raid groups kill off our
	// ground
	if (!IsOn()) {
		return;
	}
	const CCircuitDef* edef = enemy->GetCircuitDef();
	const bool isRaider = (edef != nullptr) && edef->IsEnemyRoleAny(cfg.enemyRoleMask);
	const bool isOurGround = IsOurGround(enemy->GetPos());
	groundKills += (isRaider && isOurGround) ? enemy->GetCost() : 0.f;
	CCircuitUnit* unit = (attackerId >= 0) ? circuit->GetTeamUnit(attackerId) : nullptr;
	if (unit == nullptr) {
		return;
	}
	if (IFighterTask::IsOnFightTask(unit, IFighterTask::FightType::RAID_DEFEND) && isRaider) {
		defendKills += enemy->GetCost();
	} else if (IFighterTask::IsOnFightTask(unit, IFighterTask::FightType::RAID) && !isOurGround) {
		raidKills += enemy->GetCost();
	}
}

/*
 * Logs
 */

void CRaidDefence::LogLoss(CCircuitUnit* unit, const CEnemyInfo* attacker) const
{
	// A mex, constructor or factory lost: the killer's raid, when it was first tracked, its time then to the site it
	// reached soonest against our nearest group's (warning, positions), how long till we attacked it (decision), and
	// our nearest group now (aim)
	if (!circuit->IsDebugLog()) {
		return;
	}
	const int frame = circuit->GetLastFrame();
	const AIFloat3& pos = unit->GetPos(frame);
	const SRaid* r = (attacker != nullptr) ? FindRaidOf(attacker->GetId()) : nullptr;
	char raid[160];
	snprintf(raid, sizeof(raid), "%s", (attacker != nullptr) ? "no tracked raid" : "no known attacker");
	if ((r != nullptr) && (r->hist.trackFrame >= 0)) {
		const SRaid::SHistory& h = r->hist;
		char attack[32] = "never";
		if (h.attackFrame >= 0) {
			snprintf(attack, sizeof(attack), "%.0f s after", float(h.attackFrame - h.trackFrame) / FRAMES_PER_SEC);
		}
		char ours[16] = "no group";
		if (h.ourSec < NONE_SEC) {
			snprintf(ours, sizeof(ours), "%.0f s", h.ourSec);
		}
		snprintf(raid, sizeof(raid), "raid #%i, tracked %.0f s before, %.0f s from site #%i then (us %s), attacked %s",
				r->id, float(frame - h.trackFrame) / FRAMES_PER_SEC, h.raidSec, h.siteId, ours, attack);
	}
	std::string converge;  // why converge sent it no pickets, at the last update
	if (r != nullptr) {
		auto it = convergeWhy.find(r->id);
		converge = "; converge: " + ((it != convergeWhy.end()) ? it->second : std::string("sent"));
	}
	float nearest = -1.f;  // none
	for (const SGroup& g : groups) {
		const float dist = g.pos.distance2D(pos);
		nearest = ((nearest < 0.f) || (dist < nearest)) ? dist : nearest;
	}
	// Our other strength: the commander, the anchored riots and the turret cover there
	auto distOf = [frame, &pos](CCircuitUnit* u) { return (u != nullptr) ? u->GetPos(frame).distance2D(pos) : -1.f; };
	CCircuitUnit* comm = GetCommander();
	float riot = -1.f;  // none
	for (const auto& kv : anchors) {
		const float dist = distOf(circuit->GetTeamUnit(kv.first));
		riot = ((dist >= 0.f) && ((riot < 0.f) || (dist < riot))) ? dist : riot;
	}
	const CCircuitDef* edef = (attacker != nullptr) ? attacker->GetCircuitDef() : nullptr;
	circuit->DLOG("RAIDDEF loss: %s at (%.0f, %.0f) to %s; nearest group %.0f elmos off; killer %s; raid force %.1f; "
			"commander %.0f elmos off%s, nearest riot %.0f elmos off (%i anchored), turret cover %.1f%s",
			unit->GetCircuitDef()->GetDef()->GetName(), pos.x, pos.z, raid, nearest,
			(edef != nullptr) ? edef->GetDef()->GetName() : "unknown", (r != nullptr) ? r->force : -1.f,
			distOf(comm), ((comm != nullptr) && IsCalled(comm)) ? " (called)" : "", riot, (int)anchors.size(),
			GetCoverAt(pos), converge.c_str());
}

void CRaidDefence::LogLate(CCircuitUnit* unit, const CEnemyInfo* attacker) const
{
	// A raid's first hit on our assets (no member of it hit one within ATTACKER_FRAMES): our nearest defence group's
	// travel time to that site
	const SRaid* r = FindRaidOf(attacker->GetId());
	const AIFloat3& pos = unit->GetPos(circuit->GetLastFrame());
	const int i = FindNearestSite(sites, pos, [](const SSite&) { return true; });
	if ((r == nullptr) || IsHitting(*r) || (i < 0)) {
		return;
	}
	const SSite& s = sites[i];
	const float groupSec = GetGroupSec(s);
	circuit->DLOG("RAIDDEF late: raid #%i (force %.1f) first hits site #%i at (%.0f, %.0f); nearest group %.1f s off",
			r->id, r->force, s.id, pos.x, pos.z, (groupSec < NONE_SEC) ? groupSec : -1.f);
}

void CRaidDefence::LogState(int frame)
{
	// Every STATE_LOG_FRAMES while there is something to show
	if (!circuit->IsDebugLog() || (frame - stateLogFrame < STATE_LOG_FRAMES)
		|| ((needD <= 0.f) && (reserveR <= 0.f) && raids.empty()))
	{
		return;
	}
	stateLogFrame = frame;
	auto append = [](std::string& list, const char* entry) {
		list += list.empty() ? "" : ", ";
		list += entry;
	};
	char entry[160];
	std::string siteList;
	for (const SSite& s : sites) {
		snprintf(entry, sizeof(entry),
				"#%i%s %.0fm cover %.1f anchors %.1f comm %.1f pickets %.1f vs %.1f (big %.1f)%s%s",
				s.id, (s.factoryId >= 0) ? " factory" : "", s.value, s.cover, s.anchors, s.comm, s.pickets, s.force,
				s.biggest, s.isPoor ? " poor" : "", s.isWatch ? " watch" : "");
		append(siteList, entry);
	}
	std::string raidList;
	for (const SRaid& r : raids) {
		const float soonest = r.siteSec.empty() ? NONE_SEC : *std::min_element(r.siteSec.begin(), r.siteSec.end());
		snprintf(entry, sizeof(entry), "#%i %.1f (force %.1f) x%i at (%.0f, %.0f) tE %.0f s%s%s%s%s", r.id, r.threat,
				r.force, (int)r.members.size(), r.pos.x, r.pos.z, (soonest < NONE_SEC) ? soonest : -1.f,
				r.isTracked ? "" : " untracked", r.isRush ? " rush" : "", (r.unseenSec > 0.f) ? " lost" : "",
				IsHitting(r) ? " hitting" : "");
		append(raidList, entry);
	}
	std::string detList;
	for (const auto& kv : detachments) {
		snprintf(entry, sizeof(entry), "#%i %.1f", kv.first, kv.second.strength);
		append(detList, entry);
	}
	circuit->DLOG("RAIDDEF state: T %.1f, Bmax %.1f, D %.1f (pickets %.1f of %u raiders, riots -%.1f), R %.1f%s; "
			"detachments: %s; anchors %i, commander %s; %i phantoms; sites: %s; raids: %s", threatT, threatBmax, needD,
			floorD, raiderCount, riotsD, reserveR, isStandby ? " (standby)" : "",
			detList.empty() ? "none" : detList.c_str(), (int)anchors.size(),
			(call.post.siteId >= 0) ? ("at site #" + utils::int_to_string(call.post.siteId)).c_str() : "free",
			(int)phantoms.size(), siteList.empty() ? "none" : siteList.c_str(),
			raidList.empty() ? "none" : raidList.c_str());
}

void CRaidDefence::Log()
{
	if (!IsEnabled() || ((lostMetal <= 0.f) && (defendKills <= 0.f) && (raidKills <= 0.f) && (groundKills <= 0.f)
		&& (shareSamples == 0) && (convergeStarts == 0)))
	{
		return;
	}
	circuit->DLOG("RAIDDEF minute: lost to raiders %.0f m, raiders killed by defenders %.0f m, killed by raid groups "
			"off our ground %.0f m, raiders defending %.0f%%%s, raiders killed on our ground by anything %.0f m, "
			"converges %i (posts left bare %i)",
			lostMetal, defendKills, raidKills, (shareSamples > 0) ? shareSum / shareSamples * 100.f : 0.f,
			isOver ? " (over)" : "", groundKills, convergeStarts, convergeBare);
	lostMetal = defendKills = raidKills = groundKills = shareSum = 0.f;
	shareSamples = convergeStarts = convergeBare = 0;
}

} // namespace circuit
