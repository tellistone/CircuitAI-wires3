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

CArrivalMap::CArrivalMap(CCircuitAI* circuit, const SConfig& cfg, float delay, int frame)
		: frame(frame)
		, circuit(circuit)
		, cfg(cfg)
		, delay(delay)
		, line(circuit->GetMilitaryManager()->GetAttackBalance()->GetLine(CAttackBalance::Line::PICK))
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
		const CInfluenceMap* inflMap = circuit->GetInflMap();
		for (int n = 0; n < grid->GetNodeCount(); ++n) {
			const AIFloat3& pos = grid->GetNode(n).pos;
			ground.defend.push_back(std::max(inflMap->GetAllyDefendInflAt(pos), 0.f));
			ground.cover.push_back(threatMap->GetDefenceCoverAt(pos));
			ground.isWater.push_back(threatMap->IsWaterAt(pos) ? 1 : 0);
		}
	}
	return &ground;
}

void CArrivalMap::MakeBlobs(float reachSec, CStrategyGrid::SScratch& scratch)
{
	// Per movement type; speed and range are the members' averages by threat. A blob's routes go as far as it walks in
	// reachSec, round our turrets where that is shorter than through them
	std::vector<CEnemyManager::SBlobMember> members;
	std::vector<CEnemyManager::SEnemyBlob> out;
	for (const auto& kv : grounds) {
		members.clear();
		for (size_t i = 0; i < enemies.size(); ++i) {
			if (enemies[i].ground == &kv.second) {
				members.push_back({enemies[i].pos, enemies[i].power, 1.f, static_cast<int>(i)});
			}
		}
		CEnemyManager::MakeBlobs(members, std::numeric_limits<size_t>::max(), out);
		const size_t first = blobs.size();
		for (const CEnemyManager::SEnemyBlob& b : out) {
			blobs.push_back({b.pos, &kv.second, {}, 0.f});
		}
		std::vector<float> ranges(out.size(), 0.f);
		for (const CEnemyManager::SBlobMember& m : members) {
			SEnemy& e = enemies[m.id];
			const float share = (out[m.blob].threat > 0.f) ? m.threat / out[m.blob].threat : 1.f / out[m.blob].count;
			e.blob = first + m.blob;
			blobs[e.blob].speed += share * e.speed;
			ranges[m.blob] += share * e.reach.GetMax();
		}
		CStrategyGrid::SPrice price;
		price.threat = &kv.second.defend;
		for (size_t i = 0; i < out.size(); ++i) {
			SBlob& blob = blobs[first + i];
			price.maxLength = ranges[i] + blob.speed * reachSec;
			kv.first->Run(kv.first->FindNode(blob.pos), price, scratch, blob.map);
		}
	}
}

void CArrivalMap::Build(float groupSec)
{
	const auto startTime = std::chrono::steady_clock::now();
	CStrategyGrid::SScratch scratch;
	// As far as an enemy walks that comes up to look seconds after our groups' routes end
	MakeBlobs(groupSec + cfg.look, scratch);
	for (SGroup& g : groups) {
		RunRoutes(g, groupSec, scratch);
	}
	FillLeads(0);
	ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - startTime).count();
}

void CArrivalMap::AddLate(SGroup&& g)
{
	CStrategyGrid::SScratch scratch;
	RunRoutes(g, 0.f, scratch);
	groups.push_back(std::move(g));
	FillLeads(groups.size() - 1);
}

void CArrivalMap::RunRoutes(SGroup& g, float groupSec, CStrategyGrid::SScratch& scratch)
{
	const CStrategyGrid& grid = *g.ground->grid;
	CStrategyGrid::SPrice price;
	price.threat = g.threat.get();
	price.wall = g.wall;
	if (!g.isRunner) {  // a runner's go everywhere: its spots and home may be across the map
		price.maxLength = groupSec * g.speed;
	}
	grid.Run(grid.FindNode(g.pos), price, scratch, g.lengths);
	g.lead.assign(grid.GetNodeCount(), NO_LEAD);
}

