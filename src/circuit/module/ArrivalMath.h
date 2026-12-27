/*
 * ArrivalMath.h
 *
 *  The pure parts of quota.arrival_map and quota.attack_window (CArrivalMap): no engine types, so util/arrival_test.cpp
 *  checks them on their own. Times in seconds, forces in threat.
 *
 *  Created on: Dec 26, 2026
 *      Author: Claude
 */

#ifndef SRC_CIRCUIT_MODULE_ARRIVALMATH_H_
#define SRC_CIRCUIT_MODULE_ARRIVALMATH_H_

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace circuit {

namespace arrival {

constexpr float NEVER = std::numeric_limits<float>::max();

// A force that can fire at a spot from time t on: the enemy's, or ours (already x the ally share)
struct SEvent {
	float t;
	float enemy;
	float ours;
};

// A route's length from where a unit is now: its straight distance now plus the detour of the route it was measured on
// (from a spot nearby, or its own spot a moment ago), whose length and straight distance to the same goal are given
inline float GetRouteLength(float distNow, float routeLength, float routeDist)
{
	return distNow + std::max(routeLength - routeDist, 0.f);
}

// When a unit can fire at a spot: at once if it is in range, else once its route brings it there, plus the delay
inline float GetFireTime(float distNow, float route, float range, float speed, float delay)
{
	return (distNow <= range) ? 0.f : std::max(route - range, 0.f) / std::max(speed, 1.f) + delay;
}

struct SMatch {
	float time = NEVER;  // the first moment from the start on at which the enemy there matches us
	float enemy = 0.f;  // the forces there at the start
	float ours = 0.f;
};

// The arrival sweep: the enemy matches us at the first event from tStart on at which it holds line x ours. enemy0, ours0:
// there from the beginning (ours0: the group that gets there at tStart, too). events: sorted by time
inline SMatch FindMatch(const std::vector<SEvent>& events, float enemy0, float ours0, float tStart, float line)
{
	SMatch m;
	float enemy = enemy0;
	float ours = ours0;
	size_t i = 0;
	for (; (i < events.size()) && (events[i].t <= tStart); ++i) {
		enemy += events[i].enemy;
		ours += events[i].ours;
	}
	m.enemy = enemy;
	m.ours = ours;
	auto isMatch = [&]() { return (enemy > 0.f) && (enemy >= line * ours); };
	if (isMatch()) {
		m.time = tStart;
		return m;
	}
	while (i < events.size()) {
		const float t = events[i].t;
		for (; (i < events.size()) && (events[i].t == t); ++i) {  // those that come together count together
			enemy += events[i].enemy;
			ours += events[i].ours;
		}
		if (isMatch()) {
			m.time = t;
			return m;
		}
	}
	return m;
}

// How much farther a target ranks by its window: 1 from fullSec on, up to 1 + weight with none
inline float GetWindowFactor(float window, float fullSec, float weight)
{
	return (fullSec <= 0.f) ? 1.f : 1.f + weight * std::max(1.f - std::max(window, 0.f) / fullSec, 0.f);
}

// For the WINDOW log: a pick's ranking by window
struct SRanking {
	int judged = 0;  // targets looked at, by window:
	int none = 0;  // the enemy matches us on arrival, or no route known
	int shorts = 0;  // ... within fullSec of it
	bool isAlike = true;  // all judged got about the same push: their order can't change
	bool isChanged = false;  // another target came first for it
	float before = -1.f;  // window of the one that would have come first, seconds; < 0: not judged
	float after = -1.f;  // ... of the one that did
};

constexpr int MAX_JUDGED = 32;

// Arrival breaks the tie between targets ranked about alike. items: best first by isBefore, which counts each one's push
// (how many times farther it ranks: 1 before). Each that isJudged gets its window (seconds until a match; none is dropped
// for it), and by that its push. Past the first MAX_JUDGED: as one with no window, so it never gains on those worked out.
// The pushes are measured from the smallest, so when all judged get the same, those not judged don't gain either
template<typename T, typename B, typename J, typename W>
SRanking RankByWindow(std::vector<T>& items, float fullSec, float weight, B&& isBefore, J&& isJudged, W&& getWindow)
{
	SRanking r;
	float minWindow = fullSec, maxWindow = 0.f;
	float leastPush = NEVER;
	for (T& item : items) {
		if (!isJudged(item)) {
			continue;
		}
		item.window = 0.f;
		if (r.judged < MAX_JUDGED) {
			item.window = std::max(getWindow(item), 0.f);
			++r.judged;
			r.none += (item.window <= 0.f) ? 1 : 0;
			r.shorts += ((item.window > 0.f) && (item.window < fullSec)) ? 1 : 0;
			minWindow = std::min(minWindow, item.window);
			maxWindow = std::max(maxWindow, std::min(item.window, fullSec));
		}
		item.push = GetWindowFactor(item.window, fullSec, weight);
		leastPush = std::min(leastPush, item.push);
	}
	if (r.judged == 0) {
		return r;
	}
	for (T& item : items) {
		item.push = (item.window < 0.f) ? 1.f : item.push / leastPush;
	}
	const auto first = std::min_element(items.begin(), items.end(), isBefore);
	r.isAlike = maxWindow - minWindow < 1.f;
	r.isChanged = first != items.begin();
	r.before = items.front().window;
	r.after = first->window;
	std::stable_sort(items.begin(), items.end(), isBefore);
	return r;
}

} // namespace arrival

} // namespace circuit

#endif // SRC_CIRCUIT_MODULE_ARRIVALMATH_H_
