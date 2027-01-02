/*
 * TerrainManager.h
 *
 *  Created on: Dec 6, 2014
 *      Author: rlcevg
 */

#ifndef SRC_CIRCUIT_TERRAIN_TERRAINMANAGER_H_
#define SRC_CIRCUIT_TERRAIN_TERRAINMANAGER_H_

#include "terrain/BlockingMap.h"
#include "unit/CoreUnit.h"
#include "unit/CircuitDef.h"

#include "AIFloat3.h"

#include <unordered_map>
#include <deque>
#include <functional>

namespace circuit {

class CCircuitAI;
class IBlockMask;
class CCircuitUnit;
struct STerrainMapArea;
struct STerrainMapMobileType;
struct STerrainMapImmobileType;
struct STerrainMapAreaSector;
struct STerrainMapSector;
struct SAreaData;

class CTerrainManager {  // <=> RAI's cBuilderPlacement
public:
	using TerrainPredicate = std::function<bool (const springai::AIFloat3& p)>;

	CTerrainManager(CCircuitAI* circuit, CTerrainData* terrainData);
	virtual ~CTerrainManager();
private:
	CCircuitAI* circuit;
	void ReadConfig();
	float spiderHighGround = 0.f;  // behaviour.json "spider_high_ground"

public:
	// behaviour.json "spider_high_ground" for a unit of this type (CCircuitDef::IsHighGround: all-terrain, not
	// amphibious, not a suicide unit), else 0: its ridge discount on routes (CPathFinder::FillMapData) and
	// firing spots (IFighterTask::FindFireSpot)
	float GetHighGround(const CCircuitDef* cdef) const { return cdef->IsHighGround() ? spiderHighGround : 0.f; }
	float GetRidgeShare(const springai::AIFloat3& pos) const;  // STerrainMapSector::GetRidgeShare at pos
	// The crest of pos's sector if that is a ridge (prominence > 0) rising at least 8 elmos above the centre and not
	// under one of our structures, else pos
	springai::AIFloat3 GetCrestPos(const springai::AIFloat3& pos) const;

public:
	static inline int GetTerrainWidth() { return springai::AIFloat3::maxxpos; }
	static inline int GetTerrainHeight() { return springai::AIFloat3::maxzpos; }
	static inline int GetTerrainDiagonal() {
		return sqrtf(SQUARE(springai::AIFloat3::maxxpos) + SQUARE(springai::AIFloat3::maxzpos));
	}
	static inline springai::AIFloat3 GetTerrainCenter() {
		return springai::AIFloat3(GetTerrainWidth() / 2, 0, GetTerrainHeight() / 2);
	}

public:
	void Init();
	void AddBlocker(CCircuitDef* cdef, const springai::AIFloat3& pos, int facing);
	void DelBlocker(CCircuitDef* cdef, const springai::AIFloat3& pos, int facing);
	// choke.enable: blocking map cells kept free of buildings but mexes (CChokeDefence's lanes); replaces the last set
	void SetLaneCells(std::vector<int>&& cells);
	void ResetBuildFrame();
	// TODO: Use IsInBounds test and Bound operation only if mask or search offsets (endr) are out of bounds
	// TODO: Based on map complexity use BFS or circle to calculate build offset
	// TODO: Consider abstract task position (any area with builder) and task for certain unit-pos-area
	springai::AIFloat3 FindBuildSite(CCircuitDef* cdef,
									 const springai::AIFloat3& pos,
									 float searchRadius,
									 int facing);
	springai::AIFloat3 FindBuildSite(CCircuitDef* cdef,
									 const springai::AIFloat3& pos,
									 float searchRadius,
									 int facing,
									 TerrainPredicate& predicate,
									 bool isSafe = true);  // false: sites under enemy threat too
	// turret.*: the build site at pos (shifted one block square at most), open on the blocking map (lanes and queued
	// jobs block it) and buildable there; -RgtVector if none
	springai::AIFloat3 FindSiteAt(CCircuitDef* cdef, const springai::AIFloat3& pos, int facing);
	// Below -SQUARE_SIZE * 5: water towers there (MakeDefence's test, the turret picker's)
	static bool IsDeepWater(float elevation) { return elevation < -40.f; }
	bool IsDeepWaterAt(const springai::AIFloat3& pos) const;

