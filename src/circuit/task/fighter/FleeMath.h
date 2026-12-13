/*
 * FleeMath.h
 *
 *  The pure parts of quota.flee_reach (CFleeReach): no engine types, so util/flee_test.cpp checks them on their own.
 *  Distances in elmos, speeds in elmos per second, angles in radians, times in seconds.
 *
 *  Created on: Dec 13, 2026
 *      Author: Claude
 */

#ifndef SRC_CIRCUIT_TASK_FIGHTER_FLEEMATH_H_
#define SRC_CIRCUIT_TASK_FIGHTER_FLEEMATH_H_

#include <algorithm>
#include <cmath>
#include <functional>
#include <queue>
#include <utility>
#include <vector>

namespace circuit {

namespace fleemath {

constexpr float PI = 3.14159265358979f;
constexpr float NEVER = 1e6f;  // seconds: can't reach at all

// The engine's turnRate (angle units per frame, 65536 to a full turn) in radians per second
inline float TurnRateToRad(float turnRate, int framesPerSec = 30)
{
	return turnRate * 2.f * PI / 65536.f * framesPerSec;
}

// Seconds to turn round (180 degrees) at omega
inline float TurnRoundSec(float omega)
{
	return (omega > 0.f) ? PI / omega : NEVER;
}

// The radius of a full-speed turn
inline float TurnRadius(float speed, float omega)
{
	return (omega > 0.f) ? speed / omega : 0.f;
}

/*
 * Seconds before an enemy at distance d can fire on a point: it has to close d - reach - margin at speed. A static
 * (speed 0) never comes closer: NEVER outside its reach, else -1. Below 0: it can fire there now
 */
inline float TimeToFire(float d, float reach, float margin, float speed)
{
	const float gap = d - reach - margin;
	if (speed <= 0.f) {
		return (gap > 0.f) ? NEVER : -1.f;
	}
	return gap / speed;
}

/*
 * The most an enemy can close on us while it turns to face us, starting phi0 off the line to us (0: straight at us),
 * with forward speed vE, reverse speed vR and turn rate omega. Past 90 degrees it backs towards us (reverse), then
 * drives forwards. The guaranteed bound only: no credit for the wide arc a vehicle drives at full speed, which one
 * click from a player breaks
 *   D = vR / omega x (1 - sin phi0) [phi0 > 90] + vE / omega x sin(min(phi0, 90))
 */
inline float TurnCloseDist(float phi0, float vE, float vR, float omega)
{
	if (omega <= 0.f) {
		return 0.f;
	}
	phi0 = std::min(std::max(phi0, 0.f), PI);
	const float half = PI / 2;
	const float back = (phi0 > half) ? vR / omega * (1.f - std::sin(phi0)) : 0.f;
	return back + vE / omega * std::sin(std::min(phi0, half));
}

/*
 * Seconds of credit for that turn: the time it spends turning less what its closing during the turn is worth at full
 * speed. Only when the gap it must close is at least that closing (else 0: it reaches us mid-turn, and the plain
 * time gap / vE is the bound)
 */
inline float TurnCredit(float phi0, float vE, float vR, float omega, float gap)
{
	if ((omega <= 0.f) || (vE <= 0.f)) {
		return 0.f;
	}
	phi0 = std::min(std::max(phi0, 0.f), PI);
	const float dTurn = TurnCloseDist(phi0, vE, vR, omega);
	if (gap < dTurn) {
		return 0.f;
	}
	return std::max(0.f, phi0 / omega - dTurn / vE);
}

/*
 * The widest run of neighbouring open rays in a fan (not a circle: the fan's ends don't meet). Returns its length in
 * rays and the middle ray's index in outMid (-1: none open)
 */
inline int WidestRun(const std::vector<bool>& open, int& outMid)
{
	int best = 0;
	outMid = -1;
	int run = 0;
	for (int i = 0; i < (int)open.size(); ++i) {
		run = open[i] ? run + 1 : 0;
		if (run > best) {
			best = run;
			outMid = i - (run - 1) / 2 - ((run - 1) % 2);  // the middle, the earlier of two
		}
	}
	return best;
}

/*
 * Octile distance on a square grid against the straight line: at most this much longer (diagonal 22.5 degrees off).
 * A route length / this is a lower bound on the straight route the unit could walk through the same cells
 */
constexpr float OCTILE_MAX = 1.0824f;

/*
 * The shortest route on a grid from a start cell to any goal cell, 8 neighbours, over cells passable(x, z) says yes
 * (the start always counts as passable; a goal cell need not be passable). Searches only within maxCells of the start
 * (a square window). Returns the route length in cells (octile), or -1 if no goal is within reach. Each cell's
 * neighbours are reached even across a blocked corner: a lower bound, never more than the real route.
 * scratch: reused between calls (window-sized)
 */
template<typename Passable, typename Goal>
float ShortestToGoal(int width, int height, int sx, int sz, int maxCells, Passable&& passable, Goal&& isGoal,
		std::vector<float>& scratch, int& outVisited)
{
	outVisited = 0;
	if ((sx < 0) || (sz < 0) || (sx >= width) || (sz >= height) || (maxCells <= 0)) {
		return -1.f;
	}
	const int x0 = std::max(sx - maxCells, 0);
	const int z0 = std::max(sz - maxCells, 0);
	const int x1 = std::min(sx + maxCells, width - 1);
	const int z1 = std::min(sz + maxCells, height - 1);
	const int ww = x1 - x0 + 1;
	const int wh = z1 - z0 + 1;
	scratch.assign(ww * wh, -1.f);
	using Node = std::pair<float, int>;  // length, window index
	std::priority_queue<Node, std::vector<Node>, std::greater<Node>> open;
	const int start = (sz - z0) * ww + (sx - x0);
	scratch[start] = 0.f;
	open.push({0.f, start});
	static constexpr float DIAG = 1.41421356f;
	static const int DX[8] = {1, -1, 0, 0, 1, 1, -1, -1};
	static const int DZ[8] = {0, 0, 1, -1, 1, -1, 1, -1};
	const float maxLen = (float)maxCells;
	while (!open.empty()) {
		const Node n = open.top();
		open.pop();
		const int wx = n.second % ww;
		const int wz = n.second / ww;
		if (n.first > scratch[n.second]) {
			continue;  // an older, longer entry
		}
		++outVisited;
		if (isGoal(wx + x0, wz + z0)) {
			return n.first;
		}
		for (int k = 0; k < 8; ++k) {
			const int nx = wx + DX[k];
			const int nz = wz + DZ[k];
			if ((nx < 0) || (nz < 0) || (nx >= ww) || (nz >= wh)) {
				continue;
			}
			const int ni = nz * ww + nx;
			const float len = n.first + ((k < 4) ? 1.f : DIAG);
			if ((len > maxLen) || ((scratch[ni] >= 0.f) && (scratch[ni] <= len))) {
				continue;
			}
			if (!passable(nx + x0, nz + z0) && !isGoal(nx + x0, nz + z0)) {
				continue;
			}
			scratch[ni] = len;
			open.push({len, ni});
		}
	}
	return -1.f;
}

/*
 * Does the straight segment between two cells cross a cell passable says no (the end cells don't count)? Steps of a
 * quarter cell: a thin diagonal corner may be missed, which only means the terrain search isn't asked (the straight
 * time stands, which is the cautious answer)
 */
template<typename Passable>
bool IsSegmentBlocked(float ax, float az, float bx, float bz, Passable&& passable)
{
	const float dx = bx - ax;
	const float dz = bz - az;
	const int steps = std::max(1, (int)(std::sqrt(dx * dx + dz * dz) * 4.f));
	const int cax = (int)ax, caz = (int)az, cbx = (int)bx, cbz = (int)bz;
	for (int i = 1; i < steps; ++i) {
		const float t = (float)i / steps;
		const int cx = (int)(ax + dx * t);
		const int cz = (int)(az + dz * t);
		if (((cx == cax) && (cz == caz)) || ((cx == cbx) && (cz == cbz))) {
			continue;
		}
		if (!passable(cx, cz)) {
			return true;
		}
	}
	return false;
}

} // namespace fleemath

} // namespace circuit

#endif // SRC_CIRCUIT_TASK_FIGHTER_FLEEMATH_H_
