/*
 * RaidDefence.cpp
 *
 *  Created on: Nov 27, 2026
 *      Author: Claude
 */

#include "module/RaidDefence.h"
#include "module/AttackBalance.h"
#include "module/BuilderManager.h"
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
#include <tuple>
#include <utility>

namespace circuit {

using namespace springai;

static constexpr float NONE_SEC = std::numeric_limits<float>::max();  // no raid gets there
static const char* POSTURE_NAMES[] = {"screen", "withdraw", "attack"};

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
		, isDispersed(false)
		, concentrateFrame(-1)
		, pairGain(0.f)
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
{
}

CRaidDefence::~CRaidDefence()
{
}

bool CRaidDefence::IsRole(const CCircuitDef* cdef) const
{
	const CCircuitDef::RoleT mainRole = cdef->GetMainRole();
	const CCircuitDef::RoleM mask = CCircuitDef::GetMask(mainRole) | CCircuitDef::GetMask(circuit->GetBindedRole(mainRole));
	return !cdef->IsAbleToFly() && !IsScout(cdef) && !cdef->IsAttrSoloHunt() && ((cfg.roleMask & mask) != 0);  // solo_hunt: a riot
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
	circuit->GetChokeMap()->Request();  // the approaches and our held ground: builds the choke map if nothing else asked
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
	CollectGroups(frame);
	if (circuit->IsDebugLog()) {
		NoteTracked(frame);
	}
	MeasureSites();
	UpdateNeed();

	// Command
	UpdateMode(frame);
	if (isDispersed) {
		if (cfg.isConverge) {
			UpdateConverge(frame);
		}
		UpdatePickets();
	} else {
		UpdateMainBody(frame);
		UpdateDetachments(frame);
	}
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
	// One-off, as quota.solo_hunt's switch: once the ally team's finished mexes reach mex_share of the map's spots
	CMetalManager* metalMgr = circuit->GetMetalManager();
	metalMgr->MarkAllyMexes();
	const int spotCount = metalMgr->GetSpots().size();
	const float share = (spotCount > 0) ? (float)metalMgr->GetMexCount() / spotCount : 1.f;
	if (share < cfg.mexShare) {
		return;
	}
	isOver = true;
	circuit->DLOG("RAIDDEF over at %i s: ally mexes %i / %i = %.2f, mex_share %.2f", frame / FRAMES_PER_SEC,
			metalMgr->GetMexCount(), spotCount, share, cfg.mexShare);
	ReleaseAll(frame);
	raids.clear();
	phantoms.clear();
	sites.clear();
	detachments.clear();
	anchors.clear();
	call = SCall();
	siege = SSiege();
	threatT = needD = floorD = riotsD = 0.f;
}

void CRaidDefence::ScanRaiders()
{
	// Our raiders of the roles: how many, how many defend (the minute line), and one of their most common movement type,
	// which the site maps are made for (none yet: the commander)
	std::map<int, std::pair<int, CCircuitUnit*>> byMobile;  // mobile id -> count, its first unit
	raiderCount = defendingCount = 0;
	raiderPower = 0.f;
	for (CCircuitUnit* unit : circuit->GetMilitaryManager()->GetArmy()) {
		const CCircuitDef* cdef = unit->GetCircuitDef();
		if (!IsRole(cdef)) {
			continue;
		}
		++raiderCount;
		raiderPower += GetOurPower(unit);
		defendingCount += IFighterTask::IsOnFightTask(unit, IFighterTask::FightType::RAID_DEFEND) ? 1 : 0;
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
	// commander aside: a strongpoint of its own; each at its job, else where it stands) join the nearest site within
	// SITE_JOIN_DIST (else their own); then the two nearest sites merge till max_sites are left. A site keeps the id,
	// map, poor mark and watch of an old one within SITE_KEEP_DIST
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
			joins.push_back({unit, pos, valueOf(cdef, pos)});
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
		const AIFloat3 pos = isAt ? job->GetPosition() : unit->GetPos(frame);
		const CCircuitDef* jobDef = isAt ? job->GetBuildDef() : nullptr;
		joins.push_back({unit, pos, cdef->GetCostM() + ((jobDef != nullptr) ? valueOf(jobDef, pos) : 0.f)});
	}
	for (const SJoin& j : joins) {
		const int i = FindNearestSite(next, j.pos, [&j](const SSite& s) {
			return s.pos.SqDistance2D(j.pos) < SQUARE(SITE_JOIN_DIST);
		});
		addStatic((i >= 0) ? next[i] : addSite(j.pos), j.unit, j.pos, j.value);
	}
	// The two nearest (not two factories) merge, into the factory's or the more valuable one, while there are more than
	// max_sites or they are within site_merge_dist: the sites stay spread over our ground, and an outlying expansion
	// keeps a site of its own (riots anchor at sites)
	while (true) {
		size_t a = 0, b = 0;
		float minSqDist = std::numeric_limits<float>::max();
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
					cfg.blipDef->GetDef()->GetName(), e->GetVel().Length2D() * FRAMES_PER_SEC, e->GetPos().x, e->GetPos().z);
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
	// Known enemies of the counted roles, commanders and mobile riots (a rush): mobile, not flying, armed against land or
	// water, finished and not hidden, seen within horizon_sec (a raid lost longer is forgotten: it would close on every
	// site); out of sight they fade to half weight every FADE_FRAMES
	out.clear();
	const int lostFrames = int(cfg.horizonSec * FRAMES_PER_SEC);
	CThreatMap* threatMap = circuit->GetThreatMap();
	for (const auto& kv : circuit->GetMapManager()->GetHostileUnits()) {
		const CEnemyUnit* e = kv.second;
		const CCircuitDef* edef = GetGuessDef(e);  // a fast unknown blip as blip_as
		if ((edef == nullptr) || !edef->IsMobile() || edef->IsAbleToFly() || !(edef->HasAntiLand() || edef->HasAntiWater())
			|| e->IsHidden() || e->IsBeingBuilt() || (GetGuessThreat(e) <= 0.f)
			|| !e->IsRecentlySeen(frame, lostFrames))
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
	// tE: the site's map at its spot and speed, less the time it has been out of sight (a lost raid closes on every site).
	// Tracked: a site within horizon_sec; once tracked, within TRACK_KEEP x that (no flicker at the edge); or hitting our
	// assets (a merged site's far mex is far from its site's spot)
	r.siteSec.resize(sites.size());
	float soonest = NONE_SEC;
	for (size_t i = 0; i < sites.size(); ++i) {
		r.siteSec[i] = std::max(GetSec(sites[i], r.pos, r.speed) - r.unseenSec, 0.f);
		soonest = std::min(soonest, r.siteSec[i]);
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
	// wherever last seen, per player of the ally team. A siege needs at least siege_min x the strongest one seen so far,
	// whatever the share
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
				enemy, circuit->GetAllyTeam()->GetAliveSize(), cfg.siegeMin * oneSiege, next.mobile, next.isOutnumbered);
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
	if (!IsOn()) {
		return 0.f;
	}
	CThreatMap* threatMap = circuit->GetThreatMap();
	float threat = 0.f;
	for (ICoreUnit::Id id : freeEnemies) {
		CEnemyInfo* e = circuit->GetEnemyInfo(id);
		threat += (e != nullptr) ? threatMap->GetEnemyThreatAt(unit, e, pos) : 0.f;
	}
	return threat;
}

void CRaidDefence::CollectGroups(int frame)
{
	// The defence groups this second: those committed by quota.protect are protect's (counted in R, no orders). Then
	// each body's core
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
			groups.push_back({task, task->GetLeaderPos(frame), strength, task->GetOrder().body, task->IsFleeing(frame),
					false});
		}
	}
	FindCore(main, 0);
	for (auto& kv : detachments) {
		FindCore(kv.second, kv.first);
	}
}

void CRaidDefence::FindCore(SBody& body, int bodyId)
{
	// The strongest cluster of the body's groups (not fleeing) within CORE_DIST of one of them: its strength, its slowest
	// pace, and that group's spot
	auto isIn = [bodyId](const SGroup& g) { return (g.body == bodyId) && !g.isFleeing; };
	const SGroup* seed = nullptr;
	float best = 0.f;
	for (const SGroup& g : groups) {
		float sum = 0.f;
		for (const SGroup& o : groups) {
			sum += (isIn(g) && isIn(o) && (o.pos.SqDistance2D(g.pos) <= SQUARE(CORE_DIST))) ? o.strength : 0.f;
		}
		if (sum > best) {
			best = sum;
			seed = &g;
		}
	}
	body.strength = best;
	body.pos = (seed != nullptr) ? seed->pos : AIFloat3(-RgtVector);
	body.pace = std::numeric_limits<float>::max();
	for (SGroup& g : groups) {
		if (g.body == bodyId) {
			g.isCore = (seed != nullptr) && isIn(g) && (g.pos.SqDistance2D(seed->pos) <= SQUARE(CORE_DIST));
			body.pace = g.isCore ? std::min(body.pace, g.task->GetLowestSpeed()) : body.pace;
		}
	}
	body.pace = (seed != nullptr) ? body.pace : repSpeed;
}