	const SBlockingMap& GetBlockingMap();
	bool IsZoneAlly(const springai::AIFloat3& pos) const;
	void AddZoneOwn(const springai::AIFloat3& pos) { MarkZoneOwn(pos, true); }
	void DelZoneOwn(const springai::AIFloat3& pos) { MarkZoneOwn(pos, false); }
	float SetAllyZoneRange(float range);  // range/radius in elmos

	bool ResignAllyBuilding(CCircuitUnit* unit);

private:
	int markFrame;
	struct SStructure {
		ICoreUnit::Id unitId;
		CCircuitDef* cdef;
		springai::AIFloat3 pos;
		int facing;
	};
	std::deque<SStructure> markedAllies;  // sorted by insertion
	void MarkAllyBuildings();

	struct SSearchOffset {
		int dx, dy;
		int qdist;  // dx*dx + dy*dy
	};
	using SearchOffsets = std::vector<SSearchOffset>;
	struct SSearchOffsetLow {
		SearchOffsets ofs;
		int dx, dy;
		int qdist;  // dx*dx + dy*dy
	};
	using SearchOffsetsLow = std::vector<SSearchOffsetLow>;
	static const SearchOffsets& GetSearchOffsetTable(int radius);
	static const SearchOffsetsLow& GetSearchOffsetTableLow(int radius);
	springai::AIFloat3 FindBuildSiteLow(CCircuitDef* cdef,
										const springai::AIFloat3& pos,
										float searchRadius,
										int facing,
										TerrainPredicate& predicate,
										bool isSafe);
	springai::AIFloat3 FindBuildSiteByMask(CCircuitDef* cdef,
										   const springai::AIFloat3& pos,
										   float searchRadius,
										   int facing,
										   IBlockMask* mask,
										   TerrainPredicate& predicate,
										   bool isSafe);
	// NOTE: Low-resolution build site is 40-80% faster on fail and 20-50% faster on success (with large objects). But has lower precision.
	springai::AIFloat3 FindBuildSiteByMaskLow(CCircuitDef* cdef,
											  const springai::AIFloat3& pos,
											  float searchRadius,
											  int facing,
											  IBlockMask* mask,
											  TerrainPredicate& predicate,
											  bool isSafe);

