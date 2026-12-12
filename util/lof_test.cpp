/*
 * lof_test.cpp
 *
 *  Checks lof::IsLineClear (src/circuit/terrain/LineOfFire.h) against a brute-force line on random terrain (straight
 *  lines and Cannon arcs), checks the arc term against ballistics::ArcTan's parabola (task/static/ArtyMath.h), and times
 *  it.
 *  g++ -O2 -std=c++17 -I src/circuit util/lof_test.cpp -o /tmp/lof_test && /tmp/lof_test
 */

#include "terrain/LineOfFire.h"
#include "task/static/ArtyMath.h"

#include <chrono>
#include <cstdio>
#include <random>
#include <vector>

using namespace circuit;

constexpr float SQ = 8.f;
constexpr int SECTOR_SQ = 8;  // squares a sector
constexpr int N = 2048;  // squares a side (a 32x32 map)

struct Map {
	std::vector<float> h;
	std::vector<float> sMax;
	float mapMax = 0.f;
	float At(int x, int z) const { return h[z * N + x]; }
	void Sectors() {
		const int ns = N / SECTOR_SQ;
		sMax.assign(ns * ns, -1e9f);
		mapMax = 0.f;
		for (int z = 0; z < N; ++z) {
			for (int x = 0; x < N; ++x) {
				float& m = sMax[(z / SECTOR_SQ) * ns + x / SECTOR_SQ];
				m = std::max(m, At(x, z));
				mapMax = std::max(mapMax, At(x, z));
			}
		}
	}
};

// Brute force: sample the line every 0.05 elmo (squares are 8 wide), same rules (water at 0, stopShort, off-map clear)
static bool Brute(const Map& m, float x0, float y0, float z0, float x1, float y1, float z1, float stopShort, float arc)
{
	const float dx = x1 - x0, dz = z1 - z0;
	const float len = std::sqrt(dx * dx + dz * dz);
	if (len - stopShort < 1.f) {
		return true;
	}
	const float tEnd = (len - stopShort) / len;
	const int steps = static_cast<int>(len * tEnd / 0.05f) + 1;
	for (int i = 0; i <= steps; ++i) {
		const float t = tEnd * i / steps;
		const float x = x0 + dx * t, z = z0 + dz * t;
		const int ix = static_cast<int>(std::floor(x / SQ)), iz = static_cast<int>(std::floor(z / SQ));
		if ((ix < 0) || (ix >= N) || (iz < 0) || (iz >= N)) {
			continue;
		}
		if (std::max(m.At(ix, iz), 0.f) > y0 + (y1 - y0) * t + arc * t * (1.f - t) + 1e-3f) {
			return false;
		}
	}
	return true;
}

static bool Fine(const Map& m, float x0, float y0, float z0, float x1, float y1, float z1, float stopShort, float arc)
{
	const int ns = N / SECTOR_SQ;
	return lof::IsLineClear(x0, y0, z0, x1, y1, z1, stopShort, arc, SQ, N, N, SQ * SECTOR_SQ, m.mapMax,
			[&m](int ix, int iz) { return m.At(ix, iz); },
			[&m, ns](int sx, int sz) { return m.sMax[sz * ns + sx]; });
}

