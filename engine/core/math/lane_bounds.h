#pragma once

#include "vec4_lanes.h"

#include <array>
#include <limits>

/**
 * @file lane_bounds.h
 * @brief A box in SIMD rows, for loops that put boxes around many others.
 */

namespace math
{

/// An axis-aligned box in SIMD rows. The w lanes hold nothing.
struct lane_bounds
{
    vec4 min{std::numeric_limits<float>::max()};
    vec4 max{-std::numeric_limits<float>::max()};

    void grow(const vec4& point)
    {
        grow(point, point);
    }

    void grow(const lane_bounds& other)
    {
        grow(other.min, other.max);
    }

    void grow(const vec4& other_min, const vec4& other_max)
    {
        min = glm::min(min, other_min);
        max = glm::max(max, other_max);
    }

    /// Half the surface area, which is all the surface area heuristic compares. Not to be asked of an empty box.
    auto get_surface() const -> float
    {
        const std::array<float, 4> size = get_lanes(max - min);
        return size[0] * size[1] + size[1] * size[2] + size[2] * size[0];
    }
};

} // namespace math
