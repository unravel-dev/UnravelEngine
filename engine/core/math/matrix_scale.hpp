#pragma once

#include "detail/glm_includes.h"

#include <algorithm>

namespace math
{
using namespace glm;

/// The largest scale of the matrix's axes: how far what it places reaches compared to the unscaled thing.
inline auto get_max_axis_scale(const mat4& transform) -> float
{
    return std::max({length(vec3(transform[0])), length(vec3(transform[1])), length(vec3(transform[2]))});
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