void CArrivalMap::FillLeads(size_t first)
{
	// Every grid's nodes on every other's, for reading a route map made on another movement type's
	std::map<std::pair<const CStrategyGrid*, const CStrategyGrid*>, std::vector<int>> nodeOn;
	auto getNodes = [&nodeOn](const CStrategyGrid* from, const CStrategyGrid* to) -> const std::vector<int>& {
		std::vector<int>& nodes = nodeOn[{from, to}];
		if (nodes.empty()) {
			nodes.resize(from->GetNodeCount());
			for (int n = 0; n < from->GetNodeCount(); ++n) {
				nodes[n] = (from == to) ? n : to->FindNode(from->GetNode(n).pos);
			}
		}
		return nodes;
	};
	std::vector<std::vector<float>> blobLengths(blobs.size());
	for (size_t b = 0; b < blobs.size(); ++b) {
		blobLengths[b].assign(blobs[b].ground->grid->GetNodeCount(), NO_LENGTH);
		for (const std::pair<int, float>& nl : blobs[b].map.nodes) {
			blobLengths[b][nl.first] = nl.second;
		}
	}

	std::vector<arrival::SEvent> events;
	for (size_t i = first; i < groups.size(); ++i) {
		SGroup& g = groups[i];
		const CStrategyGrid& grid = *g.ground->grid;
		// What each blob brings to a fight with it on land and on water: its members that hit there, and their average range
		struct SPart {
			float power = 0.f;
			float range = 0.f;
			const std::vector<int>* nodes;
		};
		std::vector<SPart> parts[2];
		for (int isWater = 0; isWater < 2; ++isWater) {
			parts[isWater].resize(blobs.size());
			for (size_t b = 0; b < blobs.size(); ++b) {
				parts[isWater][b].nodes = &getNodes(&grid, blobs[b].ground->grid.get());
			}
			for (const SEnemy& e : enemies) {
				const float range = e.reach.GetAt(isWater != 0, g.isAmph);
				if ((range > 0.f) && (g.leftOut.find(e.id) == g.leftOut.end())) {
					SPart& p = parts[isWater][e.blob];
					const float power = g.isRaidView ? e.power * e.raidMod : e.power;
					p.power += power;
					p.range += power * (range - p.range) / std::max(p.power, 1e-6f);
				}
			}
		}
		std::vector<std::pair<const SGroup*, const std::vector<int>*>> helpers;
		for (const SGroup& h : groups) {
			if ((&h != &g) && h.isCounted) {
				helpers.emplace_back(&h, &getNodes(&grid, h.ground->grid.get()));
			}
		}
		std::shared_ptr<std::vector<float>> cost;
		for (int n = 0; n < grid.GetNodeCount(); ++n) {
			if (g.lengths[n] == NO_LENGTH) {
				continue;
			}
			g.lead[n] = cfg.look;
			const CStrategyGrid::SNode& node = grid.GetNode(n);
			const bool isWater = g.ground->isWater[n] != 0;
			events.clear();
			for (size_t b = 0; b < blobs.size(); ++b) {
				const SPart& p = parts[isWater][b];
				const float length = ((*p.nodes)[n] < 0) ? NO_LENGTH : blobLengths[b][(*p.nodes)[n]];
				if ((length != NO_LENGTH) && (p.power > 0.f)) {
					events.push_back({arrival::GetFireTime(blobs[b].pos.distance2D(node.pos), length, p.range, blobs[b].speed,
							delay), p.power, 0.f});
				}
			}
			if (events.empty()) {
				continue;
			}
			for (const auto& h : helpers) {
				const float length = ((*h.second)[n] < 0) ? NO_LENGTH : h.first->lengths[(*h.second)[n]];
				if (length != NO_LENGTH) {
					events.push_back({arrival::GetFireTime(h.first->pos.distance2D(node.pos), length, h.first->range,
							h.first->speed, 0.f), 0.f, CAttackBalance::ALLY_SHARE * h.first->power});
				}
			}
			std::sort(events.begin(), events.end(), [](const arrival::SEvent& a, const arrival::SEvent& b) { return a.t < b.t; });
			const float ours = g.power + CAttackBalance::ALLY_SHARE * (g.ground->cover[n]
					+ GetAlliesAt(node.pos, isWater, g.isAmph, &g.own));
			// Matched as it arrives: how long the enemy has been there by then (since it first held that much)
			const float t = g.lengths[n] / g.speed;
			float match = arrival::FindMatch(events, 0.f, ours, t, line);
			if (match <= t) {
				match = arrival::FindMatch(events, 0.f, ours, 0.f, line);
			}
			g.lead[n] = std::min(match - t, cfg.look);
			if ((g.lead[n] < 0.f) && (cfg.routeCost > 0.f) && !g.isRunner) {
				if (cost == nullptr) {
					cost = std::make_shared<std::vector<float>>(grid.GetSquareCount(), 0.f);
				}
				for (int k = 0; k < node.sectorCount; ++k) {
					(*cost)[node.sectors[k]] = cfg.routeCost * std::min(-g.lead[n] / COST_FULL_SEC, 1.f);
				}
			}
		}
		g.cost = cost;
	}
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
	if (g.lengths[node] != NO_LENGTH) {
		return g.lengths[node];
	}
	float best = NO_LENGTH;
	grid.ForEachNear(node, NEAR_NODE, [&](int n) {
		if (g.lengths[n] != NO_LENGTH) {
			best = std::min(best, g.lengths[n] + grid.GetNode(n).pos.distance2D(pos));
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
	for (const SBlob& b : blobs) {  // < 0: no route within the look-ahead
		const float route = b.map.Get(b.ground->grid->FindNode(F));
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
	return ((node >= 0) && !g->lead.empty()) ? g->lead[node] : NO_LEAD;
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
