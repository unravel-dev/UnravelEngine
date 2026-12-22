#pragma once

/*
 * The distance from a point to a triangle soup by brute force: what the suites hold the engine's own searches against.
 */

#include <math/math.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <vector>

namespace unravel::test
{

/**
 * @brief Closest point on a triangle, by clamped barycentric projection.
 *
 * Deliberately a DIFFERENT formulation from raytracing::closest_point_on_triangle's Voronoi regions: a reference that
 * shares the implementation cannot catch a bug in it. This one projects onto the triangle plane,
 * and if the projection falls outside, takes the nearest point of the three edge segments. Slower
 * and simpler, which is exactly what a reference should be.
 */
inline auto closest_point_on_triangle_reference(const math::vec3& p,
                                                const math::vec3& a,
                                                const math::vec3& b,
                                                const math::vec3& c) -> math::vec3
{
    const auto closest_on_segment = [&](const math::vec3& s, const math::vec3& e) -> math::vec3
    {
        const math::vec3 se = e - s;
        const float length_sq = math::dot(se, se);
        if(!(length_sq > 0.0f))
        {
            return s;
        }
        const float t = math::clamp(math::dot(p - s, se) / length_sq, 0.0f, 1.0f);
        return s + se * t;
    };
    const math::vec3 normal = math::cross(b - a, c - a);
    const float normal_length_sq = math::dot(normal, normal);
    if(normal_length_sq > 0.0f)
    {
        const math::vec3 projected = p - normal * (math::dot(p - a, normal) / normal_length_sq);
        // Inside test by the sign of the three edge cross products against the face normal.
        const bool inside = math::dot(math::cross(b - a, projected - a), normal) >= 0.0f &&
                            math::dot(math::cross(c - b, projected - b), normal) >= 0.0f &&
                            math::dot(math::cross(a - c, projected - c), normal) >= 0.0f;
        if(inside)
        {
            return projected;
        }
    }
    const math::vec3 candidates[3] = {closest_on_segment(a, b),
                                      closest_on_segment(b, c),
                                      closest_on_segment(c, a)};
    math::vec3 best = candidates[0];
    float best_sq = math::dot(p - best, p - best);
    for(int i = 1; i < 3; ++i)
    {
        const float dist_sq = math::dot(p - candidates[i], p - candidates[i]);
        if(dist_sq < best_sq)
        {
            best_sq = dist_sq;
            best = candidates[i];
        }
    }
    return best;
}

/// How far @p point lies from the nearest triangle, three @p indices each into @p positions; infinity from none.
inline auto get_soup_distance(const std::vector<math::vec3>& positions, const std::vector<uint32_t>& indices, const math::vec3& point)
    -> float
{
    float nearest = std::numeric_limits<float>::infinity();
    for(size_t corner = 0; corner + 2 < indices.size(); corner += 3)
    {
        const math::vec3 closest = closest_point_on_triangle_reference(point,
                                                                       positions[indices[corner]],
                                                                       positions[indices[corner + 1]],
                                                                       positions[indices[corner + 2]]);
        nearest = std::min(nearest, math::length(point - closest));
    }
    return nearest;
}

} // namespace unravel::test
