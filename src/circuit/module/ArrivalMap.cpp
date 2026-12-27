/*
 * ArrivalMap.cpp
 *
 *  Created on: Dec 26, 2026
 *      Author: Claude
 */

#include "module/ArrivalMap.h"
#include "map/MapManager.h"
#include "module/AttackBalance.h"
#include "unit/enemy/EnemyUnit.h"
#include "CircuitAI.h"
#include "util/Utils.h"

#include <algorithm>

namespace circuit {

using namespace springai;

static constexpr float NO_LENGTH = CStrategyGrid::NO_LENGTH;
// A target route pays route_cost in full where the enemy is this many seconds ahead, less where it is closer
static constexpr float COST_FULL_SEC = 10.f;
static constexpr float NEAR_NODE = 192.f;  // a spot whose own node wasn't reached takes one this near

float CArrivalMap::SReach::At(bool isWater, bool isAmph) const
{
	return CAttackBalance::GetRangeAt(land, water, isWater, isAmph);
}

CArrivalMap::CArrivalMap(const SConfig& cfg, float delay, float line)
		: cfg(cfg)
		, delay(delay)
		, line(line)
{
}

CArrivalMap::~CArrivalMap()
{
}

void CArrivalMap::Build(int squareCount)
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
		blobLengths[b].assign(blobs[b].grid->GetNodeCount(), NO_LENGTH);
		for (const std::pair<int, float>& nl : blobs[b].map.nodes) {
			blobLengths[b][nl.first] = nl.second;
		}
	}

	struct SStep {
		float t;
		float enemy;
		float ours;
		int group;  // whose, -1: the enemy's
	};
	std::vector<SStep> steps;
	std::vector<arrival::SEvent> events;
	std::vector<const CStrategyGrid*> grids;
	for (SGroup& g : groups) {
		g.lead.assign(g.grid->GetNodeCount(), NO_LEAD);
		if (std::find(grids.begin(), grids.end(), g.grid.get()) == grids.end()) {
			grids.push_back(g.grid.get());
		}
	}
	for (const CStrategyGrid* grid : grids) {
		std::vector<const std::vector<int>*> blobNodes;
		for (const SBlob& b : blobs) {
			blobNodes.push_back(&getNodes(grid, b.grid.get()));
		}
		std::vector<const std::vector<int>*> groupNodes;
		for (const SGroup& g : groups) {
			groupNodes.push_back(&getNodes(grid, g.grid.get()));
		}
		std::vector<const SGroup*> onGrid;
		for (const SGroup& g : groups) {
			if (g.grid.get() == grid) {
				onGrid.push_back(&g);
			}
		}
		const bool isAmph = onGrid.front()->isAmph;  // one movement type: they all are, or none is
		const auto git = grounds.find(grid);
		// What each blob brings to a fight on land and on water: its members that hit there, by their average range
		struct SForce {
			float power = 0.f;
			float range = 0.f;
		};
		std::vector<SForce> forces[2];
		for (int isWater = 0; isWater < 2; ++isWater) {
			forces[isWater].resize(blobs.size());
			for (const SEnemy& e : enemies) {
				const float range = e.reach.At(isWater != 0, isAmph);
				if (range > 0.f) {
					SForce& f = forces[isWater][e.blob];
					f.power += e.power;
					f.range += e.power * (range - f.range) / std::max(f.power, 1e-6f);
				}
			}
		}
		for (int n = 0; n < grid->GetNodeCount(); ++n) {
			if (std::none_of(onGrid.begin(), onGrid.end(), [n](const SGroup* g) { return g->lengths[n] != NO_LENGTH; })) {
				continue;  // none of them gets here
			}
			const AIFloat3& pos = grid->GetNode(n).pos;
			const bool isWater = (git != grounds.end()) && (git->second.isWater[n] != 0);
			steps.clear();
			for (size_t b = 0; b < blobs.size(); ++b) {
				const int node = (*blobNodes[b])[n];
				const float length = (node < 0) ? NO_LENGTH : blobLengths[b][node];
				const SForce& f = forces[isWater][b];
				if ((length != NO_LENGTH) && (f.power > 0.f)) {
					steps.push_back({arrival::GetFireTime(blobs[b].pos.distance2D(pos), length, f.range, blobs[b].speed, delay),
							f.power, 0.f, -1});
				}
			}
			const bool isEnemy = !steps.empty();
			for (size_t i = 0; i < groups.size(); ++i) {
				const SGroup& g = groups[i];
				const int node = (*groupNodes[i])[n];
				const float length = (!isEnemy || !g.isCounted || (node < 0)) ? NO_LENGTH : g.lengths[node];
				if (length != NO_LENGTH) {
					steps.push_back({arrival::GetFireTime(g.pos.distance2D(pos), length, g.range, g.speed, 0.f), 0.f,
							CAttackBalance::ALLY_SHARE * g.power, static_cast<int>(i)});
				}
			}
			std::sort(steps.begin(), steps.end(), [](const SStep& a, const SStep& b) { return a.t < b.t; });
			float allied = (git != grounds.end()) ? git->second.cover[n] : 0.f;
			if (isEnemy) {
				for (const SAlly& a : allies) {  // where they stand, as in GetWindow
					if (a.pos.SqDistance2D(pos) < SQUARE(a.reach.At(isWater, isAmph))) {
						allied += a.power;
					}
				}
			}
			const float covered = CAttackBalance::ALLY_SHARE * allied;
			for (size_t i = 0; i < groups.size(); ++i) {
				SGroup& g = groups[i];
				if ((g.grid.get() != grid) || (g.lengths[n] == NO_LENGTH)) {
					continue;
				}
				const float t = g.lengths[n] / g.speed;
				if (!isEnemy) {
					g.lead[n] = cfg.look;
					continue;
				}
				events.clear();
				for (const SStep& s : steps) {
					if (s.group != static_cast<int>(i)) {
						events.push_back({s.t, s.enemy, s.ours});
					}
				}
				// Matched as it arrives: how long the enemy has been there by then (since it first held that much)
				arrival::SMatch m = arrival::FindMatch(events, 0.f, g.power + covered, t, line);
				if (m.time <= t) {
					m = arrival::FindMatch(events, 0.f, g.power + covered, 0.f, line);
				}
				g.lead[n] = (m.time == arrival::NEVER) ? cfg.look : std::min(m.time - t, cfg.look);
			}
		}
	}

	if (cfg.routeCost > 0.f) {
		for (SGroup& g : groups) {
			std::shared_ptr<std::vector<float>> cost;
			for (int n = 0; n < g.grid->GetNodeCount(); ++n) {
				if ((g.lead[n] == NO_LEAD) || (g.lead[n] >= 0.f)) {
					continue;
				}
				if (cost == nullptr) {
					cost = std::make_shared<std::vector<float>>(squareCount, 0.f);
				}
				const CStrategyGrid::SNode& node = g.grid->GetNode(n);
				for (int i = 0; i < node.sectorCount; ++i) {
					(*cost)[node.sectors[i]] = cfg.routeCost * std::min(-g.lead[n] / COST_FULL_SEC, 1.f);
				}
			}
			g.cost = cost;
		}
	}
}

