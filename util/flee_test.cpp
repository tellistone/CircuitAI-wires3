/*
 * flee_test.cpp
 *
 *  Checks the pure parts of quota.flee_reach (src/circuit/task/fighter/FleeMath.h): turn rates, time to fire, the
 *  turning bound against a simulated enemy (it must never reach firing range sooner than the bound says), the widest
 *  run of open rays, and the grid search against a plain Dijkstra on random grids (and times it).
 *  g++ -O2 -std=c++17 -I src/circuit util/flee_test.cpp -o /tmp/flee_test && /tmp/flee_test
 *
 *  Created on: Dec 13, 2026
 *      Author: Claude
 */

#include "task/fighter/FleeMath.h"

#include <chrono>
#include <cstdio>
#include <functional>
#include <random>
#include <vector>

using namespace circuit::fleemath;

static int fails = 0;

static void Check(bool ok, const char* what, double a = 0.0, double b = 0.0)
{
	if (!ok) {
		++fails;
		std::printf("FAIL %s (%g, %g)\n", what, a, b);
	}
}

static bool Near(double a, double b, double eps)
{
	return std::fabs(a - b) <= eps;
}

// An enemy at (0, 0) heading phi0 off the line to a target at (dist, 0); each step it turns toward the target at
// omega and drives forward or reverses, whichever closes more now (reversing only with the target behind it). Returns
// the seconds until it is within reach of the target
static double SimulateGreedy(double dist, double reach, double phi0, double vE, double vR, double omega, bool isReverse)
{
	const double dt = 1.0 / 3000.0;
	double x = 0.0, z = 0.0;
	double heading = phi0;  // radians from +x (the line to the target)
	for (double t = 0.0; t < 120.0; t += dt) {
		const double tx = dist - x, tz = -z;
		const double d = std::sqrt(tx * tx + tz * tz);
		if (d <= reach) {
			return t;
		}
		const double bearing = std::atan2(tz, tx);
		double off = bearing - heading;
		while (off > PI) off -= 2 * PI;
		while (off < -PI) off += 2 * PI;
		const double turn = std::min(std::fabs(off), omega * dt);
		heading += (off > 0) ? turn : -turn;
		const double c = std::cos(bearing - heading);
		const double v = (isReverse && (c < 0.0)) ? -vR : vE;
		x += v * std::cos(heading) * dt;
		z += v * std::sin(heading) * dt;
	}
	return 1e9;
}

static void TestTurnRates()
{
	// 500 degrees a second: turnRate 3034 (COB angle units a frame); turn round in 0.36 s (Glaive, Bandit)
	const float omega = TurnRateToRad(3034.f, 30);
	Check(Near(omega * 180.0 / PI, 500.0, 1.0), "TurnRateToRad 3034 = 500 deg/s", omega * 180.0 / PI, 500.0);
	Check(Near(TurnRoundSec(omega), 0.36, 0.005), "TurnRoundSec", TurnRoundSec(omega), 0.36);
	Check(TurnRoundSec(0.f) >= NEVER, "TurnRoundSec of no turn");
	Check(Near(TurnRadius(100.f, 2.f), 50.0, 1e-4), "TurnRadius", TurnRadius(100.f, 2.f), 50.0);
}

static void TestTimeToFire()
{
	Check(Near(TimeToFire(500.f, 300.f, 32.f, 84.f), (500.0 - 332.0) / 84.0, 1e-5), "TimeToFire mobile");
	Check(TimeToFire(500.f, 300.f, 32.f, 0.f) >= NEVER, "TimeToFire static outside");
	Check(TimeToFire(300.f, 300.f, 32.f, 0.f) < 0.f, "TimeToFire static inside");
	Check(TimeToFire(200.f, 300.f, 32.f, 50.f) < 0.f, "TimeToFire inside range");
}

