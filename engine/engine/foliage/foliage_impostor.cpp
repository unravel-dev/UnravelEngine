#include "foliage_impostor.h"

#include <algorithm>
#include <cmath>

namespace unravel
{

namespace
{
/// Whether a direction's up component is so close to the axis that y cannot serve as its frame's up.
constexpr float IMPOSTOR_POLE_UP = 0.999f;

/// +1 for a value of 0 too, as the octahedron's fold needs.
auto sign_not_zero(float value) -> float
{
    return value >= 0.0f ? 1.0f : -1.0f;
}
} // namespace

auto encode_foliage_impostor_direction(const math::vec3& direction, bool upper_half) -> math::vec2
{
    math::vec3 d = direction;
    if(upper_half)
    {
        d.y = std::max(d.y, 0.0f);
    }
    const float sum = std::abs(d.x) + std::abs(d.y) + std::abs(d.z);
    d = sum > 0.0f ? d / sum : math::vec3(0.0f, 1.0f, 0.0f);
    if(upper_half)
    {
        // The diamond |x| + |z| <= 1 turned a quarter turn fills the square.
        return math::vec2(d.x + d.z, d.x - d.z) * 0.5f + 0.5f;
    }
    math::vec2 folded(d.x, d.z);
    if(d.y < 0.0f)
    {
        folded = math::vec2((1.0f - std::abs(d.z)) * sign_not_zero(d.x), (1.0f - std::abs(d.x)) * sign_not_zero(d.z));
    }
    return folded * 0.5f + 0.5f;
}

auto decode_foliage_impostor_direction(const math::vec2& point, bool upper_half) -> math::vec3
{
    const math::vec2 t = math::clamp(point, 0.0f, 1.0f) * 2.0f - 1.0f;
    math::vec3 d;
    if(upper_half)
    {
        d.x = (t.x + t.y) * 0.5f;
        d.z = (t.x - t.y) * 0.5f;
        d.y = 1.0f - std::abs(d.x) - std::abs(d.z);
    }
    else
    {
        d = math::vec3(t.x, 1.0f - std::abs(t.x) - std::abs(t.y), t.y);
        if(d.y < 0.0f)
        {
            const float x = d.x;
            d.x = (1.0f - std::abs(d.z)) * sign_not_zero(x);
            d.z = (1.0f - std::abs(x)) * sign_not_zero(d.z);
        }
    }
    return math::normalize(d);
}

auto get_foliage_impostor_frame_direction(const foliage_impostor_layout& layout, const math::ivec2& frame) -> math::vec3
{
    const float last = float(std::max(layout.frames, 2u) - 1u);
    return decode_foliage_impostor_direction(math::vec2(frame) / last, layout.upper_half);
}

auto get_foliage_impostor_blend(const foliage_impostor_layout& layout, const math::vec3& direction) -> foliage_impostor_blend
{
    const float last = float(std::max(layout.frames, 2u) - 1u);
    const math::vec2 grid = encode_foliage_impostor_direction(direction, layout.upper_half) * last;
    // The cell's corner below the point: the last cell holds the far edge.
    const math::vec2 cell = math::min(math::floor(grid), math::vec2(last - 1.0f));
    const math::vec2 f = grid - cell;
    const math::ivec2 c(cell);
    foliage_impostor_blend blend;
    if(f.x + f.y <= 1.0f)
    {
        blend.frames = {c, c + math::ivec2(1, 0), c + math::ivec2(0, 1)};
        blend.weights = math::vec3(1.0f - f.x - f.y, f.x, f.y);
    }
    else
    {
        blend.frames = {c + math::ivec2(1, 1), c + math::ivec2(0, 1), c + math::ivec2(1, 0)};
        blend.weights = math::vec3(f.x + f.y - 1.0f, 1.0f - f.x, 1.0f - f.y);
    }
    return blend;
}

auto get_foliage_impostor_basis(const math::vec3& direction) -> foliage_impostor_basis
{
    foliage_impostor_basis basis;
    basis.forward = -math::normalize(direction);
    const math::vec3 reference = std::abs(direction.y) > IMPOSTOR_POLE_UP ? math::vec3(0.0f, 0.0f, -1.0f) : math::vec3(0.0f, 1.0f, 0.0f);
    basis.right = math::normalize(math::cross(basis.forward, reference));
    basis.up = math::cross(basis.right, basis.forward);
    return basis;
}

} // namespace unravel
