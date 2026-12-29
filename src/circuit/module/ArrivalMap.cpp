/*
 * ArrivalMap.cpp
 *
 *  Created on: Dec 26, 2026
 *      Author: Claude
 */

#include "module/ArrivalMap.h"
#include "map/InfluenceMap.h"
#include "map/MapManager.h"
#include "map/ThreatMap.h"
#include "module/MilitaryManager.h"
#include "unit/CircuitUnit.h"
#include "unit/enemy/EnemyManager.h"
#include "unit/enemy/EnemyUnit.h"
#include "CircuitAI.h"
#include "util/Utils.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

namespace circuit {

using namespace springai;

static constexpr float NO_LENGTH = CStrategyGrid::NO_LENGTH;
// A target route pays route_cost in full where the enemy is this many seconds ahead, less where it is closer
static constexpr float COST_FULL_SEC = 10.f;
static constexpr float NEAR_NODE = 192.f;  // a spot whose own node wasn't reached takes one this near

std::vector<float> CEnemyRoutes::MakeDefend(const CInfluenceMap* inflMap, const CStrategyGrid& grid)
{
	std::vector<float> defend(grid.GetNodeCount());
	for (int n = 0; n < grid.GetNodeCount(); ++n) {
		defend[n] = std::max(inflMap->GetAllyDefendInflAt(grid.GetNode(n).pos), 0.f);
	}
	return defend;
}

void CEnemyRoutes::AddEnemy(const SEnemy& e, const std::shared_ptr<const CStrategyGrid>& grid, const CInfluenceMap* inflMap)
{
	SGround& ground = grounds[grid.get()];
	if (ground.grid == nullptr) {
		ground = {grid, MakeDefend(inflMap, *grid)};
	}
	enemies.push_back(e);
	enemies.back().grid = grid.get();
}

const std::vector<float>* CEnemyRoutes::GetDefend(const CStrategyGrid* grid) const
{
	auto it = grounds.find(grid);
	return (it != grounds.end()) ? &it->second.defend : nullptr;
}

void CEnemyRoutes::Build()
{
	if (isBuilt) {
		return;
	}
	isBuilt = true;
	// Blobs per movement type; speed and range are the members' averages by threat. A blob's routes go as far as it walks
	// in reachSec and shoots, round our turrets where that is shorter than through them
	CStrategyGrid::SScratch scratch;
	std::vector<CEnemyManager::SBlobMember> members;
	std::vector<CEnemyManager::SEnemyBlob> out;
	for (const auto& kv : grounds) {
		members.clear();
		for (size_t i = 0; i < enemies.size(); ++i) {
			if (enemies[i].grid == kv.first) {
				members.push_back({enemies[i].pos, enemies[i].power, 1.f, static_cast<int>(i)});
			}
		}
		CEnemyManager::MakeBlobs(members, std::numeric_limits<size_t>::max(), out);
		const size_t first = blobs.size();
		for (const CEnemyManager::SEnemyBlob& b : out) {
			blobs.push_back({b.pos, kv.first, {}, 0.f});
		}
		std::vector<float> reaches(out.size(), 0.f);
		for (const CEnemyManager::SBlobMember& m : members) {
			SEnemy& e = enemies[m.id];
			const float share = (out[m.blob].threat > 0.f) ? m.threat / out[m.blob].threat : 1.f / out[m.blob].count;
			e.blob = first + m.blob;
			blobs[e.blob].speed += share * e.speed;
			reaches[m.blob] += share * (e.reach.GetMax() + e.speed * reachSec);
		}
		CStrategyGrid::SPrice price;
		price.threat = &kv.second.defend;
		for (size_t i = 0; i < out.size(); ++i) {
			SBlob& blob = blobs[first + i];
			price.maxLength = reaches[i];
			kv.first->Run(kv.first->FindNode(blob.pos), price, scratch, blob.lengths);
		}
	}
}

CArrivalMap::CArrivalMap(CCircuitAI* circuit, const SConfig& cfg, float delay, int frame,
		const std::shared_ptr<CEnemyRoutes>& routes)
		: frame(frame)
		, circuit(circuit)
		, cfg(cfg)
		, delay(delay)
		, line(circuit->GetMilitaryManager()->GetAttackBalance()->GetLine(CAttackBalance::Line::PICK))
		, routes(routes)
{
}

CArrivalMap::~CArrivalMap()
{
}

const CArrivalMap::SGround* CArrivalMap::AddGround(const std::shared_ptr<const CStrategyGrid>& grid)
{
	SGround& ground = grounds[grid.get()];
	if (ground.grid == nullptr) {
		ground.grid = grid;
		const CThreatMap* threatMap = circuit->GetThreatMap();
		const int count = grid->GetNodeCount();
		ground.cover.resize(count);
		ground.isWater.resize(count);
		for (int n = 0; n < count; ++n) {
			const AIFloat3& pos = grid->GetNode(n).pos;
			ground.cover[n] = threatMap->GetDefenceCoverAt(pos);
			ground.isWater[n] = threatMap->IsWaterAt(pos) ? 1 : 0;
		}
	}
	return &ground;
}

void CArrivalMap::Build(float groupSec)
{
	const auto startTime = std::chrono::steady_clock::now();
	routes->Build();
	enemies = routes->GetEnemies();
	CStrategyGrid::SScratch scratch;
	for (SGroup& g : groups) {
		FillRivals(g);
		if (!g.isRunner) {
			RunRoutes(g, groupSec * g.speed, scratch);
		}
	}
	FillLeads();
	ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - startTime).count();
}

