/*
 * Hungarian.cpp
 *
 *  Created on: Dec 17, 2026
 */

#include "util/math/Hungarian.h"

#include <algorithm>
#include <cassert>
#include <limits>

namespace circuit {

namespace hungarian {

std::vector<int> Solve(const std::vector<float>& cost, int rows, int cols)
{
	assert((rows <= cols) && (cost.size() >= static_cast<size_t>(rows) * cols));
	// 1-based: u, v are the row and column potentials, p[c] the row on column c (0: none), way[c] the column before c
	// on the shortest augmenting path
	const double INF = std::numeric_limits<double>::max();
	std::vector<double> u(rows + 1, 0.0), v(cols + 1, 0.0);
	std::vector<int> p(cols + 1, 0), way(cols + 1, 0);
	std::vector<double> minv(cols + 1);
	std::vector<char> used(cols + 1);
	for (int r = 1; r <= rows; ++r) {
		p[0] = r;
		int c0 = 0;
		std::fill(minv.begin(), minv.end(), INF);
		std::fill(used.begin(), used.end(), 0);
		do {
			used[c0] = 1;
			const int r0 = p[c0];
			double delta = INF;
			int c1 = 0;
			for (int c = 1; c <= cols; ++c) {
				if (used[c]) {
					continue;
				}
				const double cur = cost[(r0 - 1) * cols + (c - 1)] - u[r0] - v[c];
				if (cur < minv[c]) {
					minv[c] = cur;
					way[c] = c0;
				}
				if (minv[c] < delta) {
					delta = minv[c];
					c1 = c;
				}
			}
			for (int c = 0; c <= cols; ++c) {
				if (used[c]) {
					u[p[c]] += delta;
					v[c] -= delta;
				} else {
					minv[c] -= delta;
				}
			}
			c0 = c1;
		} while (p[c0] != 0);
		do {
			const int c1 = way[c0];
			p[c0] = p[c1];
			c0 = c1;
		} while (c0 != 0);
	}
	std::vector<int> result(rows, -1);
	for (int c = 1; c <= cols; ++c) {
		if (p[c] != 0) {
			result[p[c] - 1] = c - 1;
		}
	}
	return result;
}

} // namespace hungarian

} // namespace circuit
