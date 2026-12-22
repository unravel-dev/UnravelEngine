#pragma once

#include <math/math.h>

#include <cstdint>

namespace raytracing
{

/// Which feature of a triangle the closest point landed on: a distance field's inside/outside test picks its pseudonormal
/// by it.
enum class triangle_feature : uint8_t
{
    vertex0 = 0,
    vertex1,
    vertex2,
    edge01,
    edge12,
    edge20,
    face,
};

struct closest_point_result
{
    math::vec3 point{};
    triangle_feature feature{triangle_feature::face};
};

/**
 * @brief Closest point on a triangle to a query point, and which feature it lies on.
 *
 * Voronoi-region formulation. The branches are kept explicit rather than derived from barycentric coordinates afterwards:
 * comparing barycentrics against an epsilon names the wrong feature for near-degenerate triangles, and a distance field
 * takes the side a point is on from the feature's pseudonormal.
 */
inline auto closest_point_on_triangle(const math::vec3& p,
                                      const math::vec3& a,
                                      const math::vec3& b,
                                      const math::vec3& c) -> closest_point_result
{
    const math::vec3 ab = b - a;
    const math::vec3 ac = c - a;
    const math::vec3 ap = p - a;
    const float d1 = math::dot(ab, ap);
    const float d2 = math::dot(ac, ap);
    if(d1 <= 0.0f && d2 <= 0.0f)
    {
        return {a, triangle_feature::vertex0};
    }
    const math::vec3 bp = p - b;
    const float d3 = math::dot(ab, bp);
    const float d4 = math::dot(ac, bp);
    if(d3 >= 0.0f && d4 <= d3)
    {
        return {b, triangle_feature::vertex1};
    }
    const float vc = d1 * d4 - d3 * d2;
    if(vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f)
    {
        const float v = d1 / (d1 - d3);
        return {a + ab * v, triangle_feature::edge01};
    }
    const math::vec3 cp = p - c;
    const float d5 = math::dot(ab, cp);
    const float d6 = math::dot(ac, cp);
    if(d6 >= 0.0f && d5 <= d6)
    {
        return {c, triangle_feature::vertex2};
    }
    const float vb = d5 * d2 - d1 * d6;
    if(vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f)
    {
        const float w = d2 / (d2 - d6);
        return {a + ac * w, triangle_feature::edge20};
    }
    const float va = d3 * d6 - d5 * d4;
    if(va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f)
    {
        const float w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return {b + (c - b) * w, triangle_feature::edge12};
    }
    const float denom = 1.0f / (va + vb + vc);
    const float v = vb * denom;
    const float w = vc * denom;
    return {a + ab * v + ac * w, triangle_feature::face};
}

} // namespace raytracing