void CArrivalMap::AddLate(SGroup&& g)
{
	FillRivals(g);
	groups.push_back(std::move(g));
}

void CArrivalMap::FillRivals(SGroup& g) const
{
	for (int isWater = 0; isWater < 2; ++isWater) {
		std::vector<SRival>& rivals = g.rivals[isWater];
		for (int b = 0; b < static_cast<int>(routes->GetBlobs().size()); ++b) {
			rivals.push_back({b, 0.f, 0.f});
		}
		for (const SEnemy& e : enemies) {
			const float range = e.reach.GetAt(isWater != 0, g.isAmph);
			if ((range > 0.f) && (g.leftOut.find(e.id) == g.leftOut.end())) {
				SRival& r = rivals[e.blob];
				const float power = g.isRaidView ? e.power * e.raidMod : e.power;
				r.power += power;
				r.range += power * (range - r.range) / std::max(r.power, 1e-6f);
			}
		}
		rivals.erase(std::remove_if(rivals.begin(), rivals.end(), [](const SRival& r) { return r.power <= 0.f; }), rivals.end());
	}
	for (int i = 0; i < static_cast<int>(groups.size()); ++i) {
		if ((&groups[i] != &g) && groups[i].isCounted) {
			g.helpers.push_back(i);
		}
	}
}

void CArrivalMap::RunRoutes(const SGroup& g, float maxLength, CStrategyGrid::SScratch& scratch)
{
	const CStrategyGrid& grid = *g.ground->grid;
	CStrategyGrid::SPrice price;
	price.threat = g.threat.get();
	price.wall = g.wall;
	price.maxLength = maxLength;
	grid.Run(grid.FindNode(g.pos), price, scratch, g.lengths);
}

const std::vector<float>& CArrivalMap::GetLengths(const SGroup& g)
{
	if (g.lengths.empty()) {
		static CStrategyGrid::SScratch scratch;  // main thread, NOTE: micro-opt
		RunRoutes(g, NO_LENGTH, scratch);  // a runner's go everywhere: its spots and home may be across the map
	}
	return g.lengths;
}

template<typename F>
float CArrivalMap::CalcLead(const SGroup& g, int node, float length, float allied, F&& findNode,
		std::vector<arrival::SEvent>& events) const
{
	events.clear();
	const CStrategyGrid* grid = g.ground->grid.get();
	const AIFloat3& pos = grid->GetNode(node).pos;
	auto getRoute = [&, n = node](const CStrategyGrid* to, const std::vector<float>& lengths) mutable {
		if (to != grid) {  // one grid's blobs come one after the other
			grid = to;
			n = findNode(to);
		}
		return (n < 0) ? NO_LENGTH : lengths[n];
	};
	const std::vector<CEnemyRoutes::SBlob>& blobs = routes->GetBlobs();
	float enemy = 0.f;
	for (const SRival& r : g.rivals[g.ground->isWater[node] ? 1 : 0]) {
		const CEnemyRoutes::SBlob& blob = blobs[r.blob];
		const float route = getRoute(blob.grid, blob.lengths);
		if (route != NO_LENGTH) {
			events.push_back({arrival::GetFireTime(blob.pos.distance2D(pos), route, r.range, blob.speed, delay), r.power, 0.f});
			enemy += r.power;
		}
	}
	const float ours = g.power + CAttackBalance::ALLY_SHARE * (g.ground->cover[node] + allied);
	if (enemy <= 0.99f * line * ours) {
		return cfg.look;  // not even all of them match us (well clear of the rounding)
	}
	for (int i : g.helpers) {
		const SGroup& h = groups[i];
		const float route = getRoute(h.ground->grid.get(), h.lengths);
		if (route != NO_LENGTH) {
			events.push_back({arrival::GetFireTime(h.pos.distance2D(pos), route, h.range, h.speed, 0.f), 0.f,
					CAttackBalance::ALLY_SHARE * h.power});
		}
	}
	std::sort(events.begin(), events.end(), [](const arrival::SEvent& a, const arrival::SEvent& b) { return a.t < b.t; });
	// Matched as it arrives: how long the enemy has been there by then (since it first held that much)
	const float t = length / g.speed;
	float match = arrival::FindMatch(events, 0.f, ours, t, line);
	if (match <= t) {
		match = arrival::FindMatch(events, 0.f, ours, 0.f, line);
	}
	return std::min(match - t, cfg.look);
}

