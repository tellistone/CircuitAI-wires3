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

// How long the fight should take: fightSec for an even one, less for an easier one (a quarter at least)
inline float GetFightTime(float fightSec, float enemy, float ours)
{
	const float share = (ours > 0.f) ? enemy / ours : 1.f;
	return fightSec * std::min(std::max(share, 0.25f), 1.f);
}

// How near a target ranks by its window: 1 with time for the fight, down to floor with none
inline float GetWindowFactor(float window, float fightTime, float floor)
{
	return (fightTime <= 0.f) ? 1.f : std::min(std::max(window / fightTime, floor), 1.f);
}

} // namespace arrival

} // namespace circuit

#endif // SRC_CIRCUIT_MODULE_ARRIVALMATH_H_
