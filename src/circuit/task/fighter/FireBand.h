/*
 * FireBand.h
 *
 *  Created on: Dec 26, 2026
 *      Author: Claude
 */

#ifndef SRC_CIRCUIT_TASK_FIGHTER_FIREBAND_H_
#define SRC_CIRCUIT_TASK_FIGHTER_FIREBAND_H_

#include <algorithm>

namespace circuit {

/*
 * quota.fire_band: how far from its target a ranged unit stands, by both sides' real weapon ranges, so that ours reach it
 * and its own don't reach us. Shares of our range. Plain math, no engine calls
 */
namespace fireband {

enum class Case: int {
	USUAL = 0,  // near-equal ranges, a turret that outranges us, no reach known, or the feature off: 0.9, 0.6..0.95
	CLEAR,  // we outrange it with room to spare: the usual ring, and no closer than its reach + the margin
	NARROW,  // we outrange it by less: the far edge of our range, outside its reach
	CLOSER,  // a mobile target outranges us: well inside our range, so it stays in reach when it backs off
	_SIZE_
};
constexpr int CASE_COUNT = static_cast<int>(Case::_SIZE_);

struct SBand {
	Case kind = Case::USUAL;
	float ring;  // spots are made here
	float min;  // a unit nearer than this isn't in place (steps back out)
	float max;  // ... nor one farther than this
};

constexpr float RING = 0.9f;
constexpr float MIN = 0.6f;
constexpr float MAX = 0.95f;
constexpr SBand USUAL{Case::USUAL, RING, MIN, MAX};
constexpr float CLEAR_MIN_CAP = 0.85f;  // CLEAR: room between the step-back line and the ring
constexpr float NARROW_RING = 0.95f;
constexpr float NARROW_MIN = 0.85f;  // ... or its reach, if farther
constexpr float NARROW_MIN_CAP = 0.94f;
constexpr float OUTRANGED_BY = 1.1f;  // CLOSER: its reach over this x our range
constexpr float CLOSER_MIN = 0.2f;  // CLOSER: the band round the ring, in to this far
constexpr float CLOSER_MAX = 0.15f;  // ... and out to this far

// range: ours against it; reach: its real range against us (<= 0: none, or not known); margin: elmos beyond its reach
// that are still in reach soon (it moves); outranged: the ring's share when it outranges us
inline SBand Get(float range, float reach, float margin, bool isMobile, float outranged)
{
	if ((range <= 0.f) || (reach <= 0.f)) {
		return USUAL;
	}
	if (reach + margin <= RING * range) {
		return {Case::CLEAR, RING, std::max(std::min(std::max((reach + margin) / range, MIN), CLEAR_MIN_CAP),
				reach / range), MAX};
	}
	if (reach < NARROW_RING * range) {
		return {Case::NARROW, NARROW_RING, std::min(std::max(reach / range, NARROW_MIN), NARROW_MIN_CAP), 1.f};
	}
	if (isMobile && (reach > OUTRANGED_BY * range)) {
		return {Case::CLOSER, outranged, std::max(outranged - CLOSER_MIN, 0.f), std::min(outranged + CLOSER_MAX, MAX)};
	}
	return USUAL;
}

} // namespace fireband

} // namespace circuit

#endif // SRC_CIRCUIT_TASK_FIGHTER_FIREBAND_H_