void CArrivalMap::FillLeads()
{
	// Per ground of our groups' and whether they are amphibious: the allies' power at every node, as GetAlliesAt counts it
	// (a group's own units aren't among them), and every node on the other grids
	std::map<std::pair<const SGround*, bool>, std::vector<float>> allied;
	auto getAllied = [&](const SGround* ground, bool isAmph) -> const std::vector<float>& {
		std::vector<float>& power = allied[{ground, isAmph}];
		if (power.empty()) {
			const CStrategyGrid& grid = *ground->grid;
			power.resize(grid.GetNodeCount(), 0.f);
			for (const SAlly& a : allies) {
				grid.ForEachInBox(a.pos, a.reach.GetMax(), [&](int n) {
					if (a.pos.SqDistance2D(grid.GetNode(n).pos) < SQUARE(a.reach.GetAt(ground->isWater[n] != 0, isAmph))) {
						power[n] += a.power;
					}
				});
			}
		}
		return power;
	};
	std::map<std::pair<const CStrategyGrid*, const CStrategyGrid*>, std::vector<int>> nodeOn;
	auto getNodes = [&nodeOn](const CStrategyGrid* from, const CStrategyGrid* to) -> const std::vector<int>& {
		std::vector<int>& nodes = nodeOn[{from, to}];
		if (nodes.empty()) {
			nodes.resize(from->GetNodeCount());
			for (int n = 0; n < from->GetNodeCount(); ++n) {
				nodes[n] = to->FindNode(from->GetNode(n).pos);
			}
		}
		return nodes;
	};

	std::vector<arrival::SEvent> events;
	for (SGroup& g : groups) {
		if (g.isRunner) {
			continue;
		}
		const CStrategyGrid& grid = *g.ground->grid;
		const std::vector<float>& alliedAt = getAllied(g.ground, g.isAmph);
		std::shared_ptr<std::vector<float>> cost;
		g.lead.assign(grid.GetNodeCount(), NO_LEAD);
		for (int n = 0; n < grid.GetNodeCount(); ++n) {
			if (g.lengths[n] == NO_LENGTH) {
				continue;
			}
			g.lead[n] = CalcLead(g, n, g.lengths[n], alliedAt[n],
					[&](const CStrategyGrid* to) { return getNodes(&grid, to)[n]; }, events);
			if ((g.lead[n] < 0.f) && (cfg.routeCost > 0.f)) {
				if (cost == nullptr) {
					cost = std::make_shared<std::vector<float>>(grid.GetSquareCount(), 0.f);
				}
				const CStrategyGrid::SNode& at = grid.GetNode(n);
				for (int k = 0; k < at.sectorCount; ++k) {
					(*cost)[at.sectors[k]] = cfg.routeCost * std::min(-g.lead[n] / COST_FULL_SEC, 1.f);
				}
			}
		}
		g.cost = cost;
	}
}

float CArrivalMap::GetNodeLead(const SGroup& g, int node) const
{
	if (!g.isRunner) {
		return g.lead.empty() ? NO_LEAD : g.lead[node];
	}
	const float length = GetLengths(g)[node];
	if (length == NO_LENGTH) {
		return NO_LEAD;
	}
	const AIFloat3& pos = g.ground->grid->GetNode(node).pos;
	static std::vector<arrival::SEvent> events;  // main thread, NOTE: micro-opt
	return CalcLead(g, node, length, GetAlliesAt(pos, g.ground->isWater[node] != 0, g.isAmph, &g.own),
			[&pos](const CStrategyGrid* to) { return to->FindNode(pos); }, events);
}