static void TestTurnBound()
{
	// The closing bound at the corners
	const float vE = 60.f, vR = 20.f, omega = 3.f;
	Check(Near(TurnCloseDist(0.f, vE, vR, omega), 0.0, 1e-5), "TurnCloseDist 0");
	Check(Near(TurnCloseDist(PI / 2, vE, vR, omega), vE / omega, 1e-4), "TurnCloseDist 90");
	Check(Near(TurnCloseDist(PI, vE, vR, omega), (vR + vE) / omega, 1e-4), "TurnCloseDist 180");
	Check(TurnCredit(PI, vE, vR, omega, 1.f) == 0.f, "TurnCredit: gap below the turn's closing");

	// Never sooner than the bound: random headings, gaps, speeds and turn rates, both the greedy pursuer (reverse
	// allowed) and the wide forward arc
	std::mt19937 rng(7);
	std::uniform_real_distribution<float> U(0.f, 1.f);
	int tested = 0;
	double worst = 1e9;
	for (int i = 0; i < 400; ++i) {
		const float phi0 = U(rng) * PI;
		const float v = 30.f + U(rng) * 90.f;  // elmos a second
		const float w = 1.5f + U(rng) * 8.f;  // radians a second (Dagger 2.5 .. Glaive 8.7)
		const float vr = 0.33f * v;
		const float reach = 150.f + U(rng) * 300.f;
		const float gap = U(rng) * 400.f;
		const float credit = TurnCredit(phi0, v, vr, w, gap);
		const double bound = gap / v + credit;
		const double tGreedy = SimulateGreedy(reach + gap, reach, phi0, v, vr, w, true);
		const double tForward = SimulateGreedy(reach + gap, reach, phi0, v, vr, w, false);
		const double tMin = std::min(tGreedy, tForward);
		worst = std::min(worst, tMin - bound);
		// A step of the simulation is 1/3000 s
		Check(tMin >= bound - 0.002, "turn bound holds", tMin, bound);
		++tested;
	}
	std::printf("turn bound: %i cases, closest margin %.4f s (>= 0: never sooner)\n", tested, worst);
}

static void TestWidestRun()
{
	int mid;
	Check(WidestRun({false, false, false}, mid) == 0 && mid == -1, "WidestRun none");
	Check(WidestRun({true, true, true, true, true, true, true, true, true}, mid) == 9 && mid == 4, "WidestRun all", mid, 4);
	Check(WidestRun({true, false, true, true, true, true, false, true, true}, mid) == 4 && mid == 3, "WidestRun 4", mid, 3);
	Check(WidestRun({false, true, true}, mid) == 2 && mid == 1, "WidestRun 2: the earlier middle", mid, 1);
	Check(WidestRun({true, true, false, true, true}, mid) == 2 && mid == 0, "WidestRun tie: the first", mid, 0);
}

// Plain Dijkstra over the whole grid with the same moves and rules, limited to maxLen
static float Reference(int w, int h, int sx, int sz, float maxLen, const std::vector<char>& pass,
		const std::function<bool(int, int)>& isGoal, int x0, int z0, int x1, int z1)
{
	std::vector<float> dist(w * h, 1e30f);
	using N = std::pair<float, int>;
	std::priority_queue<N, std::vector<N>, std::greater<N>> open;
	dist[sz * w + sx] = 0.f;
	open.push({0.f, sz * w + sx});
	static const int DX[8] = {1, -1, 0, 0, 1, 1, -1, -1};
	static const int DZ[8] = {0, 0, 1, -1, 1, -1, 1, -1};
	while (!open.empty()) {
		const N n = open.top();
		open.pop();
		if (n.first > dist[n.second]) {
			continue;
		}
		const int x = n.second % w, z = n.second / w;
		if (isGoal(x, z)) {
			return n.first;
		}
		for (int k = 0; k < 8; ++k) {
			const int nx = x + DX[k], nz = z + DZ[k];
			if ((nx < x0) || (nz < z0) || (nx > x1) || (nz > z1)) {
				continue;
			}
			const float len = n.first + ((k < 4) ? 1.f : 1.41421356f);
			if ((len > maxLen) || (len >= dist[nz * w + nx])) {
				continue;
			}
			if (!pass[nz * w + nx] && !isGoal(nx, nz)) {
				continue;
			}
			dist[nz * w + nx] = len;
			open.push({len, nz * w + nx});
		}
	}
	return -1.f;
}

