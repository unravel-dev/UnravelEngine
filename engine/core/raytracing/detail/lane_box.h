#pragma once

#include <math/math.h>
#include <math/vec4_lanes.h>

#include <array>
#include <limits>

/**
 * @file lane_box.h
 * @brief Boxes in SIMD rows: one at a time, and four at a time, one in each lane of rows of their minimum and maximum
 *        corners.
 */

namespace raytracing::detail
{

/// An axis-aligned box in SIMD rows. The w lanes hold nothing.
struct lane_bounds
{
    math::vec4 min{std::numeric_limits<float>::max()};
    math::vec4 max{-std::numeric_limits<float>::max()};

    void grow(const math::vec4& point)
    {
        grow(point, point);
    }

    void grow(const lane_bounds& other)
    {
        grow(other.min, other.max);
    }

    void grow(const math::vec4& other_min, const math::vec4& other_max)
    {
        min = math::min(min, other_min);
        max = math::max(max, other_max);
    }

    /// Half the surface area, which is all the surface area heuristic compares. Not to be asked of an empty box.
    auto get_surface() const -> float
    {
        const std::array<float, 4> size = math::get_lanes(max - min);
        return size[0] * size[1] + size[1] * size[2] + size[2] * size[0];
    }
};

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