void CArrivalMap::Refresh(int nowFrame)
{
	if (refreshFrame == nowFrame) {
		return;
	}
	refreshFrame = nowFrame;
	const auto& hostiles = circuit->GetMapManager()->GetHostileUnits();
	enemies.erase(std::remove_if(enemies.begin(), enemies.end(), [&hostiles](SEnemy& e) {
		auto it = hostiles.find(e.id);
		if ((it == hostiles.end()) || it->second->IsHidden()) {
			return true;
		}
		e.pos = it->second->GetPos();
		return false;
	}), enemies.end());
}

void CArrivalMap::OnTaskEnd(const IFighterTask* task)
{
	for (SGroup& g : groups) {
		if (g.task == task) {
			g.task = nullptr;
			g.isCounted = false;  // no help for the others: gone, or its units are in the group it merged into
		}
	}
}

const CArrivalMap::SGroup* CArrivalMap::FindGroup(const SWho& who) const
{
	const ICoreUnit::Id commId = (who.comm != nullptr) ? who.comm->GetId() : -1;
	for (const SGroup& g : groups) {
		if ((g.task == who.task) && (g.commId == commId)) {
			return &g;
		}
	}
	return nullptr;
}

float CArrivalMap::GetLengthAt(const SGroup& g, const AIFloat3& pos)
{
	const CStrategyGrid& grid = *g.ground->grid;
	const int node = grid.FindNode(pos);
	if (node < 0) {
		return NO_LENGTH;
	}
	const std::vector<float>& lengths = GetLengths(g);
	if (lengths[node] != NO_LENGTH) {
		return lengths[node];
	}
	float best = NO_LENGTH;
	grid.ForEachNear(node, NEAR_NODE, [&](int n) {
		if (lengths[n] != NO_LENGTH) {
			best = std::min(best, lengths[n] + grid.GetNode(n).pos.distance2D(pos));
		}
	});
	return best;
}

float CArrivalMap::GetWindow(const IFighterTask* task, const AIFloat3& pos, const AIFloat3& F, const SForce& force,
		bool isHeld) const
{
	const SGroup* g = FindGroup(task);
	const float length = (g != nullptr) ? GetLengthAt(*g, F) : NO_LENGTH;
	if (length == NO_LENGTH) {
		return 0.f;
	}
	static SOwn own;  // NOTE: micro-opt
	own.tasks = {task};
	own.isAmph = g->isAmph;
	return GetWindowAt(F, arrival::GetRouteLength(pos.distance2D(F), length, g->pos.distance2D(F)) / g->speed, force, isHeld,
			own);
}

float CArrivalMap::GetWindowAt(const AIFloat3& F, float arrive, const SForce& force, bool isHeld, const SOwn& own,
		const std::vector<ICoreUnit::Id>* leftOut) const
{
	static std::vector<arrival::SEvent> events;  // NOTE: micro-opt
	static std::vector<float> detours;
	events.clear();
	detours.clear();
	const CStrategyGrid* grid = nullptr;
	int node = -1;
	for (const CEnemyRoutes::SBlob& b : routes->GetBlobs()) {  // < 0: no route within the look-ahead
		if (b.grid != grid) {  // one grid's come one after the other
			grid = b.grid;
			node = grid->FindNode(F);
		}
		const float route = (node < 0) ? NO_LENGTH : b.lengths[node];
		detours.push_back((route == NO_LENGTH) ? -1.f : std::max(route - b.pos.distance2D(F), 0.f));
	}
	const bool isWater = circuit->GetThreatMap()->IsWaterAt(F);
	for (const SEnemy& e : enemies) {
		const float dist = e.pos.distance2D(F);
		const float range = e.reach.GetAt(isWater, own.isAmph);
		if ((range <= 0.f) || ((dist > range) && (detours[e.blob] < 0.f))
			|| ((leftOut != nullptr) && (std::find(leftOut->begin(), leftOut->end(), e.id) != leftOut->end())))
		{
			continue;
		}
		const float t = arrival::GetFireTime(dist, dist + std::max(detours[e.blob], 0.f), range, e.speed, delay);
		if (t <= arrive + cfg.look) {
			events.push_back({t, e.power, 0.f});
		}
	}
	const float allied = force.cover + GetAlliesAt(F, isWater, own.isAmph, &own);
	for (const SGroup& g : groups) {
		const bool isOwn = own.tasks.find(g.task) != own.tasks.end();
		const float length = (isOwn || !g.isCounted) ? NO_LENGTH : GetLengthAt(g, F);
		if (length != NO_LENGTH) {
			events.push_back({arrival::GetFireTime(g.pos.distance2D(F), length, g.range, g.speed, 0.f), 0.f,
					CAttackBalance::ALLY_SHARE * g.power});
		}
	}
	std::sort(events.begin(), events.end(), [](const arrival::SEvent& a, const arrival::SEvent& b) { return a.t < b.t; });
	const float time = arrival::FindMatch(events, force.statics + force.air, force.own + CAttackBalance::ALLY_SHARE * allied,
			arrive, circuit->GetMilitaryManager()->GetAttackBalance()->GetLine(
			isHeld ? CAttackBalance::Line::KEEP : CAttackBalance::Line::PICK));
	return (time == arrival::NEVER) ? time : time - arrive;
}

