#pragma once

#include <math/math.h>

#include <array>
#include <cstring>

/**
 * @file lane_box.h
 * @brief Four boxes at a time, one in each lane of rows of their minimum and maximum corners.
 */

namespace raytracing::detail
{

/**
 * @brief The lanes of @p values as plain floats. Indexing a SIMD vector by a lane only known at run time compiles to a
 *        branch per possible lane, and the lanes a query picks are unpredictable; one store makes every read a load.
 */
inline auto get_lanes(const math::vec4& values) -> std::array<float, 4>
{
    std::array<float, 4> lanes;
    std::memcpy(lanes.data(), &values, sizeof(lanes));
    return lanes;
}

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
    return get_lanes((gap_x * gap_x + gap_y * gap_y) + gap_z * gap_z);
}

} // namespace raytracing::detail
