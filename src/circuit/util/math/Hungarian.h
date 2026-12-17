/*
 * Hungarian.h
 *
 *  Minimum-cost assignment (Hungarian algorithm, Kuhn-Munkres with potentials)
 *  Created on: Dec 17, 2026
 */

#ifndef SRC_CIRCUIT_UTIL_MATH_HUNGARIAN_H_
#define SRC_CIRCUIT_UTIL_MATH_HUNGARIAN_H_

#include <vector>

namespace circuit {

namespace hungarian {

/*
 * Each of rows gets a different column, at the least total cost. cost: rows x cols, row-major (cost[r * cols + c]),
 * rows <= cols. Returns each row's column. O(rows^2 x cols).
 */
std::vector<int> Solve(const std::vector<float>& cost, int rows, int cols);

} // namespace hungarian

} // namespace circuit

#endif // SRC_CIRCUIT_UTIL_MATH_HUNGARIAN_H_