int main()
{
	std::mt19937 rng(12345);
	std::uniform_real_distribution<float> u01(0.f, 1.f);

	// The arc term: a shell at speed v under gravity g, aimed on the low arc d away and h up (ballistics::ArcTan), flies
	// drop x d^2 x t(1 - t) above the straight line at t (drop = g (1 + tan^2) / (2 v^2))
	float arcErr = 0.f;
	for (int i = 0; i < 10000; ++i) {
		const float v = 200.f + u01(rng) * 800.f, g = 120.f, d = 50.f + u01(rng) * 600.f, h = -100.f + u01(rng) * 200.f;
		float tanA;
		if (!ballistics::ArcTan(d, h, v, g, false, tanA)) {
			continue;
		}
		const float drop = g * (1.f + tanA * tanA) / (2.f * v * v);
		for (float t = 0.f; t <= 1.f; t += 0.125f) {
			const float x = d * t;
			const float shell = x * tanA - drop * x * x;
			const float model = h * t + drop * d * d * t * (1.f - t);
			arcErr = std::max(arcErr, std::fabs(shell - model));
		}
	}
	std::printf("arc term vs the shell's parabola: max error %.4f elmos\n", arcErr);
	Map m;
	m.h.resize(N * N);
	// Rolling hills, a few plateaus with sheer cliffs, thin walls (terraform), a lake below 0
	for (int z = 0; z < N; ++z) {
		for (int x = 0; x < N; ++x) {
			float y = 60.f + 40.f * std::sin(x * 0.013f) * std::cos(z * 0.011f);
			if (((x / 128) + (z / 128)) % 5 == 0) y += 200.f;  // plateau blocks
			if ((x % 97 == 0) && (z % 300 < 150)) y += 60.f;  // one-square walls
			if ((x > 1500) && (z > 1500)) y = -20.f;  // lake
			m.h[z * N + x] = y;
		}
	}
	m.Sectors();

	int mismatches = 0, falseClear = 0, blocked = 0;
	const int CASES = 200000;
	std::vector<float> c(CASES * 8);
	for (int i = 0; i < CASES; ++i) {
		const float x0 = u01(rng) * N * SQ, z0 = u01(rng) * N * SQ;
		const float a = u01(rng) * 6.2831853f, r = 50.f + u01(rng) * 650.f;
		const float x1 = x0 + r * std::cos(a), z1 = z0 + r * std::sin(a);
		auto g = [&](float x, float z) {
			const int ix = std::min(std::max(static_cast<int>(x / SQ), 0), N - 1);
			const int iz = std::min(std::max(static_cast<int>(z / SQ), 0), N - 1);
			return std::max(m.At(ix, iz), 0.f);
		};
		float* p = &c[i * 8];
		p[0] = x0; p[1] = g(x0, z0) + 4.f + u01(rng) * 40.f; p[2] = z0;
		p[3] = x1; p[4] = g(x1, z1) + 4.f + u01(rng) * 40.f; p[5] = z1;
		p[6] = (i % 3 == 0) ? 0.f : 8.f + u01(rng) * 40.f;
		p[7] = (i % 2 == 0) ? 0.f : u01(rng) * 120.f;  // half of them Cannon arcs
		const bool b = Brute(m, p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7]);
		const bool f = Fine(m, p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7]);
		blocked += !b;
		if (b != f) {
			++mismatches;
			falseClear += f;
			if (mismatches <= 5) {
				std::printf("mismatch %d: brute %d fine %d (%.1f %.1f %.1f)-(%.1f %.1f %.1f) short %.1f arc %.1f\n", i, b,
						f, p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7]);
			}
		}
	}
	std::printf("%d cases, %d blocked, %d mismatches (%d called clear but blocked)\n", CASES, blocked, mismatches, falseClear);

	// Timing: 400-elmo lines
	std::vector<float> t(CASES * 7);
	for (int i = 0; i < CASES; ++i) {
		const float x0 = 1000.f + u01(rng) * (N * SQ - 2000.f), z0 = 1000.f + u01(rng) * (N * SQ - 2000.f);
		const float a = u01(rng) * 6.2831853f;
		float* p = &t[i * 7];
		p[0] = x0; p[1] = 120.f; p[2] = z0;
		p[3] = x0 + 400.f * std::cos(a); p[4] = 120.f; p[5] = z0 + 400.f * std::sin(a); p[6] = 16.f;
	}
	volatile int sink = 0;
	const auto t0 = std::chrono::steady_clock::now();
	for (int i = 0; i < CASES; ++i) {
		const float* p = &t[i * 7];
		sink += Fine(m, p[0], p[1], p[2], p[3], p[4], p[5], p[6], 0.f);
	}
	const auto t1 = std::chrono::steady_clock::now();
	const double us = std::chrono::duration<double, std::micro>(t1 - t0).count() / CASES;
	std::printf("%.3f us per 400-elmo line (%d clear of %d)\n", us, static_cast<int>(sink), CASES);
	return ((mismatches > CASES / 2000) || (falseClear > 0) || (arcErr > 0.01f)) ? 1 : 0;
}
