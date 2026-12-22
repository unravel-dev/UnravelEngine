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

} // namespace math