void CArrivalMap::Refresh(CCircuitAI* circuit, int nowFrame)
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

const CArrivalMap::SGroup* CArrivalMap::FindGroup(const IFighterTask* task) const
{
	for (const SGroup& g : groups) {
		if (g.task == task) {
			return &g;
		}
	}
	return nullptr;
}

float CArrivalMap::GetLengthAt(const SGroup& g, const AIFloat3& pos)
{
	const int node = g.grid->FindNode(pos);
	if (node < 0) {
		return NO_LENGTH;
	}
	if (g.lengths[node] != NO_LENGTH) {
		return g.lengths[node];
	}
	float best = NO_LENGTH;
	g.grid->ForEachNear(node, NEAR_NODE, [&](int n) {
		if (g.lengths[n] != NO_LENGTH) {
			best = std::min(best, g.lengths[n] + g.grid->GetNode(n).pos.distance2D(pos));
		}
	});
	return best;
}

CArrivalMap::SWindow CArrivalMap::GetWindow(const IFighterTask* task, const AIFloat3& pos, const AIFloat3& F, bool isWater,
		float power, float enemy0, float cover0, float line) const
{
	const SGroup* own = FindGroup(task);
	const float length = (own != nullptr) ? GetLengthAt(*own, F) : NO_LENGTH;
	if (length == NO_LENGTH) {
		return SWindow();
	}
	static SOwn self;  // NOTE: micro-opt
	self.tasks = {task};
	self.isAmph = own->isAmph;
	return GetWindowAt(F, isWater, arrival::GetRouteLength(pos.distance2D(F), length, own->pos.distance2D(F)) / own->speed, power,
			enemy0, cover0, line, self);
}

