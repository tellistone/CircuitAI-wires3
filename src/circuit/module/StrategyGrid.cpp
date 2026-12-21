/*
 * StrategyGrid.cpp
 *
 *  Created on: Dec 21, 2026
 *      Author: Claude
 */

#include "module/StrategyGrid.h"
#include "terrain/TerrainData.h"
#include "util/Defines.h"
#include "util/Utils.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace circuit {

using namespace springai;

float CStrategyGrid::SSparse::Get(int node) const
{
	auto it = std::lower_bound(nodes.begin(), nodes.end(), node,
			[](const std::pair<int, float>& a, int n) { return a.first < n; });
	return ((it != nodes.end()) && (it->first == node)) ? it->second : NO_LENGTH;
}

CStrategyGrid::CStrategyGrid(const SAreaData* areaData, int mobileId, int sectorXSize, int sectorZSize,
		int squareSize, int version)
		: mobileId(mobileId)
		, version(version)
		, sectorXSize(sectorXSize)
		, sectorZSize(sectorZSize)
		, squareSize(squareSize)
		, cellXSize((sectorXSize + CELL - 1) / CELL)
		, cellZSize((sectorZSize + CELL - 1) / CELL)
{
	sectorNode.assign(sectorXSize * sectorZSize, -1);
	const STerrainMapMobileType& mt = areaData->mobileType[mobileId];
	auto areaOf = [&](int x, int z) -> const STerrainMapArea* {
		if ((x < 0) || (z < 0) || (x >= sectorXSize) || (z >= sectorZSize)) {
			return nullptr;
		}
		return mt.sector[z * sectorXSize + x].area;
	};
	// Two squares of one area touch: side by side, or corner to corner past a corner square of that area
	auto isTouching = [&](int sa, int sb) {
		const int ax = sa % sectorXSize, az = sa / sectorXSize;
		const int bx = sb % sectorXSize, bz = sb / sectorXSize;
		const int dx = std::abs(ax - bx), dz = std::abs(az - bz);
		if ((dx > 1) || (dz > 1) || (dx + dz == 0)) {
			return false;
		}
		const STerrainMapArea* area = areaOf(ax, az);
		if ((area == nullptr) || (areaOf(bx, bz) != area)) {
			return false;
		}
		return (dx + dz < 2) || (areaOf(ax, bz) == area) || (areaOf(bx, az) == area);
	};

	// Nodes, cell by cell: the parts of each cell's passable squares (union-find over at most 4)
	cellBegin.assign(cellXSize * cellZSize + 1, 0);
	for (int cz = 0; cz < cellZSize; ++cz) {
		for (int cx = 0; cx < cellXSize; ++cx) {
			const int cell = cz * cellXSize + cx;
			cellBegin[cell] = nodes.size();
			std::array<int, CELL * CELL> squares;
			int count = 0;
			for (int z = cz * CELL; z < std::min((cz + 1) * CELL, sectorZSize); ++z) {
				for (int x = cx * CELL; x < std::min((cx + 1) * CELL, sectorXSize); ++x) {
					if (areaOf(x, z) != nullptr) {
						squares[count++] = z * sectorXSize + x;
					}
				}
			}
			std::array<int, CELL * CELL> parent;
			for (int i = 0; i < count; ++i) {
				parent[i] = i;
			}
			auto find = [&parent](int i) {
				while (parent[i] != i) {
					i = parent[i];
				}
				return i;
			};
			for (int i = 0; i < count; ++i) {
				for (int j = i + 1; j < count; ++j) {
					if (isTouching(squares[i], squares[j])) {
						parent[find(j)] = find(i);
					}
				}
			}
			for (int i = 0; i < count; ++i) {
				if (find(i) != i) {
					continue;
				}
				SNode node;
				node.sectorCount = 0;
				node.cell = cell;
				node.edgeBegin = node.edgeEnd = 0;
				AIFloat3 centroid(0.f, 0.f, 0.f);
				for (int j = 0; j < count; ++j) {
					if (find(j) == i) {
						node.sectors[node.sectorCount++] = squares[j];
						centroid += areaData->sector[squares[j]].position;
					}
				}
				centroid /= node.sectorCount;
				float best = std::numeric_limits<float>::max();
				for (int k = 0; k < node.sectorCount; ++k) {
					const AIFloat3& p = areaData->sector[node.sectors[k]].position;
					const float sqDist = p.SqDistance2D(centroid);
					if (sqDist < best) {
						best = sqDist;
						node.pos = p;
					}
					sectorNode[node.sectors[k]] = nodes.size();
				}
				nodes.push_back(node);
			}
		}
	}
	cellBegin.back() = nodes.size();

	// Edges: nodes of neighbouring cells joined by touching squares
	for (int u = 0; u < static_cast<int>(nodes.size()); ++u) {
		SNode& a = nodes[u];
		a.edgeBegin = edges.size();
		const int cx = a.cell % cellXSize, cz = a.cell / cellXSize;
		for (int dz = -1; dz <= 1; ++dz) {
			for (int dx = -1; dx <= 1; ++dx) {
				const int nx = cx + dx, nz = cz + dz;
				if (((dx == 0) && (dz == 0)) || (nx < 0) || (nz < 0) || (nx >= cellXSize) || (nz >= cellZSize)) {
					continue;
				}
				const int ncell = nz * cellXSize + nx;
				for (int v = cellBegin[ncell]; v < cellBegin[ncell + 1]; ++v) {
					const SNode& b = nodes[v];
					bool isJoined = false;
					for (int i = 0; (i < a.sectorCount) && !isJoined; ++i) {
						for (int j = 0; (j < b.sectorCount) && !isJoined; ++j) {
							isJoined = isTouching(a.sectors[i], b.sectors[j]);
						}
					}
					if (isJoined) {
						edges.push_back({v, a.pos.distance2D(b.pos)});
					}
				}
			}
		}
		a.edgeEnd = edges.size();
	}
}

