/*
 * FootprintGrid.h
 *
 *  quota.flee_reach: a 16-elmo grid of where units can walk, for one enemy's route to us (a lower bound: anything in
 *  doubt counts as open) and for our own way out (the cone)
 *
 *  Created on: Dec 13, 2026
 *      Author: Claude
 */

#ifndef SRC_CIRCUIT_TERRAIN_FOOTPRINTGRID_H_
#define SRC_CIRCUIT_TERRAIN_FOOTPRINTGRID_H_

#include "unit/CoreUnit.h"
#include "util/Defines.h"

#include "AIFloat3.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <unordered_map>
#include <vector>

namespace circuit {

class CCircuitAI;
class CCircuitDef;
struct STerrainMapMobileType;

/*
 * Structures: the solid yardmap cells (yardmap 'o' and 'g'; factory yards 'c', 'u', 'e', 'y' are walked through) of
 * ours and our allies', finished or not, and of enemy statics while in LOS or seen in the last 30 s. A grid cell is
 * solid only when all four of its 8-elmo squares are. Rebuilt on demand, at most every REFRESH_FRAMES.
 * Terrain: slope and depth for a movement type, the sector rule of CTerrainData per cell, from the terrain manager's
 * height and slope maps (no copies: refreshed by its area updates). Near a terraform unit seen in the last 10 s the
 * terrain may have changed since: an enemy may cross there, we may not
 */
class CFootprintGrid {
public:
	static constexpr int CELL = SQUARE_SIZE * 2;  // elmos a side
	static constexpr int REFRESH_FRAMES = FRAMES_PER_SEC / 2;
	static constexpr int ENEMY_STATIC_FRAMES = FRAMES_PER_SEC * 30;
	static constexpr int TERRA_FRAMES = FRAMES_PER_SEC * 10;
	static constexpr float TERRA_RADIUS = 2 * 64.f;  // two threat cells around a terraform unit

	CFootprintGrid(CCircuitAI* circuit);
	~CFootprintGrid();

	// Call before each use (it takes the terrain maps as they are now); structures again if older than REFRESH_FRAMES
	void Refresh(int frame);
	int GetWidth() const { return width; }
	int GetHeight() const { return height; }
	void PosToCell(const springai::AIFloat3& p, int& x, int& z) const {
		x = std::min(std::max((int)p.x / CELL, 0), width - 1);
		z = std::min(std::max((int)p.z / CELL, 0), height - 1);
	}
	bool IsSolid(int x, int z) const { return solid[z * width + x] >= 4; }
	bool IsNearTerraform(int x, int z) const { return terra[z * width + x] != 0; }
	// Slope and depth only
	bool IsTerrainPassable(int x, int z, const STerrainMapMobileType* mt) const;
	// An enemy's route (errs open): no solid structure; terrain passable or near a terraform
	bool IsEnemyPassable(int x, int z, const STerrainMapMobileType* mt) const {
		return !IsSolid(x, z) && ((mt == nullptr) || IsTerrainPassable(x, z, mt) || IsNearTerraform(x, z));
	}
	// Our way out (errs closed): no solid structure, terrain passable, not near a terraform
	bool IsOwnPassable(int x, int z, const STerrainMapMobileType* mt) const {
		return !IsSolid(x, z) && ((mt == nullptr) || (IsTerrainPassable(x, z, mt) && !IsNearTerraform(x, z)));
	}

	// The engine's slope of cell (nx, nz) as far as the step there from its neighbour (x, z) climbs it: 0 down or level
	// (a step is slope x MoveData's slope mod longer in time: CMoveMath::GroundSpeedMod), or afloat
	float GetClimb(int x, int z, int nx, int nz, const STerrainMapMobileType* mt) const;

private:
	void Stamp(CCircuitDef* cdef, const springai::AIFloat3& pos, int facing);
	void MarkTerra(const springai::AIFloat3& pos);
	const std::vector<short>& GetYardMap(CCircuitDef* cdef, int facing);

	CCircuitAI* circuit;
	int width, height;  // cells
	int refreshFrame;
	std::vector<uint8_t> solid;  // solid 8-elmo squares in the cell (4: the cell is solid)
	std::vector<uint8_t> terra;
	const FloatVec* heightMap;  // 8-elmo squares; the terrain manager's, set by Refresh for this use only
	const FloatVec* slopeMap;  // 16-elmo cells; likewise
	bool isWaterHarmful;
	bool isWaterAVoid;
	std::map<int, std::vector<short>> yardMaps;  // def id x 4 + facing
	struct SSeenStatic {
		CCircuitDef* cdef;
		springai::AIFloat3 pos;
		int facing;
		int frame;
	};
	std::unordered_map<ICoreUnit::Id, SSeenStatic> enemyStatics;
	std::unordered_map<ICoreUnit::Id, int> facings;  // ours and allies' (it never changes)
	std::unordered_map<ICoreUnit::Id, std::pair<springai::AIFloat3, int>> terraSeen;  // terraform units, last seen
	int terraDefId;
};

} // namespace circuit

#endif // SRC_CIRCUIT_TERRAIN_FOOTPRINTGRID_H_
