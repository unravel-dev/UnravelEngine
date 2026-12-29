#pragma once

#include <math/lane_bounds.h>
#include <math/math.h>
#include <math/vec4_lanes.h>

#include <array>

/**
 * @file lane_box.h
 * @brief Boxes in SIMD rows: one at a time (math::lane_bounds), and four at a time, one in each lane of rows of their
 *        minimum and maximum corners.
 */

namespace raytracing::detail
{

using math::lane_bounds;

/**
 * @brief Squared distance from each of four boxes, given as rows of their minimum and maximum corners, to a region: the
 *        per-axis gaps between them, squared and summed in the order math::dot sums them.
 */
inline auto get_gap_squared(const math::vec4& min_x,
                            const math::vec4& min_y,
                            const math::vec4& min_z,
                            const math::vec4& max_x,
                            const math::vec4& max_y,
                            const math::vec4& max_z,
                            const std::array<math::vec4, 3>& region_min,
                            const std::array<math::vec4, 3>& region_max) -> std::array<float, 4>
{
    const math::vec4 zero(0.0f);
    const math::vec4 gap_x = math::max(math::max(min_x - region_max[0], region_min[0] - max_x), zero);
    const math::vec4 gap_y = math::max(math::max(min_y - region_max[1], region_min[1] - max_y), zero);
    const math::vec4 gap_z = math::max(math::max(min_z - region_max[2], region_min[2] - max_z), zero);
    return math::get_lanes((gap_x * gap_x + gap_y * gap_y) + gap_z * gap_z);
}

} // namespace raytracing::detail
