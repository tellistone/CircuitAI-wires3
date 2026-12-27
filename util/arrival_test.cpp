/*
 * arrival_test.cpp
 *
 *  Checks the pure parts of quota.fire_band (src/circuit/task/fighter/FireBand.h: where a unit stands, by both sides'
 *  ranges) and of quota.arrival_map and quota.attack_window (src/circuit/module/ArrivalMath.h: arrival times, the sweep
 *  against a brute-force one on random forces, the window's factor).
 *  g++ -O2 -std=c++17 -I src/circuit util/arrival_test.cpp -o /tmp/arrival_test && /tmp/arrival_test
 *
 *  Created on: Dec 26, 2026
 *      Author: Claude
 */

#include "module/ArrivalMath.h"
#include "task/fighter/FireBand.h"

#include <cstdio>
#include <random>

using namespace circuit;

static int fails = 0;

static void Check(bool ok, const char* what, double a = 0.0, double b = 0.0)
{
	if (!ok) {
		++fails;
		std::printf("FAIL %s (%g, %g)\n", what, a, b);
	}
}

static bool Near(double a, double b, double eps = 1e-4)
{
	return std::fabs(a - b) <= eps;
}

static void TestBand()
{
	using fireband::Case;
	auto get = [](float range, float reach, float speed, bool isMobile) {
		return fireband::Get(range, reach, 32.f + speed, isMobile, 0.7f);
	};
	// Range 600 against a turret of 460: 492 is clear of it, so the usual ring and the step-back line at 492
	fireband::SBand b = get(600.f, 460.f, 0.f, false);
	Check((b.kind == Case::CLEAR) && Near(b.ring, 0.9f) && Near(b.min, 492.f / 600.f) && Near(b.max, 0.95f), "clear, turret", b.min);
	// A much shorter enemy: no closer than the usual band's edge
	b = get(1000.f, 100.f, 60.f, true);
	Check((b.kind == Case::CLEAR) && Near(b.min, 0.6f), "clear, short enemy", b.min);
	// Just clear: the line stays under the ring
	b = get(600.f, 508.f, 0.f, false);
	Check((b.kind == Case::CLEAR) && Near(b.min, 0.85f), "clear, capped line", b.min);
	// The gap is under the margin: the far edge
	b = get(600.f, 460.f, 90.f, true);
	Check((b.kind == Case::NARROW) && Near(b.ring, 0.95f) && Near(b.min, 0.85f) && Near(b.max, 1.f), "narrow", b.ring);
	// Its reach is past the usual line: no closer than that, and still under the ring
	b = get(600.f, 540.f, 60.f, true);
	Check((b.kind == Case::NARROW) && Near(b.min, 0.9f), "narrow, long reach", b.min);
	b = get(600.f, 569.f, 60.f, true);
	Check((b.kind == Case::NARROW) && Near(b.min, 0.94f), "narrow, capped line", b.min);
	b = get(1000.f, 868.f, 0.f, false);
	Check((b.kind == Case::CLEAR) && Near(b.min, 0.868f), "clear, long range", b.min);
	// Outranged by a mobile one, a turret, and by little
	b = get(400.f, 600.f, 60.f, true);
	Check((b.kind == Case::CLOSER) && Near(b.ring, 0.7f) && Near(b.min, 0.5f) && Near(b.max, 0.85f), "outranged by a mobile", b.ring);
	Check(get(400.f, 600.f, 0.f, false).kind == Case::USUAL, "outranged by a turret");
	Check(get(400.f, 430.f, 60.f, true).kind == Case::USUAL, "outranged by little");
	Check(get(400.f, 400.f, 60.f, true).kind == Case::USUAL, "even ranges");
	Check(get(400.f, 0.f, 60.f, true).kind == Case::USUAL, "unarmed or unknown");
	// Everywhere: the ring lies in the band, and is outside the enemy's reach whenever we outrange it by enough
	for (float range = 100.f; range <= 1500.f; range += 50.f) {
		for (float reach = 0.f; reach <= 1500.f; reach += 10.f) {
			for (float speed : {0.f, 60.f, 120.f}) {
				b = get(range, reach, speed, speed > 0.f);
				Check((b.min < b.ring) && (b.ring < b.max + 1e-6f) && (b.max <= 1.f), "ring in band", range, reach);
				if ((b.kind == Case::CLEAR) || (b.kind == Case::NARROW)) {
					Check(b.ring * range > reach, "ring out of reach", range, reach);
				}
			}
		}
	}
}

static void TestTimes()
{
	Check(Near(arrival::GetRouteLength(500.f, 1500.f, 1000.f), 1000.f), "route: the detour is kept");
	Check(Near(arrival::GetRouteLength(500.f, 900.f, 1000.f), 500.f), "route: never shorter than straight");
	Check(Near(arrival::GetFireTime(300.f, 2000.f, 400.f, 50.f, 2.f), 0.f), "in range: at once, whatever the route");
	Check(Near(arrival::GetFireTime(900.f, 1400.f, 400.f, 50.f, 2.f), 22.f), "walk and delay");
}