void CRaidDefence::MeasureSites()
{
	// Per site: its earliest raid (rushes too), and with the phantoms in standby; its post spot and that raid's time to
	// it; the cover at its weakest static, the enemy's force, and our strength there in time, interposed at the post
	// before the raid: the riots it holds, the called commander, the main body (at its fire sack while withdrawing, else
	// wherever it interposes). Poor: its cover, anchors and called commander beat the biggest tracked raid
	// that reaches it within horizon_sec (Bmax when none), kept down to POOR_KEEP of that. A bare builder: a constructor
	// of ours there out of turret cover (the riots' tiers). Its pickets watch while no raid in sight (or radar) reaches
	// it within horizon_sec (once back, till none within TRACK_KEEP x that): watch_dist out toward its soonest approach
	// (at most at it), to see a raid coming; else they are back at the post. A raid lost from sight under WATCH_LOST_SEC
	// still counts. The post's hop is off the earliest raid's time only when the post faces that raid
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
		s.cover = std::numeric_limits<float>::max();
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
		const bool isMain = utils::is_valid(main.pos) && IsInterposed(s, main.pos, main.pace)
				&& ((main.posture != Posture::WITHDRAW) || (main.siteId == s.id));
		s.main = isDispersed ? GetBodyAt(s, PicketBody(s.id)) : isMain ? main.strength : 0.f;
		const float strong = s.cover + s.anchors + s.comm;
		s.isPoor = (strong > 0.f) && (strong >= (s.isPoor ? POOR_KEEP : 1.f) * s.biggest);
	}
}