	int allyZoneCells;  // side of a square
	SBlockingMap blockingMap;
	std::vector<int> laneCells;  // SetLaneCells
	std::unordered_map<CCircuitDef::Id, IBlockMask*> blockInfos;  // owner
	void MarkBlockerByMask(const SStructure& building, bool block, IBlockMask* mask);
	void MarkBlocker(const SStructure& building, bool block);
	void MarkZoneAlly(const springai::AIFloat3& pos, bool block);
	void MarkZoneOwn(const springai::AIFloat3& pos, bool block);

public:
	int GetConvertStoP() const { return terrainData->convertStoP; }
	int GetSectorXSize() const { return terrainData->sectorXSize; }
	int GetSectorZSize() const { return terrainData->sectorZSize; }
	static void CorrectPosition(springai::AIFloat3& position) { CTerrainData::CorrectPosition(position); }
	static springai::AIFloat3 CorrectPosition(const springai::AIFloat3& pos, const springai::AIFloat3& dir, float& len) {
		return CTerrainData::CorrectPosition(pos, dir, len);
	}
	std::pair<STerrainMapArea*, bool> GetCurrentMapArea(CCircuitDef* cdef, const springai::AIFloat3& position);
	std::pair<STerrainMapArea*, bool> GetCurrentMapArea(CCircuitDef* cdef, const int indexSector);
	int GetSectorIndex(const springai::AIFloat3& position) const { return terrainData->GetSectorIndex(position); }
	int2 GetSectorXY(const springai::AIFloat3& position) const;  // sector (= path square) column and row, clamped to the map
private:
	// The ground under pos (GetHeightAt; water at its surface). Never above its sector's highest point: a map's size is
	// a multiple of 512 elmos, so the clamps at its edges agree
	float GetGroundHeight(const springai::AIFloat3& pos) const { return std::max(GetHeightAt(pos.x, pos.z), 0.f); }
public:
	// Line of fire over the sector grid, from fromHeight above sector 'from' to toHeight above sector 'to': blocked where
	// a sector in between (not the ends' own) rises above the straight line at its highest point. sectors: an
	// SAreaData's (a route query holds on to the one it started with)
	static bool IsLineClear(const std::vector<STerrainMapSector>& sectors, int sectorXSize,
			int2 from, int2 to, float fromHeight, float toHeight);
	// The same between two positions, aimed aimLift above 'from' at targetLift above 'to'. The ends' heights: their
	// sectors' highest points, as target routes (a route node knows only its sector), or isExact: the ground under them,
	// never above that, so a stricter test (firing spots). Water counts as its surface.
	// For a unit that walks to where a route ended. Where it stands is checked by IsLineClearFine (a fixed spot too:
	// chokepoint towers, CSpotScorer::IsClearLine), looser than this, so a pick by one could fail the other there
	bool IsLineClear(const springai::AIFloat3& from, const springai::AIFloat3& to, float aimLift, float targetLift,
			bool isExact) const;
	// The fine test (lof::IsLineClear): the straight line from aimLift above the ground under 'from' to targetLift above
	// the ground under 'to', over every heightmap square it crosses, the ends' own sectors included, up to stopShort
	// short of 'to' (the target's footprint, or a shot's splash); arc > 0: a Cannon's shell, bowed up that much x
	// t(1 - t) (lof::IsLineClear). For a unit that stands where it is checked: firing spots, firing cells, a group's
	// line of fire to a structure, tower spots. Water counts as its surface. About 0.1 us a 400-elmo line
	// (util/lof_test.cpp)
	bool IsLineClearFine(const springai::AIFloat3& from, const springai::AIFloat3& to, float aimLift, float targetLift,
			float stopShort, float arc = 0.f) const;
	bool CanMoveToPos(STerrainMapArea* area, const springai::AIFloat3& destination);
	// A unit of the area walks straight from 'from' to 'to', not the long way round a cliff or a lake: the sectors on
	// the line ('from''s own excluded) are ones it can move on (CanMoveToPos). Where the ground at the ends differs by
	// no more than maxClimb, only water blocks: an impassable rock or crater rim in a field costs a short detour
	bool IsWalkClear(STerrainMapArea* area, const springai::AIFloat3& from, const springai::AIFloat3& to, float maxClimb);
	springai::AIFloat3 GetBuildPosition(CCircuitDef* cdef, const springai::AIFloat3& position);
	springai::AIFloat3 GetMovePosition(STerrainMapArea* sourceArea, const springai::AIFloat3& position);
	springai::AIFloat3 ShiftPos(CCircuitDef* cdef, const springai::AIFloat3& position, float range, bool isOrtho = false);
	springai::AIFloat3 ShiftPos(CCircuitDef* cdef, const springai::AIFloat3& position, int clusterId, float range, bool isOrtho = false);
private:
	std::vector<STerrainMapAreaSector>& GetSectorList(STerrainMapArea* sourceArea = nullptr);
	STerrainMapAreaSector* GetClosestSector(STerrainMapArea* sourceArea, const int destinationSIndex);
	STerrainMapSector* GetClosestSector(STerrainMapImmobileType* sourceIT, const int destinationSIndex);
	// TODO: Refine brute-force algorithms
	STerrainMapAreaSector* GetAlternativeSector(STerrainMapArea* sourceArea, const int sourceSIndex, STerrainMapMobileType* destinationMT);
	STerrainMapSector* GetAlternativeSector(STerrainMapArea* destinationArea, const int sourceSIndex, STerrainMapImmobileType* destinationIT); // can return 0
	const STerrainMapSector& GetSector(int sIndex) const { return areaData->sector[sIndex]; }
public:
	const std::vector<STerrainMapMobileType>& GetMobileTypes() const {
		return areaData->mobileType;
	}
	STerrainMapMobileType* GetMobileType(CCircuitDef::Id unitDefId) const {
		return GetMobileTypeById(terrainData->udMobileType[unitDefId]);
	}
	STerrainMapMobileType::Id GetMobileTypeId(CCircuitDef::Id unitDefId) const {
		return terrainData->udMobileType[unitDefId];
	}
	STerrainMapMobileType* GetMobileTypeById(STerrainMapMobileType::Id id) const {
		return (id < 0) ? nullptr : &areaData->mobileType[id];
	}
	const std::vector<STerrainMapImmobileType>& GetImmobileTypes() const {
		return areaData->immobileType;
	}
	STerrainMapImmobileType* GetImmobileType(CCircuitDef::Id unitDefId) const {
		return GetImmobileTypeById(terrainData->udImmobileType[unitDefId]);
	}
	STerrainMapImmobileType::Id GetImmobileTypeId(CCircuitDef::Id unitDefId) const {
		return terrainData->udMobileType[unitDefId];
	}
	STerrainMapImmobileType* GetImmobileTypeById(STerrainMapImmobileType::Id id) const {
		return (id < 0) ? nullptr : &areaData->immobileType[id];
	}

