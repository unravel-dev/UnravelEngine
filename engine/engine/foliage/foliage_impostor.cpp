#include "foliage_impostor.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace unravel
{

namespace
{
/// Whether a direction's up component is so close to the axis that y cannot serve as its frame's up.
constexpr float IMPOSTOR_POLE_UP = 0.999f;

/// The length of a mean of unit normals at and above which they count as agreeing: the spread they stand for is too
/// small to widen a highlight.
constexpr float IMPOSTOR_AGREEING_LENGTH = 0.9999f;

/// +1 for a value of 0 too, as the octahedron's fold needs.
auto sign_not_zero(float value) -> float
{
    return value >= 0.0f ? 1.0f : -1.0f;
}

/// The unit normal an atlas texel's red and green bytes hold: the G-buffer's octahedron (decodeNormalOctahedron).
auto decode_impostor_atlas_normal(uint8_t red, uint8_t green) -> math::vec3
{
    const float x = float(red) / 255.0f * 2.0f - 1.0f;
    const float y = float(green) / 255.0f * 2.0f - 1.0f;
    math::vec3 n(x, y, 1.0f - std::abs(x) - std::abs(y));
    if(n.z < 0.0f)
    {
        n.x = (1.0f - std::abs(y)) * sign_not_zero(x);
        n.y = (1.0f - std::abs(x)) * sign_not_zero(y);
    }
    return math::normalize(n);
}

/// @p roughness widened by the spread of unit normals whose mean is @p mean_length long: the concentration of the von
/// Mises-Fisher lobe with that mean length, its spread added to the squared alpha (roughness squared) the
/// distribution reads.
auto get_impostor_spread_roughness(float roughness, float mean_length) -> float
{
    if(!(mean_length < IMPOSTOR_AGREEING_LENGTH))
    {
        return roughness;
    }
    const float length = std::max(mean_length, 1e-4f);
    const float concentration = (3.0f * length - length * length * length) / (1.0f - length * length);
    const float alpha = roughness * roughness;
    const float widened = std::sqrt(alpha * alpha + 1.0f / concentration);
    return std::sqrt(std::min(widened, 1.0f));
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

void widen_foliage_impostor_roughness(const std::vector<uint8_t>& color,
                                      std::vector<uint8_t>& normal,
                                      uint32_t size,
                                      uint32_t frames,
                                      uint32_t reach)
{
    const size_t texels = size_t(size) * size;
    if(frames == 0 || size < frames || color.size() < texels * 4 || normal.size() < texels * 4)
    {
        return;
    }
    const uint32_t frame_size = size / frames;
    std::vector<math::vec3> normals(texels, math::vec3(0.0f));
    for(size_t texel = 0; texel < texels; ++texel)
    {
        if(color[texel * 4 + 3] != 0)
        {
            normals[texel] = decode_impostor_atlas_normal(normal[texel * 4], normal[texel * 4 + 1]);
        }
    }
    for(uint32_t y = 0; y < size; ++y)
    {
        // The rows and columns of the texel's own frame within reach: a frame never reads another frame's texels.
        const uint32_t frame_top = y / frame_size * frame_size;
        const uint32_t row_first = std::max(y, frame_top + reach) - reach;
        const uint32_t row_last = std::min({y + reach, frame_top + frame_size - 1, size - 1});
        for(uint32_t x = 0; x < size; ++x)
        {
            const size_t texel = size_t(y) * size + x;
            if(color[texel * 4 + 3] == 0)
            {
                continue;
            }
            const uint32_t frame_left = x / frame_size * frame_size;
            const uint32_t column_first = std::max(x, frame_left + reach) - reach;
            const uint32_t column_last = std::min({x + reach, frame_left + frame_size - 1, size - 1});
            math::vec3 sum(0.0f);
            uint32_t count = 0;
            for(uint32_t ny = row_first; ny <= row_last; ++ny)
            {
                for(uint32_t nx = column_first; nx <= column_last; ++nx)
                {
                    const size_t neighbour = size_t(ny) * size + nx;
                    if(color[neighbour * 4 + 3] != 0)
                    {
                        sum += normals[neighbour];
                        ++count;
                    }
                }
            }
            const float roughness = float(normal[texel * 4 + 2]) / 255.0f;
            const float widened = get_impostor_spread_roughness(roughness, math::length(sum) / float(count));
            const auto widened_byte = uint8_t(std::lround(std::clamp(widened, 0.0f, 1.0f) * 255.0f));
            normal[texel * 4 + 2] = std::max(normal[texel * 4 + 2], widened_byte);
        }
    }
}

auto get_foliage_impostor_far_colour(const std::vector<uint8_t>& color) -> math::vec4
{
    // The sRGB transfer function's inverse, a table for the 256 bytes.
    std::array<float, 256> linear{};
    for(size_t value = 0; value < linear.size(); ++value)
    {
        const float encoded = float(value) / 255.0f;
        linear[value] = encoded <= 0.04045f ? encoded / 12.92f : std::pow((encoded + 0.055f) / 1.055f, 2.4f);
    }
    double red = 0.0;
    double green = 0.0;
    double blue = 0.0;
    double coverage = 0.0;
    for(size_t texel = 0; texel + 3 < color.size(); texel += 4)
    {
        const double weight = double(color[texel + 3]) / 255.0;
        red += weight * linear[color[texel]];
        green += weight * linear[color[texel + 1]];
        blue += weight * linear[color[texel + 2]];
        coverage += weight;
    }
    if(!(coverage > 0.0))
    {
        return math::vec4(0.0f);
    }
    return math::vec4(float(red / coverage), float(green / coverage), float(blue / coverage), 1.0f);
}

} // namespace unravel
