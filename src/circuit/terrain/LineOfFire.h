/*
 * LineOfFire.h
 *
 *  Fine line-of-fire test over the heightmap (CTerrainManager::IsLineClearFine). Header-only, with the heights passed in,
 *  so util/lof_test.cpp can check it against a brute-force line without the engine
 */

#ifndef SRC_CIRCUIT_TERRAIN_LINEOFFIRE_H_
#define SRC_CIRCUIT_TERRAIN_LINEOFFIRE_H_

#include <algorithm>
#include <cmath>
#include <limits>

namespace circuit {

namespace lof {

// The cells of a square grid (cells 'size' wide, maxX x maxZ of them) that the segment (x0, z0)-(x1, z1) crosses, in
// order from (x0, z0): visit(ix, iz, t0, t1), the segment's stretch inside the cell as t = 0..1 along it. Stops as soon
// as visit returns false (then false), or where the segment leaves the grid. Every cell the segment passes through is
// visited, so nothing as thin as one cell is stepped over on a diagonal (Amanatides and Woo)
template<typename F>
bool WalkGrid(float x0, float z0, float x1, float z1, float size, int maxX, int maxZ, F&& visit)
{
	const float dx = x1 - x0;
	const float dz = z1 - z0;
	int ix = std::min(std::max(static_cast<int>(std::floor(x0 / size)), 0), maxX - 1);
	int iz = std::min(std::max(static_cast<int>(std::floor(z0 / size)), 0), maxZ - 1);
	const int stepX = (dx > 0.f) ? 1 : -1;
	const int stepZ = (dz > 0.f) ? 1 : -1;
	constexpr float INF = std::numeric_limits<float>::max();
	const float tDeltaX = (dx != 0.f) ? size / std::fabs(dx) : INF;
	const float tDeltaZ = (dz != 0.f) ? size / std::fabs(dz) : INF;
	float tMaxX = (dx > 0.f) ? ((ix + 1) * size - x0) / dx : (dx < 0.f) ? (x0 - ix * size) / -dx : INF;
	float tMaxZ = (dz > 0.f) ? ((iz + 1) * size - z0) / dz : (dz < 0.f) ? (z0 - iz * size) / -dz : INF;
	float t = 0.f;
	while (true) {
		const float tNext = std::min(std::min(tMaxX, tMaxZ), 1.f);
		if (!visit(ix, iz, t, tNext)) {
			return false;
		}
		if (tNext >= 1.f) {
			return true;
		}
		if (tMaxX < tMaxZ) {
			ix += stepX;
			t = tMaxX;
			tMaxX += tDeltaX;
		} else {
			iz += stepZ;
			t = tMaxZ;
			tMaxZ += tDeltaZ;
		}
		if ((ix < 0) || (ix >= maxX) || (iz < 0) || (iz >= maxZ)) {
			return true;  // off the map: nothing there blocks
		}
	}
}

/*
 * The line from (x0, y0, z0) to (x1, y1, z1), checked up to stopShort short of (x1, z1) (the target's own
 * footprint), blocked where it runs under the ground. arc >= 0 bows it up into a parabola through both ends,
 * arc x t(1 - t) above the straight line at t (a Cannon's shell: arc = its drop coefficient x the distance^2; 0: straight).
 * Every test below takes the lower end of a stretch, which is exact for a straight line and for a parabola that bows up. The ground: heightAt(ix, iz), one height per heightmap square
 * (squareSize wide, xSquares x zSquares of them), with water at its surface (never below 0). sectorMax(sx, sz): the
 * highest square in a sector (sectorSize wide, a whole number of squares): a sector whose highest point is under the
 * line where it enters and leaves is passed without reading its squares, so open ground costs about a sector walk.
 * mapMax: the map's highest point; once the rest of the line is above it, nothing more can block. The ends' own sectors
 * are checked too
 */
template<typename HeightAt, typename SectorMax>
bool IsLineClear(float x0, float y0, float z0, float x1, float y1, float z1, float stopShort, float arc,
		float squareSize, int xSquares, int zSquares, float sectorSize, float mapMax,
		HeightAt&& heightAt, SectorMax&& sectorMax)
{
	const float dx = x1 - x0;
	const float dz = z1 - z0;
	const float len = std::sqrt(dx * dx + dz * dz);
	if (len - stopShort < 1.f) {
		return true;  // within the target's footprint
	}
	const float tEnd = (len - stopShort) / len;  // the checked stretch: t = 0..tEnd of the whole line
	const float ex = x0 + dx * tEnd;
	const float ez = z0 + dz * tEnd;
	auto lineY = [&](float t) { return y0 + (y1 - y0) * t + arc * t * (1.f - t); };  // t along the whole line
	const int xSectors = std::max(static_cast<int>(xSquares * squareSize / sectorSize), 1);
	const int zSectors = std::max(static_cast<int>(zSquares * squareSize / sectorSize), 1);
	const float lineEndY = lineY(tEnd);
	bool isAbove = false;  // the rest of the line is above the map's highest point: nothing more to check
	const bool isClear = WalkGrid(x0, z0, ex, ez, sectorSize, xSectors, zSectors, [&](int sx, int sz, float s0, float s1) {
		const float ta = s0 * tEnd;
		const float tb = s1 * tEnd;
		const float ya = lineY(ta);
		const float yb = lineY(tb);
		if (std::min(ya, lineEndY) > mapMax) {  // above at both ends of the rest, so above all of it
			isAbove = true;
			return false;
		}
		if (std::max(sectorMax(sx, sz), 0.f) < std::min(ya, yb)) {
			return true;  // its highest point is under the line all the way across
		}
		const float ax = x0 + dx * ta, az = z0 + dz * ta;
		const float bx = x0 + dx * tb, bz = z0 + dz * tb;
		return WalkGrid(ax, az, bx, bz, squareSize, xSquares, zSquares, [&](int ix, int iz, float u0, float u1) {
			const float y = std::min(lineY(ta + (tb - ta) * u0), lineY(ta + (tb - ta) * u1));
			return std::max(heightAt(ix, iz), 0.f) <= y;
		});
	});
	return isClear || isAbove;
}

}  // namespace lof

}  // namespace circuit

#endif  // SRC_CIRCUIT_TERRAIN_LINEOFFIRE_H_