float CArrivalMap::GetAlliesAt(const AIFloat3& pos, bool isWater, bool isAmph, const SOwn* own) const
{
	float power = 0.f;
	for (const SAlly& a : allies) {
		if ((a.pos.SqDistance2D(pos) < SQUARE(a.reach.GetAt(isWater, isAmph)))
			&& ((own == nullptr) || ((own->units.find(a.id) == own->units.end()) && !(own->isNoArty && a.isArty))))
		{
			power += a.power;
		}
	}
	return power;
}

float CArrivalMap::GetLead(const SWho& who, const AIFloat3& pos) const
{
	const SGroup* g = FindGroup(who);
	const int node = (g != nullptr) ? g->ground->grid->FindNode(pos) : -1;
	return (node >= 0) ? GetNodeLead(*g, node) : NO_LEAD;
}

float CArrivalMap::GetLateness(const SWho& who, const AIFloat3& pos) const
{
	const float lead = GetLead(who, pos);
	return (lead == NO_LEAD) ? 0.5f : utils::clamp(0.5f - 0.5f * lead / cfg.look, 0.f, 1.f);
}

float CArrivalMap::GetWalk(const IFighterTask* task, const AIFloat3& from, const AIFloat3& pos) const
{
	const SGroup* g = FindGroup(task);
	const float length = (g != nullptr) ? GetLengthAt(*g, pos) : NO_LENGTH;
	const float dist = from.distance2D(pos);
	return (length == NO_LENGTH) ? dist : arrival::GetRouteLength(dist, length, g->pos.distance2D(pos));
}

CArrivalMap::Side CArrivalMap::GetSide(const SWho& who, const AIFloat3& pos, float slack) const
{
	const float lead = GetLead(who, pos);
	if (lead == NO_LEAD) {
		return (FindGroup(who) == nullptr) ? Side::OURS : Side::UNKNOWN;
	}
	return (lead <= -slack) ? Side::THEIRS : Side::OURS;
}

AIFloat3 CArrivalMap::PreferFirst(const SWho& who, const AIFloat3& pos, const AIFloat3& dangerPos, const AIFloat3& home,
		const AIFloat3& goal, const std::vector<AIFloat3>& friends, bool isHome, const AIFloat3& run) const
{
	constexpr float KEEP_SEC = 2.f;
	constexpr float SAME_DIST = 384.f;  // a route ends this near its goal, and the group there walks on meanwhile
	auto isRun = [&run](const AIFloat3& p) { return utils::is_valid(run) && (p.SqDistance2D(run) < SQUARE(SAME_DIST)); };
	// Back from another run only once it is that much ahead there
	const float slack = isRun(goal) ? KEEP_SEC : (utils::is_valid(run) ? -KEEP_SEC : 0.f);
	AIFloat3 best = goal;
	if (GetSide(who, goal, slack) == Side::OURS) {
		return best;
	}
	const float sqDangerDist = pos.SqDistance2D(dangerPos);
	const float sqHomeDist = pos.SqDistance2D(home);
	float minSqDist = isHome ? std::nextafter(sqHomeDist, std::numeric_limits<float>::max()) : sqHomeDist;
	for (const AIFloat3& p : friends) {
		const float sqDist = pos.SqDistance2D(p);
		if ((sqDist < minSqDist) && (p.SqDistance2D(dangerPos) > sqDangerDist)
			&& (GetSide(who, p, isRun(p) ? KEEP_SEC : 0.f) == Side::OURS))
		{
			minSqDist = sqDist;
			best = p;
		}
	}
	return best;
}

std::shared_ptr<const std::vector<float>> CArrivalMap::GetRouteCost(const IFighterTask* task) const
{
	const SGroup* g = FindGroup(task);
	return (g != nullptr) ? g->cost : nullptr;
}

} // namespace circuit