static void TestWindow()
{
	// The plan's example: 15 of ours arrive at 15 s, 20 of theirs at 13 + 2 s. No window
	std::vector<arrival::SEvent> events = {{15.f, 20.f, 0.f}};
	float match = arrival::FindMatch(events, 0.f, 15.f, 15.f, 1.25f);
	Check(Near(match, 15.f), "no window", match);
	// ... 8 s later: an 8 s window, then allies who come first keep it open
	events = {{23.f, 20.f, 0.f}};
	match = arrival::FindMatch(events, 0.f, 15.f, 15.f, 1.25f);
	Check(Near(match - 15.f, 8.f), "8 s window", match);
	events = {{20.f, 0.f, 6.f}, {23.f, 20.f, 0.f}};
	Check(arrival::FindMatch(events, 0.f, 15.f, 15.f, 1.25f) == arrival::NEVER, "allies close it");
	Check(arrival::FindMatch({}, 0.f, 0.f, 3.f, 1.25f) == arrival::NEVER, "no enemy at all");
	Check(Near(arrival::FindMatch({}, 5.f, 4.f, 3.f, 1.25f), 3.f), "turrets match us from the start");

	Check(Near(arrival::GetWindowFactor(0.f, 20.f, 0.15f), 1.15f) && Near(arrival::GetWindowFactor(10.f, 20.f, 0.15f), 1.075f)
			&& (arrival::GetWindowFactor(25.f, 20.f, 0.15f) == 1.f)
			&& (arrival::GetWindowFactor(arrival::NEVER, 20.f, 0.15f) == 1.f)
			&& (arrival::GetWindowFactor(0.f, 0.f, 0.15f) == 1.f), "window factor");

	// The ranking against the plain rule: distance x (1 + weight x the share of fullSec its window falls short), those not
	// judged as the best judged one, those past the cap as with no window
	struct SItem {
		int id;
		float dist;
		float real;  // its window
		bool isJudged;
		float push = 1.f;
		float window = -1.f;
	};
	std::mt19937 rankRng(11);
	std::uniform_real_distribution<float> r(0.f, 1.f);
	for (int k = 0; k < 5000; ++k) {
		std::vector<SItem> items;
		const int size = 1 + int(r(rankRng) * 50.f);
		for (int i = 0; i < size; ++i) {
			items.push_back({i, 100.f + 900.f * r(rankRng), (r(rankRng) < 0.2f) ? arrival::NEVER : 12.f * r(rankRng) - 2.f,
					r(rankRng) < 0.8f});
		}
		auto isBefore = [](const SItem& a, const SItem& b) { return a.dist * a.push < b.dist * b.push; };
		std::sort(items.begin(), items.end(), isBefore);
		std::vector<SItem> plain = items;
		int judged = 0;
		float least = arrival::NEVER;
		for (SItem& item : plain) {
			if (item.isJudged) {
				const float window = (judged++ < arrival::MAX_JUDGED) ? std::min(std::max(item.real, 0.f), 8.f) : 0.f;
				item.push = 1.f + 0.8f * (1.f - window / 8.f);
				least = std::min(least, item.push);
			}
		}
		for (SItem& item : plain) {
			item.push = item.isJudged ? item.push / least : 1.f;
		}
		const int before = plain.front().id;
		std::stable_sort(plain.begin(), plain.end(), isBefore);
		int calls = 0;
		const arrival::SRanking note = arrival::RankByWindow(items, arrival::SWindowConfig(), isBefore,
				[](const SItem& a) { return a.isJudged; }, [&calls](const SItem& a) { ++calls; return a.real; });
		bool isSame = (calls == std::min(judged, arrival::MAX_JUDGED)) && (note.judged == calls)
				&& (note.isChanged == (plain.front().id != before));
		for (size_t i = 0; i < items.size(); ++i) {
			isSame = isSame && Near(items[i].dist * items[i].push, plain[i].dist * plain[i].push);
		}
		Check(isSame, "ranking");
	}

	// Against a brute-force sweep at every event time
	std::mt19937 rng(7);
	std::uniform_real_distribution<float> u(0.f, 1.f);
	for (int k = 0; k < 20000; ++k) {
		events.clear();
		const int count = int(u(rng) * 12.f);
		for (int i = 0; i < count; ++i) {
			const bool isEnemy = u(rng) < 0.6f;
			const float t = std::floor(u(rng) * 20.f);  // ties too
			events.push_back({t, isEnemy ? 10.f * u(rng) : 0.f, isEnemy ? 0.f : 8.f * u(rng)});
		}
		std::sort(events.begin(), events.end(), [](const arrival::SEvent& a, const arrival::SEvent& b) { return a.t < b.t; });
		const float e0 = (u(rng) < 0.5f) ? 0.f : 8.f * u(rng);
		const float o0 = 15.f * u(rng);
		const float start = 15.f * u(rng);
		auto isMatchAt = [&](float t) {
			float e = e0, o = o0;
			for (const arrival::SEvent& ev : events) {
				if (ev.t <= t) {
					e += ev.enemy;
					o += ev.ours;
				}
			}
			return (e > 0.f) && (e >= 1.25f * o);
		};
		float expected = isMatchAt(start) ? start : arrival::NEVER;
		for (const arrival::SEvent& ev : events) {
			if ((ev.t > start) && (expected == arrival::NEVER) && isMatchAt(ev.t)) {
				expected = ev.t;
			}
		}
		const float got = arrival::FindMatch(events, e0, o0, start, 1.25f);
		Check(got == expected, "sweep against brute force", got, expected);
	}
}

int main()
{
	TestBand();
	TestTimes();
	TestWindow();
	std::printf("%s (%d failed)\n", (fails == 0) ? "OK" : "FAILED", fails);
	return (fails == 0) ? 0 : 1;
}
