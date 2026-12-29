/*
 * StrategyGrid.h
 *
 *  Created on: Dec 21, 2026
 *      Author: Claude
 */

#ifndef SRC_CIRCUIT_MODULE_STRATEGYGRID_H_
#define SRC_CIRCUIT_MODULE_STRATEGYGRID_H_

#include "AIFloat3.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <utility>
#include <vector>

namespace circuit {

struct SAreaData;

/*
 * The strategic controller's grid (quota.strategy, CStrategy) for one movement type: cells of 2 x 2 path squares
 * (128 elmos), the abstraction step of hierarchical pathfinding (HPA*). A cell's passable squares become one node per
 * part they make inside the cell (squares of one map area that touch side by side, or corner to corner past a passable
 * corner square), so either side of a cliff edge is a node of its own. Two nodes of neighbouring cells are joined if a
 * square of one touches a square of the other the same way, so narrow chokes and cliffs stay as they are.
 * Built on the main thread and read-only after: the controller's jobs read it on the work thread. Shared by the ally
 * team (CAllyTeam::GetStrategyGrids), rebuilt when the type's areas are (STerrainMapMobileType::areaVersion: a
 * terraform changed where it can go)
 */
class CStrategyGrid {
public:
	static constexpr int CELL = 2;  // path squares per cell side
	static constexpr float NO_LENGTH = std::numeric_limits<float>::max();

	struct SNode {
		springai::AIFloat3 pos;  // the part's square nearest its centroid
		std::array<int, CELL * CELL> sectors;
		int sectorCount;
		int cell;
	};
	struct SEdge {
		int to;
		float length;
	};
	// Route lengths from one source, for the nodes it reached (by node)
	struct SSparse {
		std::vector<std::pair<int, float>> nodes;
		float Get(int node) const;  // NO_LENGTH: not reached
	};
	/*
	 * One Dijkstra's terms. The route is the cheapest: each edge costs its length x (1 + the price of the node it
	 * enters), so threat chooses the route and its length gives the time (threat is a price, not a slowdown, as in
	 * CTravelMap). Price: 2 x threat, as the pathfinder's threat cost; with a wall, 2 x threat^2 / wall (light threat
	 * costs less, threat at the wall the same: the attack routes' dynamic cost). Nodes over the wall aren't entered
	 */
	struct SPrice {
		const std::vector<float>* threat = nullptr;  // per node; nullptr: length only
		float wall = -1.f;  // < 0: none
		float maxLength = NO_LENGTH;  // nodes past this length aren't reached
	};
	// Scratch for Run, kept between runs (one per thread)
	struct SScratch {
		struct SEntry {
			float cost;
			int node;
			int next;  // in its bucket, -1: the last
		};
		std::vector<float> cost;  // per node, NO_LENGTH between runs
		std::vector<float> length;  // for the sparse Run, NO_LENGTH between runs
		std::vector<int> touched;
		std::vector<int> buckets;  // each one's first entry, -1: empty (as between runs)
		std::vector<SEntry> entries;
		std::vector<std::pair<float, int>> heap;  // cost, node
	};

	CStrategyGrid(const SAreaData* areaData, int mobileId, int sectorXSize, int sectorZSize, int squareSize,
			int version);
	~CStrategyGrid();

	int GetVersion() const { return version; }
	int GetNodeCount() const { return static_cast<int>(nodes.size()); }
	const SNode& GetNode(int node) const { return nodes[node]; }
	const SEdge& GetEdge(int edge) const { return edges[edge]; }
	int GetEdgeBegin(int node) const { return edgeBegin[node]; }  // a node's edges: its begin .. the next node's
	int GetSquareCount() const { return static_cast<int>(sectorNode.size()); }  // path squares on the map
	int GetCellXSize() const { return cellXSize; }
	int GetCellZSize() const { return cellZSize; }
	int GetCellBegin(int cell) const { return cellBegin[cell]; }  // a cell's nodes: its begin .. the next cell's
	float GetCellSize() const { return CELL * squareSize; }  // elmos
	// The node of pos's path square, else the nearest within 2 cells; -1: none
	int FindNode(const springai::AIFloat3& pos) const;
	// A per-square layer's highest value over the node's squares
	float GetMaxAt(const float* layer, int node) const;
	// Every node within radius of node's position, itself included
	void ForEachNear(int node, float radius, const std::function<void (int)>& func) const;
	// Every node of the cells the square of side 2 x radius round pos touches: at least those within radius of it
	template<typename F> void ForEachInBox(const springai::AIFloat3& pos, float radius, F&& func) const;

	void Run(int source, const SPrice& price, SScratch& scratch, std::vector<float>& outLength) const;  // dense
	void Run(int source, const SPrice& price, SScratch& scratch, SSparse& outMap) const;

private:
	// Fills length (NO_LENGTH before) at the nodes it reaches, which are then in the scratch's touched
	void Search(int source, const SPrice& price, SScratch& scratch, std::vector<float>& length) const;

	int version;
	int sectorXSize;
	int sectorZSize;
	int squareSize;  // elmos per path square
	int cellXSize;
	int cellZSize;
	std::vector<SNode> nodes;
	std::vector<SEdge> edges;  // node by node
	std::vector<int> edgeBegin;  // per node, its first edge; nodes + 1
	std::vector<int> sectorNode;  // per path square: its node, -1: impassable
	std::vector<int> cellBegin;  // per cell, its first node (nodes are made cell by cell); cellXSize x cellZSize + 1
	float bucketSize;  // of a search's queue: no edge is shorter
};

template<typename F>
void CStrategyGrid::ForEachInBox(const springai::AIFloat3& pos, float radius, F&& func) const
{
	const float cellSize = GetCellSize();
	const int minX = std::max(static_cast<int>(std::floor((pos.x - radius) / cellSize)), 0);
	const int minZ = std::max(static_cast<int>(std::floor((pos.z - radius) / cellSize)), 0);
	const int maxX = std::min(static_cast<int>(std::floor((pos.x + radius) / cellSize)), cellXSize - 1);
	const int maxZ = std::min(static_cast<int>(std::floor((pos.z + radius) / cellSize)), cellZSize - 1);
	for (int z = minZ; (z <= maxZ) && (minX <= maxX); ++z) {
		const int end = cellBegin[z * cellXSize + maxX + 1];
		for (int n = cellBegin[z * cellXSize + minX]; n < end; ++n) {
			func(n);
		}
	}
}

} // namespace circuit

#endif // SRC_CIRCUIT_MODULE_STRATEGYGRID_H_
