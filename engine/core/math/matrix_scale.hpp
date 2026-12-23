#pragma once

#include "detail/glm_includes.h"

#include <algorithm>
#include <cmath>

namespace math
{
using namespace glm;

/// The largest scale of the matrix's axes: how far what it places reaches compared to the unscaled thing.
inline auto get_max_axis_scale(const mat4& transform) -> float
{
    return std::max({length(vec3(transform[0])), length(vec3(transform[1])), length(vec3(transform[2]))});
}

/// The smallest eigenvalue of the symmetric 3x3 matrix with this @p diagonal and the elements (yz, xz, xy) beside it, in
/// closed form.
inline auto get_smallest_eigenvalue(const dvec3& diagonal, const dvec3& beside) -> double
{
    constexpr double third_turn = 2.0943951023931953;
    const double mean = (diagonal.x + diagonal.y + diagonal.z) / 3.0;
    const dvec3 rest = diagonal - dvec3(mean);
    const double radius = std::sqrt((dot(rest, rest) + 2.0 * dot(beside, beside)) / 6.0);
    if(radius <= 0.0)
    {
        return mean;
    }
    const double determinant = rest.x * rest.y * rest.z + 2.0 * beside.x * beside.y * beside.z -
                               rest.x * beside.x * beside.x - rest.y * beside.y * beside.y - rest.z * beside.z * beside.z;
    const double shape = std::clamp(determinant / (2.0 * radius * radius * radius), -1.0, 1.0);
    return mean + 2.0 * radius * std::cos(std::acos(shape) / 3.0 + third_turn);
}

/// What turns distances measured before a matrix into distances after it that never read too long. Without shear they
/// come from the lengths of the matrix's axes. Shear leans the axes toward each other, and between two that lean the
/// matrix shrinks more than along either: their lengths then overstate a distance. Both are lower bounds, never the size
/// of what the matrix places.
struct distance_scale
{
    ///< The least the matrix stretches in any direction: v times this is at most as long as the matrix's v.
    float smallest = 1.0f;
    ///< Per axis: v times this, axis by axis, is at most as long as the matrix's v. The axes' lengths, scaled down
    ///< together under shear, so the smallest of them may be under @ref smallest.
    vec3 axes{1.0f};
};

/// The matrix's distance_scale.
inline auto get_distance_scale(const mat4& transform) -> distance_scale
{
    // In double: the squares of a long and a short axis meet in one sum below.
    const dvec3 x(transform[0]);
    const dvec3 y(transform[1]);
    const dvec3 z(transform[2]);
    const dvec3 squares(dot(x, x), dot(y, y), dot(z, z));
    const dvec3 lengths = sqrt(squares);
    const dvec3 products(dot(y, z), dot(x, z), dot(x, y));
    // The cosines between the axes; an axis of no length leans on none.
    const dvec3 cosines =
        products / max(dvec3(lengths.y * lengths.z, lengths.x * lengths.z, lengths.x * lengths.y), dvec3(1e-30));
    // Below this the cosines are rounding, not shear.
    constexpr double no_shear = 1e-6;
    distance_scale result;
    result.axes = vec3(lengths);
    result.smallest = std::min({result.axes.x, result.axes.y, result.axes.z});
    if(dot(cosines, cosines) <= no_shear)
    {
        return result;
    }
    // The square of a matrix's least stretch is the smallest eigenvalue of its Gram matrix: of the axes as they are, then
    // of the unit axes, whose stretch is what the lengths leave out.
    result.smallest = float(std::sqrt(std::max(get_smallest_eigenvalue(squares, products), 0.0)));
    result.axes *= float(std::sqrt(std::max(get_smallest_eigenvalue(dvec3(1.0), cosines), 0.0)));
    return result;
}

/// How far the farthest corner of a box of this half size lies from its centre once the matrix has placed it.
inline auto get_placed_box_radius(const mat4& transform, const vec3& half_extents) -> float
{
    const vec3 x = vec3(transform[0]) * half_extents.x;
    const vec3 y = vec3(transform[1]) * half_extents.y;
    const vec3 z = vec3(transform[2]) * half_extents.z;
    return std::max({length(x + y + z), length(x + y - z), length(x - y + z), length(x - y - z)});
}

/// The determinant of the matrix's linear part. Written out, with no matrix copied: a pose asks it of every transform it
/// takes.
inline auto get_linear_determinant(const mat4& transform) -> float
{
    const auto& x = transform[0];
    const auto& y = transform[1];
    const auto& z = transform[2];
    return x.x * (y.y * z.z - y.z * z.y) - x.y * (y.x * z.z - y.z * z.x) + x.z * (y.x * z.y - y.y * z.x);
}

/// Whether the matrix mirrors what it places (a negative scale on one axis or on all three): the triangles it draws then
/// wind the other way on screen.
inline auto is_mirrored(const mat4& transform) -> bool
{
    return get_linear_determinant(transform) < 0.0f;
}

} // namespace math