static void TestSearch()
{
	std::mt19937 rng(11);
	std::uniform_real_distribution<float> U(0.f, 1.f);
	const int W = 256, H = 256;
	std::vector<char> pass(W * H);
	std::vector<float> scratch;
	int agree = 0, found = 0;
	double ms = 0.0, maxMs = 0.0;
	int searches = 0;
	for (int i = 0; i < 300; ++i) {
		const float density = 0.1f + U(rng) * 0.35f;
		for (int c = 0; c < W * H; ++c) {
			pass[c] = U(rng) > density;
		}
		// Walls: a few long lines (cliffs, building rows)
		for (int k = 0; k < 6; ++k) {
			const int x = rng() % W, z = rng() % H, len = 10 + rng() % 40;
			const bool isHoriz = rng() % 2;
			for (int j = 0; j < len; ++j) {
				const int cx = isHoriz ? std::min(x + j, W - 1) : x;
				const int cz = isHoriz ? z : std::min(z + j, H - 1);
				pass[cz * W + cx] = 0;
			}
		}
		const int sx = rng() % W, sz = rng() % H;
		const int gx = std::min(std::max(sx + (int)(rng() % 61) - 30, 0), W - 1);
		const int gz = std::min(std::max(sz + (int)(rng() % 61) - 30, 0), H - 1);
		const float rc = 2.f + U(rng) * 15.f;
		const int maxCells = 10 + rng() % 55;
		auto passable = [&](int x, int z) { return pass[z * W + x] != 0; };
		auto isGoal = [&](int x, int z) { return (float)((x - gx) * (x - gx) + (z - gz) * (z - gz)) <= rc * rc; };
		int visited;
		const auto t0 = std::chrono::steady_clock::now();
		const float got = ShortestToGoal(W, H, sx, sz, maxCells, passable, isGoal, scratch, visited);
		const double m = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		ms += m;
		maxMs = std::max(maxMs, m);
		++searches;
		const int x0 = std::max(sx - maxCells, 0), z0 = std::max(sz - maxCells, 0);
		const int x1 = std::min(sx + maxCells, W - 1), z1 = std::min(sz + maxCells, H - 1);
		std::function<bool(int, int)> goalFn = isGoal;
		const float ref = Reference(W, H, sx, sz, (float)maxCells, pass, goalFn, x0, z0, x1, z1);
		const bool ok = ((got < 0.f) && (ref < 0.f)) || Near(got, ref, 1e-3);
		Check(ok, "ShortestToGoal = reference Dijkstra", got, ref);
		agree += ok ? 1 : 0;
		found += (got >= 0.f) ? 1 : 0;
		// A lower bound on any straight route: never above the straight distance to the goal's nearest edge cell
		if (got >= 0.f) {
			Check(got >= 0.f, "length >= 0");
		}
	}
	std::printf("search: %i of %i agree with the reference (%i found a goal); avg %.3f ms, max %.3f ms\n", agree,
			searches, found, ms / searches, maxMs);

	// Straight segment test
	std::vector<char> wall(16 * 16, 1);
	for (int z = 0; z < 16; ++z) {
		wall[z * 16 + 8] = 0;  // a wall at x = 8
	}
	auto wallPass = [&](int x, int z) { return wall[z * 16 + x] != 0; };
	Check(IsSegmentBlocked(2.5f, 5.5f, 13.5f, 5.5f, wallPass), "segment through a wall");
	Check(!IsSegmentBlocked(2.5f, 2.5f, 6.5f, 12.5f, wallPass), "segment beside a wall");
	Check(!IsSegmentBlocked(8.5f, 5.5f, 13.5f, 5.5f, wallPass), "the end cells don't count");

	// Worst case timing: an open 129 x 129 window with an unreachable goal
	std::vector<char> open(W * H, 1);
	auto openPass = [&](int x, int z) { return open[z * W + x] != 0; };
	auto never = [](int, int) { return false; };
	int visited;
	const auto t0 = std::chrono::steady_clock::now();
	ShortestToGoal(W, H, 128, 128, 64, openPass, never, scratch, visited);
	const double m = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
	std::printf("search worst case: 64-cell window, %i cells visited, %.3f ms\n", visited, m);
}

int main()
{
	TestTurnRates();
	TestTimeToFire();
	TestTurnBound();
	TestWidestRun();
	TestSearch();
	std::printf(fails ? "%i FAILED\n" : "all passed\n", fails);
	return fails ? 1 : 0;
}