CStrategyGrid::~CStrategyGrid()
{
}

int CStrategyGrid::FindNode(const AIFloat3& pos) const
{
	const int sx = utils::clamp(int(pos.x) / squareSize, 0, sectorXSize - 1);
	const int sz = utils::clamp(int(pos.z) / squareSize, 0, sectorZSize - 1);
	const int node = sectorNode[sz * sectorXSize + sx];
	if (node >= 0) {
		return node;
	}
	// A spot on a cliff or by the shore: the nearest node within 2 cells
	const int cx = sx / CELL, cz = sz / CELL;
	int best = -1;
	float bestSqDist = std::numeric_limits<float>::max();
	for (int z = std::max(cz - 2, 0); z <= std::min(cz + 2, cellZSize - 1); ++z) {
		for (int x = std::max(cx - 2, 0); x <= std::min(cx + 2, cellXSize - 1); ++x) {
			const int cell = z * cellXSize + x;
			for (int n = cellBegin[cell]; n < cellBegin[cell + 1]; ++n) {
				const float sqDist = nodes[n].pos.SqDistance2D(pos);
				if (sqDist < bestSqDist) {
					bestSqDist = sqDist;
					best = n;
				}
			}
		}
	}
	return best;
}

float CStrategyGrid::GetMaxAt(const float* layer, int node) const
{
	const SNode& n = nodes[node];
	float value = layer[n.sectors[0]];
	for (int i = 1; i < n.sectorCount; ++i) {
		value = std::max(value, layer[n.sectors[i]]);
	}
	return value;
}

void CStrategyGrid::ForEachNear(int node, float radius, const std::function<void (int)>& func) const
{
	const AIFloat3& pos = nodes[node].pos;
	const int cx = nodes[node].cell % cellXSize, cz = nodes[node].cell / cellXSize;
	const int ring = int(std::ceil(radius / (CELL * squareSize)));
	const float sqRadius = SQUARE(radius);
	for (int z = std::max(cz - ring, 0); z <= std::min(cz + ring, cellZSize - 1); ++z) {
		for (int x = std::max(cx - ring, 0); x <= std::min(cx + ring, cellXSize - 1); ++x) {
			const int cell = z * cellXSize + x;
			for (int n = cellBegin[cell]; n < cellBegin[cell + 1]; ++n) {
				if (nodes[n].pos.SqDistance2D(pos) <= sqRadius) {
					func(n);
				}
			}
		}
	}
}

void CStrategyGrid::Search(int source, const SPrice& price, SScratch& scratch) const
{
	const int count = nodes.size();
	if (static_cast<int>(scratch.cost.size()) != count) {
		scratch.cost.assign(count, NO_LENGTH);
		scratch.length.assign(count, NO_LENGTH);
	}
	scratch.touched.clear();
	scratch.heap.clear();
	if ((source < 0) || (source >= count)) {
		return;
	}
	auto greater = [](const std::pair<float, int>& a, const std::pair<float, int>& b) { return a.first > b.first; };
	scratch.cost[source] = 0.f;
	scratch.length[source] = 0.f;
	scratch.touched.push_back(source);
	scratch.heap.push_back({0.f, source});
	const bool isWall = (price.wall >= 0.f);
	while (!scratch.heap.empty()) {
		std::pop_heap(scratch.heap.begin(), scratch.heap.end(), greater);
		const std::pair<float, int> top = scratch.heap.back();
		scratch.heap.pop_back();
		const int u = top.second;
		if (top.first > scratch.cost[u]) {
			continue;  // a stale entry
		}
		const SNode& a = nodes[u];
		for (int e = a.edgeBegin; e < a.edgeEnd; ++e) {
			const SEdge& edge = edges[e];
			const int v = edge.to;
			const float length = scratch.length[u] + edge.length;
			if (length > price.maxLength) {
				continue;
			}
			float mod = 1.f;
			if (price.threat != nullptr) {
				const float t = (*price.threat)[v];
				if (isWall && (t > price.wall)) {
					continue;
				}
				mod += (price.wall > 0.f) ? 2.f * t * t / price.wall : 2.f * t;
			}
			const float cost = top.first + edge.length * mod;
			if (cost < scratch.cost[v]) {
				if (scratch.cost[v] == NO_LENGTH) {
					scratch.touched.push_back(v);
				}
				scratch.cost[v] = cost;
				scratch.length[v] = length;
				scratch.heap.push_back({cost, v});
				std::push_heap(scratch.heap.begin(), scratch.heap.end(), greater);
			}
		}
	}
}

void CStrategyGrid::Run(int source, const SPrice& price, SScratch& scratch, std::vector<float>& outLength) const
{
	Search(source, price, scratch);
	outLength.assign(nodes.size(), NO_LENGTH);
	for (int n : scratch.touched) {
		outLength[n] = scratch.length[n];
		scratch.cost[n] = scratch.length[n] = NO_LENGTH;
	}
}

void CStrategyGrid::Run(int source, const SPrice& price, SScratch& scratch, SSparse& outMap) const
{
	Search(source, price, scratch);
	std::sort(scratch.touched.begin(), scratch.touched.end());
	outMap.nodes.clear();
	outMap.nodes.reserve(scratch.touched.size());
	for (int n : scratch.touched) {
		outMap.nodes.push_back({n, scratch.length[n]});
		scratch.cost[n] = scratch.length[n] = NO_LENGTH;
	}
}

} // namespace circuit
