/*
 * FootprintGrid.cpp
 *
 *  Created on: Dec 13, 2026
 *      Author: Claude
 */

#include "terrain/FootprintGrid.h"
#include "terrain/TerrainData.h"
#include "terrain/TerrainManager.h"
#include "unit/ally/AllyUnit.h"
#include "unit/enemy/EnemyUnit.h"
#include "unit/CircuitDef.h"
#include "CircuitAI.h"
#include "util/Utils.h"

#include "Unit.h"
#include "UnitDef.h"

#include <algorithm>
#include <cmath>

namespace circuit {

using namespace springai;

// The engine's YARDMAP_BLOCKED (yardmap 'o' and 'g'): walked through by nothing
static constexpr short YARDMAP_SOLID = 0xFF & ~(8 | 64 | 16);

CFootprintGrid::CFootprintGrid(CCircuitAI* circuit)
		: circuit(circuit)
		, refreshFrame(-REFRESH_FRAMES)
		, heightMap(nullptr)
		, slopeMap(nullptr)
		, isWaterHarmful(false)
		, isWaterAVoid(false)
{
	width = std::max(CTerrainManager::GetTerrainWidth() / CELL, 1);
	height = std::max(CTerrainManager::GetTerrainHeight() / CELL, 1);
	solid.assign(width * height, 0);
	terra.assign(width * height, 0);
	CCircuitDef* tdef = circuit->GetCircuitDef("terraunit");
	terraDefId = (tdef != nullptr) ? tdef->GetId() : -1;
}

CFootprintGrid::~CFootprintGrid()
{
}

bool CFootprintGrid::IsTerrainPassable(int x, int z, const STerrainMapMobileType* mt) const
{
	// CTerrainData's sector rule, for one cell: its slope, and the lowest and highest of its 4 height squares
	const int hw = width * 2;  // height squares a row
	const int sx = x * 2;
	const int sz = z * 2;
	const size_t i0 = sz * hw + sx;
	if ((heightMap == nullptr) || (slopeMap == nullptr) || (i0 + hw + 1 >= heightMap->size())
		|| ((size_t)(z * width + x) >= slopeMap->size()))
	{
		return true;  // not read yet, or off the map: open
	}
	const FloatVec& hm = *heightMap;
	const float h0 = hm[i0];
	const float h1 = hm[i0 + 1];
	const float h2 = hm[i0 + hw];
	const float h3 = hm[i0 + hw + 1];
	const float minE = std::min(std::min(h0, h1), std::min(h2, h3));
	const float maxE = std::max(std::max(h0, h1), std::max(h2, h3));
	const float slope = (*slopeMap)[z * width + x];
	if (mt->canHover && (mt->maxElevation >= maxE) && !isWaterAVoid && ((maxE <= 0.f) || (mt->maxSlope >= slope))) {
		return true;
	}
	if (mt->canFloat && (mt->maxElevation >= maxE) && !isWaterHarmful && ((maxE <= 0.f) || (mt->maxSlope >= slope))) {
		return true;
	}
	return (mt->maxSlope >= slope) && (mt->minElevation <= minE) && (mt->maxElevation >= maxE)
			&& (!isWaterHarmful || (minE >= 0.f));
}

float CFootprintGrid::GetClimb(int x, int z, int nx, int nz, const STerrainMapMobileType* mt) const
{
	const size_t from = (z * 2 + 1) * (width * 2) + x * 2 + 1;  // the height square past the cell's middle
	const size_t to = (nz * 2 + 1) * (width * 2) + nx * 2 + 1;
	const size_t cell = nz * width + nx;
	if ((heightMap == nullptr) || (slopeMap == nullptr) || (std::max(from, to) >= heightMap->size())
		|| (cell >= slopeMap->size()))
	{
		return 0.f;
	}
	const float up = (*heightMap)[to] - (*heightMap)[from];
	if ((up <= 0.f) || (((*heightMap)[to] < 0.f) && (mt->canHover || mt->canFloat))) {
		return 0.f;  // down or level; on the water, not its bed
	}
	const float rise = up / (CELL * std::sqrt((float)(SQUARE(nx - x) + SQUARE(nz - z))));
	const float slope = (*slopeMap)[cell];  // 1 - the normal's y
	const float normal = 1.f - slope;
	const float steepest = std::sqrt(std::max(0.f, 1.f - normal * normal)) / std::max(normal, 0.01f);
	return (steepest > 0.f) ? slope * std::min(rise / steepest, 1.f) : 0.f;
}

const std::vector<short>& CFootprintGrid::GetYardMap(CCircuitDef* cdef, int facing)
{
	const int key = cdef->GetId() * 4 + (facing & 3);
	auto it = yardMaps.find(key);
	if (it == yardMaps.end()) {
		it = yardMaps.emplace(key, cdef->GetDef()->GetYardMap(facing & 3)).first;
	}
	return it->second;
}

void CFootprintGrid::Stamp(CCircuitDef* cdef, const AIFloat3& pos, int facing)
{
	// The engine's yardmap for this facing (rotated: a row is the footprint's x extent), centred on pos
	const std::vector<short>& yard = GetYardMap(cdef, facing);
	const bool isTurned = (facing & 1) != 0;
	const int fx = isTurned ? cdef->GetDef()->GetZSize() : cdef->GetDef()->GetXSize();
	const int fz = isTurned ? cdef->GetDef()->GetXSize() : cdef->GetDef()->GetZSize();
	if ((fx <= 0) || (fz <= 0) || ((int)yard.size() < fx * fz)) {
		return;  // no yardmap: nothing known to be solid
	}
	const int x0 = (int)std::round(pos.x / SQUARE_SIZE - fx * 0.5f);
	const int z0 = (int)std::round(pos.z / SQUARE_SIZE - fz * 0.5f);
	const int sqW = width * 2;
	const int sqH = height * 2;
	for (int z = 0; z < fz; ++z) {
		const int sz = z0 + z;
		if ((sz < 0) || (sz >= sqH)) {
			continue;
		}
		for (int x = 0; x < fx; ++x) {
			const int sx = x0 + x;
			if ((sx < 0) || (sx >= sqW) || (yard[z * fx + x] != YARDMAP_SOLID)) {
				continue;
			}
			uint8_t& c = solid[(sz / 2) * width + sx / 2];
			c = std::min<uint8_t>(c + 1, 4);
		}
	}
}

void CFootprintGrid::MarkTerra(const AIFloat3& pos)
{
	const int r = (int)(TERRA_RADIUS / CELL) + 1;
	int cx, cz;
	PosToCell(pos, cx, cz);
	for (int z = std::max(cz - r, 0); z <= std::min(cz + r, height - 1); ++z) {
		for (int x = std::max(cx - r, 0); x <= std::min(cx + r, width - 1); ++x) {
			terra[z * width + x] = 1;
		}
	}
}

void CFootprintGrid::Refresh(int frame)
{
	// The terrain manager's maps, for this use: its area data is swapped after each update, so no pointer is kept
	// past the caller's frame
	CTerrainManager* terrainMgr = circuit->GetTerrainManager();
	heightMap = &terrainMgr->GetAreaData()->heightMap;
	slopeMap = &terrainMgr->GetSlopeMap();
	isWaterHarmful = terrainMgr->IsWaterHarmful();
	isWaterAVoid = terrainMgr->IsWaterAVoid();
	if (frame < refreshFrame + REFRESH_FRAMES) {
		return;
	}
	refreshFrame = frame;

	std::fill(solid.begin(), solid.end(), 0);
	std::fill(terra.begin(), terra.end(), 0);

	// Ours and our allies' (finished or not)
	circuit->UpdateFriendlyUnits();
	std::erase_if(terraSeen, [frame](const auto& kv) { return frame >= kv.second.second + TERRA_FRAMES; });
	for (auto& kv : circuit->GetFriendlyUnits()) {
		CAllyUnit* ally = kv.second;
		CCircuitDef* cdef = ally->GetCircuitDef();
		if (cdef == nullptr) {
			continue;
		}
		if (cdef->GetId() == terraDefId) {
			terraSeen[kv.first] = {ally->GetPos(frame), frame};
			continue;
		}
		if (cdef->IsMobile()) {
			continue;
		}
		auto it = facings.find(kv.first);
		if (it == facings.end()) {
			it = facings.emplace(kv.first, ally->GetUnit()->GetBuildingFacing()).first;
		}
		Stamp(cdef, ally->GetPos(frame), it->second);
	}
	// Ids are reused: forget the gone ones' facings every refresh
	std::erase_if(facings, [this](const auto& kv) { return circuit->GetFriendlyUnits().count(kv.first) == 0; });

	// Enemy statics in LOS, or seen there in the last ENEMY_STATIC_FRAMES; enemy terraform units in LOS
	for (auto& kv : circuit->GetEnemyInfos()) {
		CEnemyInfo* enemy = kv.second;
		CCircuitDef* edef = enemy->GetCircuitDef();
		if ((edef == nullptr) || !enemy->IsInLOS()) {
			continue;
		}
		if (edef->GetId() == terraDefId) {
			terraSeen[kv.first] = {enemy->GetPos(), frame};
			continue;
		}
		if (edef->IsMobile()) {
			continue;
		}
		auto it = enemyStatics.find(kv.first);
		if ((it == enemyStatics.end()) || (it->second.cdef != edef)) {  // ids are reused
			const int facing = enemy->GetUnit()->GetBuildingFacing();
			it = enemyStatics.insert_or_assign(kv.first, SSeenStatic{edef, enemy->GetPos(), facing, frame}).first;
		}
		it->second.pos = enemy->GetPos();
		it->second.frame = frame;
	}
	const auto& enemies = circuit->GetEnemyInfos();
	std::erase_if(enemyStatics, [&enemies, frame](const auto& kv) {
		return (frame >= kv.second.frame + ENEMY_STATIC_FRAMES) || (enemies.find(kv.first) == enemies.end());
	});
	for (const auto& kv : enemyStatics) {
		Stamp(kv.second.cdef, kv.second.pos, kv.second.facing);
	}

	for (const auto& kv : terraSeen) {
		MarkTerra(kv.second.first);
	}
}

} // namespace circuit