void CRaidDefence::UpdateNeed()
{
	// T: the tracked raids (not rushes) that reach an attractive site within TRACK_KEEP x horizon_sec. D: margin x T less
	// riot_cut x the plain power (no raid_thr_mod) of the anchored riots, wherever they stand; at most max_share of our
	// raid groups' strength (no cap while outnumbered), never below the standing pickets: min_share of all our raiders
	// of the roles, rounded up to whole units (one while we have any), each at a defending unit's mean strength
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
	const float cap = siege.isOutnumbered ? std::numeric_limits<float>::max() : cfg.maxShare * GetRaidStrength();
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

float CRaidDefence::GetForceAt(const AIFloat3& pos) const
{
	// The force balance's enemy force, aircraft aside: our raiders and turrets fight on the ground
	CAttackBalance::SForce force;
	circuit->GetMilitaryManager()->GetAttackBalance()->GetForceAt(pos, nullptr, false, force);
	return force.enemy - force.air;
}

float CRaidDefence::GetAnchorsNear(const AIFloat3& pos, float radius) const
{
	// The anchored hunters and the called commander standing within radius of pos
	const int frame = circuit->GetLastFrame();
	auto powerOf = [this, frame, &pos, radius](ICoreUnit::Id id) {
		CCircuitUnit* unit = circuit->GetTeamUnit(id);
		return ((unit != nullptr) && (unit->GetPos(frame).SqDistance2D(pos) <= SQUARE(radius)))
				? GetOurPower(unit) : 0.f;
	};
	float power = (call.commId >= 0) ? powerOf(call.commId) : 0.f;
	for (const auto& kv : anchors) {
		power += powerOf(kv.first);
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
	// GetSafeThreat in raid defence's measure: a raid group's (not the plan's yet) with each unit x GetUnitPowerMod, as a
	// defence group counts its own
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


/*
 * Dispersal
 */

std::vector<int> CRaidDefence::GetPosts() const
{
	std::vector<int> posts;
	for (size_t i = 0; i < sites.size(); ++i) {
		if (!sites[i].isPoor) {
			posts.push_back(i);
		}
	}
	if (posts.empty()) {
		for (size_t i = 0; i < sites.size(); ++i) {
			posts.push_back(i);
		}
	}
	return posts;
}

void CRaidDefence::UpdateMode(int frame)
{
	// A tracked raid needs the main body when, at the attractive site it reaches soonest, its pickets, with the site's
	// cover, anchors and commander, have COF under cof_fight against it. Its pickets: dispersed, those interposed in
	// time; else the whole units it would get if the defenders were dealt out as UpdatePickets does (a unit at a time,
	// the soonest raided post first, ties by index), no more than the main body has in time there. Dispersed till one
	// does, then one main body till none has for disperse_sec and it is screening with no detachment out. Into one body
	// at once; back to pickets the main body's posture and detachments start afresh
	const std::vector<int> posts = GetPosts();
	auto picketsAt = [this, &posts](int i) {
		if (isDispersed) {
			return sites[i].main;
		}
		const int rank = std::count_if(posts.begin(), posts.end(), [this, i](int k) {
			return std::make_pair(sites[k].earlyAny, k) < std::make_pair(sites[i].earlyAny, i);
		});
		const int n = defendingCount, p = std::max<int>(posts.size(), 1);
		return std::min((n / p + ((rank < n % p) ? 1 : 0)) * oneOurs, GetBodyAt(sites[i], 0));
	};
	for (const SRaid& r : raids) {
		const int i = cfg.isConverge ? -1 : FindSoonestHeld(r);  // converge: pickets always
		const float held = (i >= 0) ? picketsAt(i) + sites[i].cover + sites[i].anchors + sites[i].comm : 0.f;
		if (!r.isTracked || r.isRush || (i < 0) || (held >= cfg.cofFight * r.force)) {
			continue;  // a rush is the set piece's
		}
		if (isDispersed) {
			circuit->DLOG("RAIDDEF concentrate: raid #%i (force %.1f) beats site #%i's pickets (%.1f with its strongpoints)",
					r.id, r.force, sites[i].id, held);
		}
		concentrateFrame = frame;
		break;
	}
	// Not in the middle of a fight: the main body screening, no detachment out
	const bool wasDispersed = isDispersed;
	const bool isCalm = (main.posture == Posture::SCREEN) && detachments.empty();
	isDispersed = !posts.empty() && (cfg.isConverge || ((cfg.disperseFrames >= 0) && (wasDispersed || isCalm)
			&& ((concentrateFrame < 0) || (frame - concentrateFrame > cfg.disperseFrames))));
	if (isDispersed && !wasDispersed) {
		circuit->DLOG("RAIDDEF disperse: R %.1f over %i posts", reserveR, (int)posts.size());
		SetPosture(main, Posture::SCREEN, -1, main.goal, frame);
		detachments.clear();
	} else if (!isDispersed && wasDispersed) {
		// The pickets are the main body's from now, so it plans with them (OrderGroups gives them its order)
		for (SGroup& g : groups) {
			g.body = IsPicketBody(g.body) ? 0 : g.body;
		}
		FindCore(main, 0);
	}
}

int CRaidDefence::FindSoonestHeld(const SRaid& r) const
{
	// The attractive site the raid reaches soonest; -1: none
	return FindBest(sites.size(), [this](size_t i) { return !sites[i].isPoor; },
			[&r](size_t i) { return -r.siteSec[i]; });
}

void CRaidDefence::UpdateConverge(int frame)
{
	// A tracked raid (not a rush) that, at the attractive site it reaches soonest, beats that site's pickets in time
	// with its cover, anchors and commander (COF under cof_fight) gets the pickets of the other posts (not one a
	// tracked raid reaches soonest), those that get to the site before it first, till the site holds cof_attack; not
	// when all of them would leave it under cof_fight (the pickets keep their own escape). They head for the site's
	// post and fight the raid as a detachment; back to the posts (UpdatePickets) once it is gone, untracked, left to
	// the strongpoints or no longer beaten by all of them
	for (auto it = detachments.begin(); it != detachments.end();) {
		const int id = it->first;
		float total = 0.f;
		for (const SGroup& g : groups) {
			total += ((g.body == id) && !g.isFleeing) ? g.strength : 0.f;
		}
		const SRaid* r = FindRaid(id);
		if ((total > 0.f) && (r != nullptr) && IsTarget(*r, true) && IsBeaten(*r, total, true)) {
			++it;
			continue;
		}
		circuit->DLOG("RAIDDEF converge #%i ends: %.1f back to the posts", id, total);
		for (SGroup& g : groups) {
			g.body = (g.body == id) ? 0 : g.body;
		}
		it = detachments.erase(it);
	}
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
		if (!r.isTracked || r.isRush || (i < 0) || (detachments.find(r.id) != detachments.end()) || !IsTarget(r)) {
			note(r, i, !r.isTracked ? "untracked" : r.isRush ? "a rush" : (i < 0) ? "no post"
					: (detachments.find(r.id) != detachments.end()) ? "converging"
					: (r.unseenSec > 0.f) ? "out of sight" : "not a target (strongpoints hold it)");
			continue;
		}
		const SSite& s = sites[i];
		const float held = s.main + s.cover + s.anchors + s.comm;
		if (held >= cfg.cofFight * r.force) {
			note(r, i, utils::string_format("its post holds it (%.1f of force %.1f)", held, r.force));
			continue;
		}
		std::vector<std::pair<float, const SGroup*>> lenders;  // arrival, picket group
		float total = 0.f;
		float raided = 0.f;  // debug: pickets left out at raided posts ...
		float slow = 0.f;  // ... and too slow to beat the raid there
		for (const SGroup& g : groups) {
			const int k = IsPicketBody(g.body) ? FindSite(-g.body) : -1;
			if ((k < 0) || g.isFleeing || g.task->IsDead()) {
				continue;
			}
			if (isRaided[k]) {
				raided += (k != i) ? g.strength : 0.f;
				continue;
			}
			const float sec = GetArriveSec(s, g.pos, g.task->GetLowestSpeed());
			if (sec < r.siteSec[i]) {
				lenders.push_back({sec, &g});
				total += g.strength;
			} else {
				slow += g.strength;
			}
		}
		if (held + total < cfg.cofFight * r.force) {
			note(r, i, utils::string_format("too few: held %.1f + %.1f in time < %.1f (%.1f at raided posts, %.1f too "
					"slow for its %.0f s)", held, total, cfg.cofFight * r.force, raided, slow, r.siteSec[i]));
			continue;
		}
		std::sort(lenders.begin(), lenders.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
		const float need = cfg.cofAttack * r.force - held;
		std::vector<CCircuitUnit*> units;
		float taken = 0.f;
		for (size_t k = 0; (k < lenders.size()) && (taken < need); ++k) {
			float strength;
			const std::vector<CCircuitUnit*> some
					= TakeUnits(lenders[k].second->task, s.pos, need - taken, 1.f, strength);
			units.insert(units.end(), some.begin(), some.end());
			taken += strength;
		}
		if (units.empty()) {
			note(r, i, "no units to take");
			continue;
		}
		circuit->DLOG("RAIDDEF converge #%i: raid (force %.1f) on site #%i (held %.1f), %.1f from other posts, %i "
				"units", r.id, r.force, s.id, held, taken, (int)units.size());
		SOrder order;
		order.goal = s.post;
		order.body = order.raidId = r.id;
		order.isFight = true;
		MoveUnits(units, order);
		SBody& d = detachments[r.id];
		d.strength = taken;
		SetPosture(d, Posture::ATTACK, r.id, order.goal, frame);
	}
}

void CRaidDefence::UpdatePickets()
{
	// The defence units spread over the posts a unit at a time: each free one (the main body's, a detachment's, a gone
	// post's; not while it fights or flees) to the post with the fewest, the soonest raided (or phantom) first; then one moves
	// from the post with the most to that one, the unit nearest it, while they are 2 apart. Relocate: as many moves as
	// that takes at once (after a converge pulls pickets, the rest re-spread together), and also 1 apart when a raid
	// reaches the one within horizon_sec, none the other within TRACK_KEEP x that (it stays held for longer than the
	// move takes), and the unit gets there before the raid (threatened posts are held first); each move a chain of
	// short hops through the posts between, a unit a hop, so the gap is filled from nearby and no unit crosses the base
	const int frame = circuit->GetLastFrame();
	const std::vector<int> posts = GetPosts();
	std::vector<int> count(sites.size(), -1);  // units at each post; -1: not a post
	for (int i : posts) {
		count[i] = 0;
	}
	std::vector<int> ready(sites.size(), 0);  // ... of them calm
	std::vector<CCircuitUnit*> free;
	for (const SGroup& g : groups) {
		if (g.task->IsDead()) {
			continue;
		}
		const int i = IsPicketBody(g.body) ? FindSite(-g.body) : -1;
		if ((i >= 0) && (count[i] >= 0)) {
			count[i] += g.task->GetAssignees().size();
			ready[i] += IsCalm(g.task, frame) ? g.task->GetAssignees().size() : 0;
		} else if ((detachments.find(g.body) == detachments.end()) && IsCalm(g.task, frame)) {
			// not in a fight nor fleeing (one that is goes when it is over), nor converging
			free.insert(free.end(), g.task->GetAssignees().begin(), g.task->GetAssignees().end());
		}
	}
	auto pick = [this, &posts, &count](bool isFewest) {
		return posts[FindBest(posts.size(), [](size_t) { return true; }, [&](size_t k) {
			return isFewest ? std::make_pair(-count[posts[k]], -sites[posts[k]].earlyAny)
					: std::make_pair(count[posts[k]], cfg.isRelocate ? sites[posts[k]].earlyAny : 0.f);
		})];
	};
	std::vector<std::vector<CCircuitUnit*>> moves(sites.size());
	for (CCircuitUnit* unit : free) {
		const int i = pick(true);
		moves[i].push_back(unit);
		++count[i];
	}
	std::set<CCircuitUnit*> moved;
	for (size_t n = 0; n < (cfg.isRelocate ? posts.size() : 1); ++n) {
		const int most = pick(false);
		const int fewest = pick(true);
		const bool isEven = (count[most] < count[fewest] + 2);
		const bool isThreat = cfg.isRelocate && (count[most] > count[fewest])
				&& (sites[fewest].earlyAny <= cfg.horizonSec)
				&& (sites[most].earlyAny > TRACK_KEEP * sites[fewest].earlyAny);
		if (isEven && !isThreat) {
			break;
		}
		// a hop through a post leaves it a while: only one with a calm unit and no raid within horizon_sec
		std::vector<int> chain = {most, fewest};
		if (cfg.isRelocate) {
			std::vector<bool> isRelay(sites.size(), false);
			for (int i : posts) {
				isRelay[i] = (ready[i] > 0) && (sites[i].earlyAny > cfg.horizonSec);
			}
			chain = GetChain(most, fewest, isRelay);
		}
		std::vector<CCircuitUnit*> hops;
		for (size_t k = 0; k + 1 < chain.size(); ++k) {
			CCircuitUnit* unit = GetNearestPicket(chain[k], sites[chain[k + 1]].pos, moved);
			if (unit == nullptr) {
				break;
			}
			hops.push_back(unit);
		}
		if ((hops.size() + 1 < chain.size())
			|| (isEven && (GetArriveSec(sites[fewest], hops.back()) >= sites[fewest].earlyAny)))
		{
			break;  // a hop without a unit, or it would leave its post open for nothing: the raid gets there first
		}
		for (size_t k = 0; k < hops.size(); ++k) {
			moves[chain[k + 1]].push_back(hops[k]);
			moved.insert(hops[k]);
			--ready[chain[k]];
		}
		--count[most];
		++count[fewest];
	}
	for (size_t i = 0; i < sites.size(); ++i) {
		if (!moves[i].empty()) {
			MoveUnits(moves[i], GetPicketOrder(i));
		}
	}
}

std::vector<int> CRaidDefence::GetChain(int from, int to, const std::vector<bool>& isRelay) const
{
	// The posts from one to the other through relays, the least sum of squared hops (short hops beat one long one)
	std::vector<float> cost(sites.size(), std::numeric_limits<float>::max());
	std::vector<int> prev(sites.size(), -1);
	std::vector<bool> isDone(sites.size(), false);
	cost[from] = 0.f;
	for (int i = from; (i >= 0) && (i != to); i = FindBest(sites.size(), [&](size_t k) {
		return !isDone[k] && (cost[k] < std::numeric_limits<float>::max());
	}, [&](size_t k) { return -cost[k]; })) {
		isDone[i] = true;
		for (size_t k = 0; k < sites.size(); ++k) {
			const float c = cost[i] + sites[i].pos.SqDistance2D(sites[k].pos);
			if (!isDone[k] && (isRelay[k] || ((int)k == to)) && (c < cost[k])) {
				cost[k] = c;
				prev[k] = i;
			}
		}
	}
	std::vector<int> chain = {to};
	while (chain.back() != from) {
		chain.push_back(prev[chain.back()]);
	}
	std::reverse(chain.begin(), chain.end());
	return chain;
}

CCircuitUnit* CRaidDefence::GetNearestPicket(int site, const springai::AIFloat3& pos,
		const std::set<CCircuitUnit*>& moved) const
{
	// The calm picket of the post nearest pos, not one already moved
	const int frame = circuit->GetLastFrame();
	CCircuitUnit* nearest = nullptr;
	float minSqDist = std::numeric_limits<float>::max();
	for (const SGroup& g : groups) {
		if ((g.body != PicketBody(sites[site].id)) || g.task->IsDead() || !IsCalm(g.task, frame)) {
			continue;
		}
		for (CCircuitUnit* unit : g.task->GetAssignees()) {
			const float sqDist = unit->GetPos(frame).SqDistance2D(pos);
			if ((sqDist < minSqDist) && (moved.find(unit) == moved.end())) {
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

/*
 * The main body
 */

bool CRaidDefence::IsTarget(const SRaid& r, bool isCurrent) const
{
	// A raid the main body or a detachment may attack: real, in sight or radar (the current one: out of both too, till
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
	// Fixed on our assets: the main body strikes it at cof_fight
	const int frame = circuit->GetLastFrame();
	return std::any_of(r.members.begin(), r.members.end(), [this, frame](ICoreUnit::Id id) {
		return IsRecentAttacker(id, frame);
	});
}

bool CRaidDefence::MayAttack(const SBody& b, const SRaid& r, bool isCurrent) const
{
	return IsTarget(r, isCurrent) && (detachments.find(r.id) == detachments.end()) && IsInReach(b, r, isCurrent)
			&& IsBeaten(r, b.strength, isCurrent);
}

bool CRaidDefence::IsHitByOther(const SBody& b, const SRaid& r) const
{
	return std::any_of(raids.begin(), raids.end(), [this, &b, &r](const SRaid& o) {
		return (&o != &r) && IsHitting(o) && MayAttack(b, o, false);
	});
}

AIFloat3 CRaidDefence::GetRaidGoal(const SBody& b, const SRaid& r) const
{
	// The post spot of the site it reaches soonest, when it is that site's earliest raid and the body interposes there
	// in time: we stand between it and our statics. Else our static nearest the raid, the one it hits next, still alive:
	// we meet it there. A chase of its spot never catches a raid as fast as we are, and a raid that killed a mex is gone
	// from there. interdict: straight for the raid (each group heads where it meets it)
	if (cfg.isInterdict) {
		return r.pos;
	}
	const int i = FindBest(sites.size(), [&r](size_t i) { return r.siteSec[i] < NONE_SEC; },
			[&r](size_t i) { return -r.siteSec[i]; });
	if ((i >= 0) && (r.siteSec[i] <= sites[i].early) && utils::is_valid(b.pos)
		&& IsInterposed(sites[i], b.pos, b.pace))
	{
		return sites[i].post;
	}
	AIFloat3 goal = r.pos;
	float minSqDist = std::numeric_limits<float>::max();
	for (const SSite& s : sites) {
		const AIFloat3 st = GetNearestStatic(s, r.pos);
		if (utils::is_valid(st) && (st.SqDistance2D(r.pos) < minSqDist)) {
			minSqDist = st.SqDistance2D(r.pos);
			goal = st;
		}
	}
	return goal;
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

AIFloat3 CRaidDefence::GetNearestStatic(const SSite& s, const AIFloat3& pos) const
{
	// The site's static (or constructor) nearest pos, still alive; -RgtVector: none
	AIFloat3 best = -RgtVector;
	float minSqDist = std::numeric_limits<float>::max();
	for (const auto& st : s.statics) {
		const float sqDist = st.second.SqDistance2D(pos);
		if ((sqDist < minSqDist) && (circuit->GetTeamUnit(st.first) != nullptr)) {
			minSqDist = sqDist;
			best = st.second;
		}
	}
	return best;
}

bool CRaidDefence::IsBeaten(const SRaid& r, float strength, bool isCurrent) const
{
	const float norm = (isCurrent || IsEngaged(r) || IsHitting(r)) ? cfg.cofFight : cfg.cofAttack;
	return GetCofAt(strength, r.pos) >= norm;
}

bool CRaidDefence::IsInReach(const SBody& b, const SRaid& r, bool isCurrent) const
{
	// Within horizon_sec; the current raid out to TRACK_KEEP x that (an attack isn't dropped at the edge); interdict:
	// anywhere on our ground too
	return utils::is_valid(b.pos) && ((cfg.isInterdict && IsOurGround(r.pos))
			|| (GetSecTo(b.pos, b.pace, r.pos) <= cfg.horizonSec * (isCurrent ? TRACK_KEEP : 1.f)));
}

const CRaidDefence::SRaid* CRaidDefence::PickTarget(const SBody& b, int frame) const
{
	// Its current raid while it holds cof_fight (out of sight, only while no raid in sight that it may attack hits our
	// assets); else a new one (from a screen or an attack at once, from a withdraw once it has held): engaged at a
	// strongpoint or hitting our assets first, then the one that reaches an attractive site soonest. In reach, and no
	// detachment's
	// Committed: the current raid, while it is remembered, for attack_keep_sec after the attack began whatever else
	// (the withdraw comes first), so the main body doesn't turn back halfway
	auto isOk = [this, &b](const SRaid& r, bool isCurrent) { return MayAttack(b, r, isCurrent); };
	const SRaid* current = (b.posture == Posture::ATTACK) ? FindRaid(b.raidId) : nullptr;
	const bool isGhost = (current != nullptr) && (current->unseenSec > 0.f) && IsHitByOther(b, *current);
	if ((current != nullptr) && !current->members.empty() && !IsHeld(b.postureFrame, frame, cfg.attackKeepFrames)) {
		return current;
	}
	if ((current != nullptr) && !isGhost && isOk(*current, true)) {
		return current;
	}
	if ((b.posture == Posture::WITHDRAW) && !IsHeld(b.postureFrame, frame, cfg.holdFrames)) {
		return nullptr;  // fresh from a withdraw: it waits
	}
	// interdict: then the one it reaches soonest
	auto secOf = [this, &b](size_t i) {
		return (IsEngaged(raids[i]) || IsHitting(raids[i])) ? -1.f
				: cfg.isInterdict ? GetSecTo(b.pos, b.pace, raids[i].pos) : GetSoonestAttractive(raids[i]);
	};
	const int best = FindBest(raids.size(), [&](size_t i) { return (secOf(i) < NONE_SEC) && isOk(raids[i], false); },
			[&](size_t i) { return -secOf(i); });
	return (best >= 0) ? &raids[best] : nullptr;
}

void CRaidDefence::UpdateMainBody(int frame)
{
	SBody& b = main;
	// Withdraw at once when outmatched where it stands: to its fire sack, kept till it is overrun there (the core in it,
	// still outmatched), then the next best (no other: that one still)
	if (utils::is_valid(b.pos) && (GetCofAt(b.strength, b.pos) < cfg.cofWithdraw)) {
		const int kept = (b.posture == Posture::WITHDRAW) ? FindSite(b.siteId) : -1;
		const bool isOverrun = (kept >= 0) && (b.pos.SqDistance2D(sites[kept].pos) <= SQUARE(FIGHT_RADIUS));
		int sack = ((kept >= 0) && sites[kept].IsSack() && !isOverrun) ? kept : PickSack(b, isOverrun ? kept : -1);
		sack = (sack >= 0) ? sack : kept;
		SetPosture(b, Posture::WITHDRAW, -1, (sack >= 0) ? sites[sack].pos : GetHome(), frame);
		b.siteId = (sack >= 0) ? sites[sack].id : -1;
		return;
	}
	const SRaid* target = PickTarget(b, frame);
	if (circuit->IsDebugLog()) {
		LogDrop(b, target, frame);
	}
	if (target != nullptr) {
		SetPosture(b, Posture::ATTACK, target->id, GetRaidGoal(b, *target), frame);
		return;
	}
	if (circuit->IsDebugLog()) {
		LogHold(b);
	}
	// Screen; from a fire sack only once the posture has held and the screen point holds cof_fight
	const AIFloat3 screen = PickScreen(b, frame);
	const bool isHeld = IsHeld(b.postureFrame, frame, cfg.holdFrames);
	if ((b.posture == Posture::WITHDRAW) && !(isHeld && (GetCofAt(b.strength, screen) >= cfg.cofFight))) {
		return;
	}
	SetPosture(b, Posture::SCREEN, -1, screen, frame);
}

void CRaidDefence::SetPosture(SBody& body, Posture posture, int raidId, const AIFloat3& goal, int frame)
{
	if (((posture != body.posture) || (raidId != body.raidId)) && circuit->IsDebugLog()) {
		const int bodyId = (&body == &main) ? 0 : raidId;
		circuit->DLOG("RAIDDEF posture: %s%s %s -> %s, %.1f at (%.0f, %.0f), goal (%.0f, %.0f), raid #%i",
				(bodyId == 0) ? "main body" : "detachment #", (bodyId == 0) ? "" : utils::int_to_string(bodyId).c_str(),
				POSTURE_NAMES[static_cast<int>(body.posture)], POSTURE_NAMES[static_cast<int>(posture)], body.strength,
				body.pos.x, body.pos.z, goal.x, goal.z, raidId);
	}
	body.postureFrame = (posture != body.posture) ? frame : body.postureFrame;
	if (posture == Posture::ATTACK) {
		NoteAttack(raidId, frame);
	}
	body.posture = posture;
	body.raidId = raidId;
	body.goal = goal;
}

void CRaidDefence::NoteAttack(int raidId, int frame)
{
	for (SRaid& r : raids) {
		if ((r.id == raidId) && (r.hist.attackFrame < 0)) {
			r.hist.attackFrame = frame;
		}
	}
}

AIFloat3 CRaidDefence::GetHome() const
{
	// Where recruits head: the main body's core, else its goal, else our base
	return utils::is_valid(main.pos) ? main.pos
			: utils::is_valid(main.goal) ? main.goal : circuit->GetSetupManager()->GetBasePos();
}

int CRaidDefence::PickSack(const SBody& b, int skip) const
{
	// The fire sack (not skip) it reaches before every raid where COF with it counted is best; none: the nearest
	auto secOf = [this, &b](size_t i) { return utils::is_valid(b.pos) ? GetSec(sites[i], b.pos, b.pace) : 0.f; };
	auto isSack = [this, skip](size_t i) { return sites[i].IsSack() && ((int)i != skip); };
	const int best = FindBest(sites.size(), [&](size_t i) { return isSack(i) && (secOf(i) < sites[i].earlyAny); },
			[this, &b](size_t i) { return sites[i].GetCof(b.strength); });
	return (best >= 0) ? best : FindBest(sites.size(), isSack, [&](size_t i) { return -secOf(i); });
}

AIFloat3 CRaidDefence::StepIntoCover(const AIFloat3& pos) const
{
	// A spot just outside the nearest turret's range (within COVER_STEP_DIST): COVER_STEP of its range from it instead
	auto distOf = [this, &pos](size_t i) { return turrets[i].pos.distance2D(pos); };
	const int t = FindBest(turrets.size(), [&](size_t i) {
		return (distOf(i) > COVER_STEP * turrets[i].range) && (distOf(i) < turrets[i].range + COVER_STEP_DIST);
	}, [&](size_t i) { return -distOf(i); });
	return (t >= 0) ? utils::get_step_2d(turrets[t].pos, pos, COVER_STEP * turrets[t].range) : pos;
}

bool CRaidDefence::IsScreenSafe(const AIFloat3& pos) const
{
	// Out of every tracked raid's range + its travel in screen_margin_sec
	return std::none_of(raids.begin(), raids.end(), [this, &pos](const SRaid& r) {
		return r.isTracked && (r.pos.SqDistance2D(pos) < SQUARE(r.range + r.speed * cfg.screenMarginSec));
	});
}

AIFloat3 CRaidDefence::PickScreen(SBody& b, int frame)
{
	// Against the raids (not rushes; the phantoms in standby): the safe spot whose worst value-weighted lateness (our time
	// from it to a site less the earliest raid's) over the attractive sites not conceded is least
	const std::vector<SRaid>& threats = isStandby ? phantoms : raids;
	const size_t n = sites.size();
	pairGain = 0.f;
	std::vector<float> early(n);
	float maxValue = 1.f;
	for (size_t i = 0; i < n; ++i) {
		early[i] = GetEarliest(threats, i, false);
		maxValue = std::max(maxValue, sites[i].value);
	}
	// Candidates: the current point, the sites (in standby their post spots), and points a quarter and half of the way
	// from the 3 attractive sites each of the 2 soonest raids reaches soonest towards it; each stepped into a nearby
	// turret's range
	F3Vec cands;
	const bool isScreen = (b.posture == Posture::SCREEN);
	if (isScreen && utils::is_valid(b.goal)) {
		cands.push_back(b.goal);
	}
	for (const SSite& s : sites) {
		cands.push_back(StepIntoCover(isStandby ? s.post : s.pos));  // standby: outside the sites, toward the approaches
	}
	std::vector<std::pair<float, const SRaid*>> soonest;
	for (const SRaid& r : threats) {
		const float sec = GetSoonestAttractive(r);
		if (!r.isRush && (sec < NONE_SEC)) {
			soonest.emplace_back(sec, &r);
		}
	}
	std::sort(soonest.begin(), soonest.end());
	for (size_t k = 0; k < std::min<size_t>(soonest.size(), 2); ++k) {
		const SRaid& r = *soonest[k].second;
		std::vector<size_t> order;
		for (size_t i = 0; i < n; ++i) {
			if (!sites[i].isPoor) {
				order.push_back(i);
			}
		}
		std::sort(order.begin(), order.end(), [&r](size_t a, size_t b) { return r.siteSec[a] < r.siteSec[b]; });
		for (size_t j = 0; j < std::min<size_t>(order.size(), 3); ++j) {
			const AIFloat3& site = sites[order[j]].pos;
			cands.push_back(StepIntoCover(site + (r.pos - site) * 0.25f));
			cands.push_back(StepIntoCover(site + (r.pos - site) * 0.5f));
		}
	}
	// Safe candidates: out of reach (IsScreenSafe) or where the main body holds cof_fight (beside a strongpoint), with a
	// fire sack it reaches before every raid
	std::vector<AIFloat3> safe;
	std::vector<std::vector<float>> secs;
	for (const AIFloat3& p : cands) {
		std::vector<float> sec(n);
		bool isSackFirst = false;
		for (size_t i = 0; i < n; ++i) {
			sec[i] = GetSec(sites[i], p, b.pace);
			isSackFirst |= sites[i].IsSack() && (sec[i] < sites[i].earlyAny);
		}
		if (isSackFirst && (IsScreenSafe(p) || (GetCofAt(b.strength, p) >= cfg.cofFight))) {
			safe.push_back(p);
			secs.push_back(sec);
		}
	}
	// Held: an attractive site a raid reaches that some safe candidate gets to first; the rest are conceded
	std::vector<bool> isHeld(n, false);
	for (size_t i = 0; i < n; ++i) {
		auto isFirst = [&](const std::vector<float>& sec) { return sec[i] < early[i]; };
		isHeld[i] = !sites[i].isPoor && (early[i] < NONE_SEC) && std::any_of(secs.begin(), secs.end(), isFirst);
	}
	if (std::none_of(isHeld.begin(), isHeld.end(), [](bool b) { return b; })) {
		const int sack = PickSack(b);  // nothing to screen, or nowhere safe: from the best fire sack
		b.candFrame = -1;
		return (sack >= 0) ? sites[sack].pos : GetHome();
	}
	// Each candidate's worst value-weighted lateness over the held sites: late x value, early / value, so value always
	// raises the urgency (a cheap site we're early to doesn't draw the screen); value ^ screen_value_power, so under 1
	// soonness counts more against value
	auto urgency = [&](size_t i, float sec) {
		const float late = sec - early[i];
		const float value = std::max(std::pow(sites[i].value / maxValue, cfg.screenValuePow), 0.01f);
		return (late >= 0.f) ? late * value : late / value;
	};
	std::vector<float> scores(safe.size(), -std::numeric_limits<float>::max());
	for (size_t k = 0; k < safe.size(); ++k) {
		for (size_t i = 0; i < n; ++i) {
			scores[k] = isHeld[i] ? std::max(scores[k], urgency(i, secs[k][i])) : scores[k];
		}
	}
	const size_t best = std::min_element(scores.begin(), scores.end()) - scores.begin();
	if (circuit->IsDebugLog()) {
		// A split's worth: the best pair of spots that each hold cof_fight with half the strength, each held site from
		// the nearer of the two
		std::vector<bool> isHalfSafe(safe.size());
		for (size_t k = 0; k < safe.size(); ++k) {
			isHalfSafe[k] = (GetCofAt(0.5f * b.strength, safe[k]) >= cfg.cofFight);
		}
		float pairBest = scores[best];
		for (size_t k = 0; k < safe.size(); ++k) {
			for (size_t l = k + 1; l < safe.size(); ++l) {
				if (!isHalfSafe[k] || !isHalfSafe[l]) {
					continue;
				}
				float score = -std::numeric_limits<float>::max();
				for (size_t i = 0; i < n; ++i) {
					score = isHeld[i] ? std::max(score, urgency(i, std::min(secs[k][i], secs[l][i]))) : score;
				}
				pairBest = std::min(pairBest, score);
			}
		}
		pairGain = scores[best] - pairBest;
	}
	// The current point is kept unless another beats it by SCREEN_SWITCH_SEC for posture_hold_sec
	const bool isCurSafe = isScreen && utils::is_valid(b.goal) && (safe.front() == b.goal);
	if (!isCurSafe || (best == 0)) {
		b.candFrame = -1;
		return safe[best];
	}
	if (scores[best] > scores[0] - SCREEN_SWITCH_SEC) {
		b.candFrame = -1;
		return b.goal;
	}
	if ((b.candFrame < 0) || (b.cand.SqDistance2D(safe[best]) > SQUARE(COVER_STEP_DIST))) {
		b.cand = safe[best];
		b.candFrame = frame;
	}
	return IsHeld(b.candFrame, frame, cfg.holdFrames) ? safe[best] : b.goal;
}

void CRaidDefence::UpdateDetachments(int frame)
{
	// One meets its raid as the main body does (GetRaidGoal), and dissolves once its raid is gone (forgotten, or
	// untracked), it no longer holds cof_fight, or it has no group left (dead, or committed elsewhere): its groups
	// rejoin the main body, walking to its core
	for (auto it = detachments.begin(); it != detachments.end();) {
		const int id = it->first;
		const bool isManned = std::any_of(groups.begin(), groups.end(), [id](const SGroup& g) { return g.body == id; });
		const SRaid* r = FindRaid(id);
		// Its raid out of sight while another hits us that the main body, with it back (no core: it alone), may attack
		// (as PickTarget): it rejoins for that one
		SBody joined = utils::is_valid(main.pos) ? main : it->second;
		joined.strength = main.strength + it->second.strength;
		const bool isGhost = (r != nullptr) && (r->unseenSec > 0.f) && IsHitByOther(joined, *r);
		if (isManned && (r != nullptr) && !isGhost && IsTarget(*r, true) && IsBeaten(*r, it->second.strength, true)) {
			SetPosture(it->second, Posture::ATTACK, r->id, GetRaidGoal(it->second, *r), frame);
			++it;
			continue;
		}
		circuit->DLOG("RAIDDEF detachment #%i rejoins: %.1f", id, it->second.strength);
		for (SGroup& g : groups) {
			if (g.body == id) {
				g.body = 0;
				g.isCore = false;
			}
		}
		it = detachments.erase(it);
	}
	// Another raid in reach, the biggest first, gets units of the core, the nearest it first, till they hold cof_attack
	// against it in the open, while the rest keeps the main body's posture at cof_fight
	if (!utils::is_valid(main.pos) || (main.posture == Posture::WITHDRAW)) {
		return;
	}
	const SRaid* target = FindRaid(main.raidId);
	for (const SRaid& r : raids) {
		if (!IsTarget(r) || (r.id == main.raidId) || (detachments.find(r.id) != detachments.end())
			|| !IsInReach(main, r, false))
		{
			continue;
		}
		const float need = cfg.cofAttack * r.force;
		const float rest = main.strength - need;
		const bool isHeld = (rest > 0.f) && ((target != nullptr) ? IsBeaten(*target, rest, true)
				: (GetCofAt(rest, main.pos) >= cfg.cofFight));
		if (!isHeld) {
			continue;
		}
		std::vector<const SGroup*> core;
		for (const SGroup& g : groups) {
			if ((g.body == 0) && g.isCore && !g.task->IsDead()) {
				core.push_back(&g);
			}
		}
		std::sort(core.begin(), core.end(), [&r](const SGroup* a, const SGroup* b) {
			return a->pos.SqDistance2D(r.pos) < b->pos.SqDistance2D(r.pos);
		});
		std::vector<CCircuitUnit*> units;
		float taken = 0.f;
		for (size_t k = 0; (k < core.size()) && (taken < need); ++k) {
			float strength;
			const std::vector<CCircuitUnit*> some = TakeUnits(core[k]->task, r.pos, need - taken, 1.f, strength);
			units.insert(units.end(), some.begin(), some.end());
			taken += strength;
		}
		if (units.empty()) {
			continue;
		}
		SOrder order;
		order.goal = GetRaidGoal(main, r);
		order.body = order.raidId = r.id;
		order.isFight = true;
		MoveUnits(units, order);
		SBody& d = detachments[r.id];
		d.strength = taken;
		SetPosture(d, Posture::ATTACK, r.id, order.goal, frame);
		main.strength -= taken;
	}
}

void CRaidDefence::OrderGroups()
{
	// Each group its body's order: in an attack, groups not in the core walk to it first (no target, their escape on).
	// The hold at a fire sack is the plan's fight (their escape off) while the sack holds cof_withdraw
	UpdateBoost(main, 0);
	for (auto& kv : detachments) {
		UpdateBoost(kv.second, kv.first);
	}
	const bool isSackHeld = (main.posture == Posture::WITHDRAW)
			&& (GetCofAt(main.strength, main.goal) >= cfg.cofWithdraw);
	for (const SGroup& g : groups) {
		if (g.task->IsDead()) {
			continue;
		}
		auto it = detachments.find(g.body);  // in one main body a picket joins it
		if (isDispersed && (it == detachments.end())) {  // a picket its post's order (UpdatePickets has moved the rest)
			const int i = IsPicketBody(g.body) ? FindSite(-g.body) : -1;
			if (i >= 0) {
				const SOrder order = GetPicketOrder(i);
				g.task->SetOrder(order);
				const CEnemyInfo* target = g.task->GetTarget();
				if ((target != nullptr) && IsRaidMember(order.raidId, target->GetId())) {
					NoteAttack(order.raidId, circuit->GetLastFrame());  // its pickets are on it
				}
			}
			continue;
		}
		const SBody& b = (it != detachments.end()) ? it->second : main;
		const bool isAttack = (b.posture == Posture::ATTACK);
		SOrder order;
		order.body = (it != detachments.end()) ? g.body : 0;
		if (isAttack && !g.isCore && !isDispersed) {  // converging pickets: each straight to the goal
			order.goal = b.pos;
		} else {
			const bool isThere = g.pos.SqDistance2D(b.goal) <= SQUARE(FIGHT_RADIUS);
			order.goal = b.goal;
			order.raidId = isAttack ? b.raidId : -1;
			order.isFight = isAttack || (isSackHeld && isThere);
			order.boost = std::max(1.f, (b.boostTotal + (isThere ? 0.f : g.strength)) / std::max(g.strength, THREAT_MIN));
		}
		g.task->SetOrder(order);
	}
}

void CRaidDefence::UpdateBoost(SBody& b, int bodyId)
{
	// The strength the plan counts at the body's goal: its groups within FIGHT_RADIUS, the cover and strongpoints there;
	// changed with the posture or by more than BOOST_CHANGE
	float total = GetCoverAt(b.goal) + GetAnchorsNear(b.goal, FIGHT_RADIUS);
	for (const SGroup& g : groups) {
		total += ((g.body == bodyId) && (g.pos.SqDistance2D(b.goal) <= SQUARE(FIGHT_RADIUS))) ? g.strength : 0.f;
	}
	if ((b.posture != b.boostPosture) || (std::fabs(total - b.boostTotal) > BOOST_CHANGE * b.boostTotal)) {
		b.boostTotal = total;
		b.boostPosture = b.posture;
	}
}

/*
 * Strongpoints
 */

void CRaidDefence::UpdateAnchors()
{
	// The solo hunters (quota.solo_hunt) anchor at sites. Short: a site its turrets, riots and the called commander don't
	// hold against the biggest raid that reaches it (Bmax when none). A new hunter goes to the best site: one with no
	// riot where a constructor works out of turret cover first, then a short one, then one with no riot and no turret
	// cover, then the fewest riots, then the nearest the front (the soonest a raid, or a phantom at our line's chokes,
	// gets there). An anchored one goes to the best site when that is a better tier (riotless bare constructor, short,
	// riotless and uncovered) than its own judged without it, or as good, short, and its own has 2 riots more; else it
	// stays: it doesn't follow the raids from site to site, it interposes at its own (UpdateAnchor). One riot answers a
	// tier: the rest spread by need and count, not all to one constructor. In the counts a riot, and the called
	// commander, is at every site within riot_spread_dist of its own
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	std::set<ICoreUnit::Id> hunters;
	if (!militaryMgr->IsSoloHuntOver()) {
		for (IFighterTask* t : militaryMgr->GetTasks(IFighterTask::FightType::DEFEND)) {
			const CDefendTask* task = static_cast<const CDefendTask*>(t);
			if (task->IsSolo() && !task->IsDead() && (task->GetLeader() != nullptr)) {
				hunters.insert(task->GetLeader()->GetId());
			}
		}
	}
	std::erase_if(anchors, [this, &hunters](const auto& kv) {
		return (hunters.find(kv.first) == hunters.end()) || (FindSite(kv.second.siteId) < 0);
	});
	const size_t n = sites.size();
	std::vector<float> need(n);
	std::vector<int> count(n, 0);
	for (size_t i = 0; i < n; ++i) {
		need[i] = sites[i].biggest - sites[i].cover - sites[i].comm;
	}
	auto powerOf = [this](ICoreUnit::Id id) {
		CCircuitUnit* unit = circuit->GetTeamUnit(id);
		return (unit != nullptr) ? GetOurPower(unit) : 0.f;
	};
	auto spread = [this, n, &count](int j, int add) {
		for (size_t i = 0; i < n; ++i) {
			count[i] += (sites[i].pos.SqDistance2D(sites[j].pos) <= SQUARE(cfg.riotSpreadDist)) ? add : 0;
		}
	};
	for (const auto& kv : anchors) {
		const int i = FindSite(kv.second.siteId);
		need[i] -= powerOf(kv.first);
		spread(i, 1);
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
		const bool isMove = (best >= 0) && ((own < 0) || (tier(own) < tier(best))
				|| (isShort(best) && (tier(own) == tier(best)) && (count[own] > count[best])));
		const int to = isMove ? best : own;
		if (to < 0) {
			continue;
		}
		if (isMove) {
			circuit->DLOG("RAIDDEF anchor: %s %i to site #%i (from #%i) at (%.0f, %.0f)",
					circuit->GetTeamUnit(id)->GetCircuitDef()->GetDef()->GetName(), id, sites[to].id,
					(own >= 0) ? sites[own].id : -1, sites[to].pos.x, sites[to].pos.z);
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
	// (T leaves rushes out). Then the riots past riot_keep join the army as attack-bound units, the unanchored and those
	// at the sites a raid reaches latest first; one with a target goes once its fight is over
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
		return (i >= 0) ? sites[i].earlyAny : std::numeric_limits<float>::max();
	};
	std::vector<ICoreUnit::Id> order(hunters.begin(), hunters.end());
	std::sort(order.begin(), order.end(), [&soonest](ICoreUnit::Id a, ICoreUnit::Id b) {
		return soonest(a) < soonest(b);
	});
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	for (size_t i = cfg.riotKeep; i < order.size(); ++i) {
		CCircuitUnit* unit = circuit->GetTeamUnit(order[i]);
		const bool isFighting = (unit != nullptr) && IFighterTask::IsOnFightTask(unit, IFighterTask::FightType::DEFEND)
				&& (static_cast<IFighterTask*>(unit->GetTask())->GetTarget() != nullptr);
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
	// Outside the site toward the raid that reaches it soonest (in standby: the phantom, an approach): anchor_leash past
	// its outermost static or half the way left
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
	// Each factory with a shortfall of at least one raider that a raid reaches within horizon_sec gets a turret at its
	// edge facing that raid, if the constructors that come can build it before the raid (each for the time it has there:
	// the free ones, the commander only called there); once
	// started it is finished. While a raid comes, the constructors that get there in time are pulled to it
	CBuilderManager* builderMgr = circuit->GetBuilderManager();
	const float minShort = std::max(oneRaider, THREAT_MIN);
	for (const SSite& s : sites) {
		CCircuitUnit* factory = (s.factoryId >= 0) ? circuit->GetTeamUnit(s.factoryId) : nullptr;
		if ((factory == nullptr) || (s.early > cfg.horizonSec)) {
			continue;
		}
		IBuilderTask* job = builderMgr->FindSiegeDefence(factory);
		CCircuitDef* ddef = ((job == nullptr) && (s.GetShortfall() >= minShort)) ? builderMgr->GetSiegeDefenceDef(s.pos)
				: nullptr;
		if (ddef != nullptr) {
			float work = 0.f;  // build power x the seconds each one that comes has there before the raid
			for (CCircuitUnit* worker : builderMgr->GetWorkers()) {
				const bool isComing = worker->GetCircuitDef()->CanBuild(ddef) && (worker->GetCircuitDef()->IsRoleComm()
						? (call.post.siteId == s.id) : CBuilderManager::IsPullable(worker->GetTask()));
				work += isComing ? worker->GetBuildSpeed() * std::max(s.early - GetArriveSec(s, worker), 0.f) : 0.f;
			}
			job = (ddef->GetBuildTime() <= work) ? builderMgr->MakeSiegeDefence(factory, ddef, s.earlyPos) : nullptr;
		}
		if (job != nullptr) {
			builderMgr->PullSiegeBuilders(job, [this, &s](CCircuitUnit* worker) { return IsInTime(s, worker, s.early); });
		}
	}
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
	// Tier 2: calm raid groups of the roles, and calm raider guards while a raid is on, nearest the main body first,
	// within horizon_sec + the time R has been short of their travel to it (any distance while outnumbered). Release
	// immunity is off while a raid is on. A whole group while it is at most WHOLE_GROUP_MOD x the shortfall, else its
	// units nearest the main body
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	const AIFloat3 home = GetHome();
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
		CFGuardTask* guard = static_cast<CFGuardTask*>(t);
		if (!isRaid || guard->GetAssignees().empty() || guard->IsInterposing()) {  // interposing: busy with an enemy
			continue;
		}
		CCircuitUnit* unit = *guard->GetAssignees().begin();
		CAllyUnit* vip = circuit->GetFriendlyUnit(guard->GetVipId());
		const float sec = GetSecTo(unit->GetPos(frame), unit->GetCircuitDef()->GetSpeed(), home);
		if (isFree(unit) && (sec <= maxSec) && ((vip == nullptr) || !IsRaidNear(vip->GetPos(frame)))) {
			cands.push_back({guard, sec});
		}
	}
	for (IFighterTask* t : militaryMgr->GetTasks(IFighterTask::FightType::RAID)) {
		CRaidTask* group = static_cast<CRaidTask*>(t);
		CCircuitUnit* leader = group->GetLeader();
		if (group->IsDead() || (leader == nullptr) || !IsCalm(group, frame) || (militaryMgr->GetRaidRallyHost() == group)
			|| militaryMgr->IsRaidRallyJoiner(group))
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
		std::vector<CCircuitUnit*> units;
		if (c.group->GetFightType() == IFighterTask::FightType::GUARD) {
			units.assign(c.group->GetAssignees().begin(), c.group->GetAssignees().end());
			strength = (oneOurs > 0.f) ? oneOurs : GetOurPower(units.front());
		} else {
			units = TakeUnits(static_cast<ISquadTask*>(c.group), home, shortfall, WHOLE_GROUP_MOD, strength);
		}
		const size_t total = c.group->GetAssignees().size();
		MoveUnits(units, order);
		reserveR += strength;
		circuit->DLOG("RAIDDEF recruit: %i of %i units (%.1f) %.0f s away, R %.1f / D %.1f", (int)units.size(), (int)total,
				strength, c.sec, reserveR, needD);
	}
}

IFighterTask* CRaidDefence::MakeTask(CCircuitUnit* unit, bool isRaidNear)
{
	// Tier 1: a new raider of the roles joins the main body while the reserve is short; beside a raid, even a full one
	// (Release hands it back once the raid is over)
	const CCircuitDef* cdef = unit->GetCircuitDef();
	if (!IsOn() || !IsRole(cdef) || !IFighterTask::IsArmedUnit(cdef)
		|| (!isRaidNear && (reserveR >= RECRUIT_SHORT * needD)))
	{
		return nullptr;
	}
	SOrder order;
	order.goal = GetHome();
	CRaidDefendTask* group = NewGroup(order);
	// Counted until the next second as a one-unit group's GetSafeThreat
	reserveR += GetOurPower(unit) * group->GetPowerMod() * group->GetCountPowerMod(1);
	circuit->DLOG("RAIDDEF recruit: a new %s, R %.1f / D %.1f", cdef->GetDef()->GetName(), reserveR, needD);
	return group;
}

void CRaidDefence::Release(int frame)
{
	// Calm main body groups and pickets back to raiding while R stays at D or above: those on their way first, the
	// weakest first
	std::vector<const SGroup*> cands;
	for (const SGroup& g : groups) {
		if (((g.body == 0) || IsPicketBody(g.body)) && !g.task->IsDead() && IsCalm(g.task, frame)) {
			cands.push_back(&g);
		}
	}
	std::sort(cands.begin(), cands.end(), [](const SGroup* a, const SGroup* b) {
		return (a->isCore != b->isCore) ? b->isCore : (a->strength < b->strength);
	});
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
	const std::set<IFighterTask*>& tasks = circuit->GetMilitaryManager()->GetTasks(IFighterTask::FightType::RAID_DEFEND);
	const std::vector<IFighterTask*> list(tasks.begin(), tasks.end());  // a group ends as its last unit leaves
	for (IFighterTask* t : list) {
		ReleaseGroup(static_cast<CRaidDefendTask*>(t), frame);
	}
	reserveR = 0.f;
}

void CRaidDefence::ReleaseGroup(CRaidDefendTask* group, int frame)
{
	// A new raid group of its units. Not recruited again for RELEASE_IMMUNE_FRAMES while no raid is on
	const std::vector<CCircuitUnit*> units(group->GetAssignees().begin(), group->GetAssignees().end());
	if (group->IsDead() || units.empty()) {
		return;
	}
	circuit->DLOG("RAIDDEF release: a group of %i (%.1f), R %.1f / D %.1f", (int)units.size(), group->GetSafeThreat(),
			reserveR, needD);
	CMilitaryManager* militaryMgr = circuit->GetMilitaryManager();
	IFighterTask* raid = militaryMgr->EnqueueTask(IFighterTask::FightType::RAID);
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

void CRaidDefence::MoveUnits(const std::vector<CCircuitUnit*>& units, const SOrder& order)
{
	if (units.empty()) {
		return;
	}
	CRaidDefendTask* group = NewGroup(order);
	for (CCircuitUnit* unit : units) {
		circuit->GetMilitaryManager()->AssignTask(unit, group);  // the last unit leaving ends its old group
	}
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
	// reached soonest against our nearest group's (warning, positions), how long till we attacked it (decision), and the
	// plan now with its goal and nearest group against the loss (aim)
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
	if (cfg.isConverge && (r != nullptr)) {
		auto it = convergeWhy.find(r->id);
		converge = "; converge: " + ((it != convergeWhy.end()) ? it->second : std::string("sent"));
	}
	float nearest = -1.f;  // none
	for (const SGroup& g : groups) {
		const float dist = g.pos.distance2D(pos);
		nearest = ((nearest < 0.f) || (dist < nearest)) ? dist : nearest;
	}
	char plan[64] = "dispersed";  // no main body goal then
	if (!isDispersed) {
		snprintf(plan, sizeof(plan), "%s, goal %.0f elmos off", POSTURE_NAMES[static_cast<int>(main.posture)],
				utils::is_valid(main.goal) ? main.goal.distance2D(pos) : -1.f);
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
	circuit->DLOG("RAIDDEF loss: %s at (%.0f, %.0f) to %s; plan %s, nearest group %.0f elmos off; killer %s; raid "
			"force %.1f; commander %.0f elmos off%s, nearest riot %.0f elmos off (%i anchored), turret cover %.1f%s",
			unit->GetCircuitDef()->GetDef()->GetName(), pos.x, pos.z, raid, plan, nearest,
			(edef != nullptr) ? edef->GetDef()->GetName() : "unknown", (r != nullptr) ? r->force : -1.f,
			distOf(comm), ((comm != nullptr) && IsCalled(comm)) ? " (called)" : "", riot, (int)anchors.size(),
			GetCoverAt(pos), converge.c_str());
}

void CRaidDefence::LogLate(CCircuitUnit* unit, const CEnemyInfo* attacker) const
{
	// A raid's first hit on our assets (no member of it hit one within ATTACKER_FRAMES): the main body's travel time to
	// that site (at its pace) and our nearest defence group's, the screen's measure of being in place
	const SRaid* r = FindRaidOf(attacker->GetId());
	const AIFloat3& pos = unit->GetPos(circuit->GetLastFrame());
	const int i = FindNearestSite(sites, pos, [](const SSite&) { return true; });
	if ((r == nullptr) || IsHitting(*r) || (i < 0)) {
		return;
	}
	const SSite& s = sites[i];
	const bool isMain = !isDispersed && utils::is_valid(main.pos);
	const float groupSec = GetGroupSec(s);
	circuit->DLOG("RAIDDEF late: raid #%i (force %.1f) first hits site #%i at (%.0f, %.0f); main body %s %.1f s off "
			"(%.1f), nearest group %.1f s off", r->id, r->force, s.id, pos.x, pos.z,
			isMain ? POSTURE_NAMES[static_cast<int>(main.posture)] : "dispersed",
			isMain ? GetSec(s, main.pos, main.pace) : -1.f, main.strength, (groupSec < NONE_SEC) ? groupSec : -1.f);
}

void CRaidDefence::LogDrop(const SBody& b, const SRaid* target, int frame) const
{
	// The main body's attack on its raid ends (another raid, or none): the first keep check that raid fails
	const SRaid* r = (b.posture == Posture::ATTACK) ? FindRaid(b.raidId) : nullptr;
	if ((b.posture != Posture::ATTACK) || (target == r)) {
		return;
	}
	const char* why = (r == nullptr) ? "gone"
			: ((r->unseenSec > 0.f) && IsHitByOther(b, *r)) ? "out of sight, another hits us"
			: !r->isTracked ? "untracked"
			: ((GetCofAt(0.f, r->pos) >= cfg.cofAttack) && !IsHitting(*r)) ? "left to the strongpoints"
			: !IsTarget(*r, true) ? "not a target"
			: (detachments.find(r->id) != detachments.end()) ? "a detachment's"
			: !IsInReach(b, *r, true) ? "out of reach"
			: !IsBeaten(*r, b.strength, true) ? "not beaten"
			: "another first";
	circuit->DLOG("RAIDDEF drop: raid #%i after %.1f s, %s; next raid #%i", b.raidId,
			float(frame - b.postureFrame) / FRAMES_PER_SEC, why, (target != nullptr) ? target->id : -1);
}

void CRaidDefence::LogHold(const SBody& b) const
{
	// Each raid in sight hitting our assets that the main body doesn't attack: the first of MayAttack's checks it
	// fails, the core's time there (IsInReach's) and COF there with it (IsBeaten's)
	if (!utils::is_valid(b.pos)) {
		return;
	}
	for (const SRaid& r : raids) {
		if (!IsHitting(r) || (r.unseenSec > 0.f)) {
			continue;
		}
		const char* why = !IsTarget(r) ? "not a target"
				: (detachments.find(r.id) != detachments.end()) ? "a detachment's"
				: !IsInReach(b, r, false) ? "out of reach"
				: !IsBeaten(r, b.strength, false) ? "not beaten"
				: "fresh from a withdraw";
		circuit->DLOG("RAIDDEF hold: raid #%i (force %.1f) hitting at (%.0f, %.0f), %s: %.1f s off at pace %.0f, COF "
				"%.2f", r.id, r.force, r.pos.x, r.pos.z, why, GetSecTo(b.pos, b.pace, r.pos), b.pace,
				GetCofAt(b.strength, r.pos));
	}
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
		snprintf(entry, sizeof(entry), "#%i%s %.0fm cover %.1f anchors %.1f comm %.1f main %.1f vs %.1f (big %.1f)%s%s",
				s.id, (s.factoryId >= 0) ? " factory" : "", s.value, s.cover, s.anchors, s.comm, s.main, s.force,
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
	circuit->DLOG("RAIDDEF state: T %.1f, Bmax %.1f, D %.1f (pickets %.1f of %u raiders, riots -%.1f), R %.1f; main %s%s "
			"%.1f at (%.0f, %.0f) goal (%.0f, %.0f) raid #%i; detachments: %s; anchors %i, commander %s; %i phantoms; "
			"sites: %s; raids: %s", threatT, threatBmax, needD, floorD, raiderCount, riotsD, reserveR,
			isDispersed ? "dispersed" : POSTURE_NAMES[static_cast<int>(main.posture)], isStandby ? " (standby)" : "",
			main.strength, main.pos.x, main.pos.z, main.goal.x, main.goal.z, main.raidId,
			detList.empty() ? "none" : detList.c_str(), (int)anchors.size(),
			(call.post.siteId >= 0) ? ("at site #" + utils::int_to_string(call.post.siteId)).c_str() : "free",
			(int)phantoms.size(), siteList.empty() ? "none" : siteList.c_str(), raidList.empty() ? "none" : raidList.c_str());
	if (!isDispersed && !isStandby && (main.posture == Posture::SCREEN)) {
		circuit->DLOG("RAIDDEF pair: a split would gain %.1f s", pairGain);
	}
}

void CRaidDefence::Log()
{
	if (!IsEnabled() || ((lostMetal <= 0.f) && (defendKills <= 0.f) && (raidKills <= 0.f) && (groundKills <= 0.f)
		&& (shareSamples == 0)))
	{
		return;
	}
	circuit->DLOG("RAIDDEF minute: lost to raiders %.0f m, raiders killed by defenders %.0f m, killed by raid groups off "
			"our ground %.0f m, raiders defending %.0f%%%s, raiders killed on our ground by anything %.0f m", lostMetal,
			defendKills, raidKills, (shareSamples > 0) ? shareSum / shareSamples * 100.f : 0.f, isOver ? " (over)" : "",
			groundKills);
	lostMetal = defendKills = raidKills = groundKills = shareSum = 0.f;
	shareSamples = 0;
}

} // namespace circuit