CArrivalMap::SWindow CArrivalMap::GetWindowAt(const AIFloat3& F, bool isWater, float arrive, float power, float enemy0,
		float cover0, float line, const SOwn& own, const std::vector<ICoreUnit::Id>* leftOut) const
{
	SWindow w;
	w.arrive = arrive;

	static std::vector<arrival::SEvent> events;  // NOTE: micro-opt
	static std::vector<float> detours;
	events.clear();
	detours.clear();
	for (const SBlob& b : blobs) {  // < 0: no route within the look-ahead
		const float route = b.map.Get(b.grid->FindNode(F));
		detours.push_back((route == NO_LENGTH) ? -1.f : std::max(route - b.pos.distance2D(F), 0.f));
	}
	for (const SEnemy& e : enemies) {
		const float dist = e.pos.distance2D(F);
		const float range = e.reach.At(isWater, own.isAmph);
		if ((range <= 0.f) || ((dist > range) && (detours[e.blob] < 0.f))
			|| ((leftOut != nullptr) && (std::find(leftOut->begin(), leftOut->end(), e.id) != leftOut->end())))
		{
			continue;
		}
		const float t = arrival::GetFireTime(dist, dist + std::max(detours[e.blob], 0.f), range, e.speed, delay);
		if (t <= w.arrive + cfg.look) {
			events.push_back({t, e.power, 0.f});
		}
	}
	float allied = cover0;
	for (const SAlly& a : allies) {
		if ((a.pos.SqDistance2D(F) < SQUARE(a.reach.At(isWater, own.isAmph))) && (own.units.find(a.id) == own.units.end())) {
			allied += a.power;
		}
	}
	for (const SGroup& g : groups) {
		const bool isOwn = own.tasks.find(g.task) != own.tasks.end();
		const float l = (isOwn || !g.isCounted) ? NO_LENGTH : GetLengthAt(g, F);
		if (l != NO_LENGTH) {
			events.push_back({arrival::GetFireTime(g.pos.distance2D(F), l, g.range, g.speed, 0.f), 0.f,
					CAttackBalance::ALLY_SHARE * g.power});
		}
	}
	std::sort(events.begin(), events.end(), [](const arrival::SEvent& a, const arrival::SEvent& b) { return a.t < b.t; });
	const arrival::SMatch m = arrival::FindMatch(events, enemy0, power + CAttackBalance::ALLY_SHARE * allied, w.arrive, line);
	w.window = (m.time == arrival::NEVER) ? arrival::NEVER : m.time - w.arrive;
	w.enemy = m.enemy;
	w.ours = m.ours;
	return w;
}

float CArrivalMap::GetLead(const IFighterTask* task, const AIFloat3& pos) const
{
	const SGroup* g = FindGroup(task);
	const int node = (g != nullptr) ? g->grid->FindNode(pos) : -1;
	return ((node >= 0) && !g->lead.empty()) ? g->lead[node] : NO_LEAD;
}

bool CArrivalMap::IsReached(const IFighterTask* task, const AIFloat3& pos) const
{
	return (FindGroup(task) == nullptr) || (GetLead(task, pos) != NO_LEAD);
}

std::shared_ptr<const std::vector<float>> CArrivalMap::GetRouteCost(const IFighterTask* task) const
{
	const SGroup* g = FindGroup(task);
	return (g != nullptr) ? g->cost : nullptr;
}

} // namespace circuit