	// position must be valid
	bool CanBeBuiltAt(CCircuitDef* cdef, const springai::AIFloat3& position, const float range);  // NOTE: returns false if the area was too small to be recorded
	bool CanBeBuiltAt(CCircuitDef* cdef, const springai::AIFloat3& position);
	bool CanBeBuiltAtSafe(CCircuitDef* cdef, const springai::AIFloat3& position, bool isSafe = true);  // false: no threat test
	// CanBeBuiltAt, and the engine finds room for the footprint there (facing south)
	bool CanBuildAt(CCircuitDef* cdef, const springai::AIFloat3& position);
	bool CanReachAt(CCircuitUnit* unit, const springai::AIFloat3& destination, const float range);
	bool CanReachAtSafe(CCircuitUnit* unit, const springai::AIFloat3& destination, const float range);
	bool CanMobileReachAt(STerrainMapArea* area, const springai::AIFloat3& destination, const float range);
	bool CanMobileReachAtSafe(STerrainMapArea* area, const springai::AIFloat3& destination, const float range);

	float GetPercentLand() const { return areaData->percentLand; }
	bool IsWaterMap() const { return areaData->percentLand < 40.0; }
	bool IsWaterSector(const springai::AIFloat3& position) const {
		return areaData->sector[GetSectorIndex(position)].isWater;
	}
	// A ground unit (not hover, ship, sub or aircraft) under water deeper than its MoveDef depth
	bool IsStuckInWater(CCircuitDef* cdef, const springai::AIFloat3& position) const;

	SAreaData* GetAreaData() const { return areaData; }
	const FloatVec& GetSlopeMap() const { return terrainData->GetSlopeMap(); }  // CFootprintGrid
	bool IsWaterHarmful() const { return terrainData->waterIsHarmful; }
	bool IsWaterAVoid() const { return terrainData->waterIsAVoid; }
	const FloatVec& GetStartHeightMap() const { return terrainData->GetStartHeightMap(); }
	float GetHeightAt(float x, float z) const;  // the heightmap square under (x, z), clamped to the map
	// What GetHeightAt reads, by z square x the map's width in squares + x square; swapped by UpdateAreaUsers
	const FloatVec& GetHeightMap() const { return areaData->heightMap; }
	void UpdateAreaUsers(int interval);
	void OnAreaUsersUpdated() { terrainData->OnAreaUsersUpdated(); }
private:
	SAreaData* areaData;
	CTerrainData* terrainData;
	// The highest sector of areaData (IsLineClearFine); < 0: read it again (UpdateAreaUsers swapped the area data)
	mutable float lofMapMax = -1.f;

public:
	bool IsEnemyInArea(STerrainMapArea* area) const {
		return enemyAreas.find(area) != enemyAreas.end();
	}
private:
	std::unordered_set<const STerrainMapArea*> enemyAreas;

#ifdef DEBUG_VIS
private:
	int dbgTextureId;
	uint32_t sdlWindowId;
	float* dbgMap;
	bool isWidgetDrawing = false;
	void UpdateVis();
public:
	void ToggleVis();
	void ToggleWidgetDraw();
#endif
};

} // namespace circuit

#endif // SRC_CIRCUIT_TERRAIN_TERRAINMANAGER_H_
