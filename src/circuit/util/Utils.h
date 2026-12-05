/*
 * utils.h
 *
 *  Created on: Aug 9, 2014
 *      Author: rlcevg
 */

#ifndef SRC_CIRCUIT_UTIL_UTILS_H_
#define SRC_CIRCUIT_UTIL_UTILS_H_

#include "util/Defines.h"
#include "util/Point.h"

#include "System/StringUtil.h"
#include "System/Threading/SpringThreading.h"
#include <chrono>
#include <cmath>

#include <string.h>
#include <stdarg.h>  // for va_start, etc
#include <memory>    // for std::unique_ptr
#include <vector>
#include <utility>   // for std::pair
//#include <random>
//#include <iterator>

#ifdef DEBUG_VIS
#include "DebugDrawer.h"
#endif

#ifdef DEBUG_LOG
#include "CircuitAI.h"

#include "spring/SpringMap.h"  // to get Drawer
#include "Drawer.h"
#include "Log.h"
#include "Game.h"  // to pause
#endif

namespace utils {

#ifdef DEBUG
	#define PRINT_DEBUG(fmt, ...)	printf("<CircuitAI DEBUG> " fmt, ##__VA_ARGS__)
	#define ASSERT(x)	assert(x)
#else
	#define PRINT_DEBUG(fmt, ...)
	#define ASSERT(x)	if (!(x)) throw
#endif

#ifdef _WIN32
	#define SLASH "\\"
#else
	#define SLASH "/"
#endif

//template<typename Iter, typename RandomGenerator>
//Iter select_randomly(Iter start, Iter end, RandomGenerator& g) {
//	std::uniform_int_distribution<> dis(0, std::distance(start, end) - 1);
//	std::advance(start, dis(g));
//	return start;
//}
//
//template<typename Iter>
//Iter select_randomly(Iter start, Iter end) {
//	static std::random_device rd;
////	static std::mt19937 gen(rd());
//	static std::default_random_engine gen(rd());
//	return select_randomly(start, end, gen);
//}

template <class C> void free_clear(C& cntr)
{
	for (typename C::iterator it = cntr.begin(); it != cntr.end(); ++it) {
		delete *it;
	}
	cntr.clear();
}

static inline std::string string_vformat(const char* fmt, va_list ap)
{
	va_list ap2;
	va_copy(ap2, ap);
	const int n = vsnprintf(nullptr, 0, fmt, ap2);
	va_end(ap2);
	if (n <= 0) {
		return std::string();
	}
	std::string str(n, '\0');
	vsnprintf(str.data(), n + 1, fmt, ap);
	return str;
}

static inline std::string string_format(const std::string fmt_str, ...)
{
	va_list ap;
	va_start(ap, fmt_str);
	std::string str = string_vformat(fmt_str.c_str(), ap);
	va_end(ap);
	return str;
}

// FIXME: Use rts/System/StringUtil.h IntToString?
static inline std::string int_to_string(int i, const std::string &format = "%i")
{
	char buf[64];
	snprintf(buf, sizeof(buf), format.c_str(), i);
	return std::string(buf);
}

static inline int string_to_int(const std::string &str, int base = 10)
{
	try {
		std::size_t lastChar;
		int result = std::stoi(str, &lastChar, base);
		if (lastChar != str.size()) {
			return 0;
		}
		return result;
	}
	catch (std::invalid_argument &) {
		return 0;
	}
	catch (std::out_of_range &) {
		return 0;
	}
}

static inline std::string float_to_string(float f, const std::string &format = "%f")
{
	char buf[64];
	snprintf(buf, sizeof(buf), format.c_str(), f);
	return std::string(buf);
}

static inline float string_to_float(const std::string &str)
{
	try {
		std::size_t lastChar;
		float result = std::stof(str, &lastChar);
		if (lastChar != str.size()) {
			return 0.f;
		}
		return result;
	}
	catch (...) {
		return 0;
	}
}

static inline void sleep(int64_t seconds)
{
	spring::this_thread::sleep_for(std::chrono::seconds(seconds));
}

static inline std::string::const_iterator EndInBraces(const std::string::const_iterator begin, const std::string::const_iterator end)
{
	std::string::const_iterator brEnd = begin;
	int openBr = 0;
	for (; brEnd != end; ++brEnd) {
		if (*brEnd == '{') {
			++openBr;
		} else if (*brEnd == '}') {
			if (--openBr == 0) {
				break;
			}
		}
	}
	return brEnd;
}

template<class T> static inline constexpr T clamp(const T v, const T vmin, const T vmax)
{
	return std::min(vmax, std::max(vmin, v));
}

// 1 up to x = full, 0 from x = none on, a smoothstep between; none <= full: 1 (no fade)
static inline float smooth_fade(float x, float full, float none)
{
	if (none <= full) {
		return 1.f;
	}
	const float t = clamp((none - x) / (none - full), 0.f, 1.f);
	return t * t * (3.f - 2.f * t);
}

// Piecewise-linear [x, y] curve sorted by x, flat beyond its ends; empty = def
static inline float eval_curve(const std::vector<std::pair<float, float>>& curve, float x, float def = 1.f)
{
	if (curve.empty()) {
		return def;
	}
	if (x <= curve.front().first) {
		return curve.front().second;
	}
	for (size_t i = 1; i < curve.size(); ++i) {
		const auto& b = curve[i];
		if (x <= b.first) {
			const auto& a = curve[i - 1];
			const float t = (b.first > a.first) ? (x - a.first) / (b.first - a.first) : 1.f;
			return a.second + (b.second - a.second) * t;
		}
	}
	return curve.back().second;
}

// Absolute difference of two angles in radians, in [0, PI]
static inline float angle_diff(float a, float b)
{
	const float d = fmodf(fabsf(a - b), 2.f * static_cast<float>(M_PI));
	return std::min(d, 2.f * static_cast<float>(M_PI) - d);
}

template<typename T> static inline std::ostream& binary_write(std::ostream& stream, const T& value)
{
	return stream.write(reinterpret_cast<const char*>(&value), sizeof(T));
}

template<typename T> static inline std::istream& binary_read(std::istream& stream, T& value)
{
	return stream.read(reinterpret_cast<char*>(&value), sizeof(T));
}

#ifdef DEBUG_LOG
	template<typename units>
	class CScopedTime {
	public:
		using clock = std::chrono::high_resolution_clock;
		CScopedTime(circuit::CCircuitAI* ai, const std::string& msg, int t)
			: ai(ai), text(msg), t0(clock::now()), thr(t)
		{}
		~CScopedTime() {
			int count = std::chrono::duration_cast<units>(clock::now() - t0).count();
			if (count >= thr) ai->LOG("%i | %i ms | %s", ai->GetSkirmishAIId(), count, text.c_str());
		}
	private:
		circuit::CCircuitAI* ai;
		std::string text;
		clock::time_point t0;
		int thr;
	};
	#define SCOPED_TIME(x, y) utils::CScopedTime<std::chrono::milliseconds> st(x, y, 10)
	#define SCOPED_TIME_NT(n, x, y, t) utils::CScopedTime<std::chrono::milliseconds> n(x, y, t)
#else
	#define SCOPED_TIME(x, y) circuit::CSlowScope st(x, y)  // CircuitAI.h
#endif

} // namespace utils

#endif // SRC_CIRCUIT_UTIL_UTILS_H_
