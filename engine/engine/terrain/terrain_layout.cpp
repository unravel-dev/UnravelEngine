#include "terrain_layout.h"

#include <algorithm>
#include <cmath>

namespace unravel
{

namespace
{
/// The power of two nearest @p value within the tile limits, rounding a value between two down.
auto snap_tile_quads(uint32_t value) -> uint32_t
{
    uint32_t snapped = terrain_layout::MIN_TILE_QUADS;
    while(snapped < terrain_layout::MAX_TILE_QUADS && snapped * 2 <= value)
    {
        snapped *= 2;
    }
    return snapped;
}

/// Whether @p value is a power of two.
auto is_power_of_two(uint32_t value) -> bool
{
    return value != 0 && (value & (value - 1)) == 0;
}

/// The base-2 logarithm of a power of two.
auto log2_of_power(uint32_t value) -> uint32_t
{
    uint32_t log = 0;
    while(value > 1)
    {
        value >>= 1;
        ++log;
    }
    return log;
}

/// The least sample spacing, in metres: below it a tile's samples could not be told apart in float positions.
constexpr float MIN_SAMPLE_SPACING = 0.05f;
/// The most sample spacing, in metres.
constexpr float MAX_SAMPLE_SPACING = 64.0f;
/// The least height range, in metres.
constexpr float MIN_HEIGHT_RANGE = 1.0f;
/// The border of samples each atlas level keeps from its neighbours, on every side.
constexpr uint32_t ATLAS_BORDER = 1;
} // namespace

auto terrain_layout::sanitized() const -> terrain_layout
{
    terrain_layout result = *this;
    result.sample_spacing = std::isfinite(sample_spacing) ? std::clamp(sample_spacing, MIN_SAMPLE_SPACING, MAX_SAMPLE_SPACING) : 1.0f;
    result.tile_quads = snap_tile_quads(tile_quads);
    result.tiles_x = std::clamp(tiles_x, 1u, MAX_TILES);
    result.tiles_z = std::clamp(tiles_z, 1u, MAX_TILES);
    result.height_min = std::isfinite(height_min) ? height_min : 0.0f;
    result.height_max = std::isfinite(height_max) ? height_max : result.height_min + MIN_HEIGHT_RANGE;
    if(result.height_max < result.height_min + MIN_HEIGHT_RANGE)
    {
        result.height_max = result.height_min + MIN_HEIGHT_RANGE;
    }
    return result;
}

auto terrain_layout::is_valid() const -> bool
{
    return std::isfinite(sample_spacing) && sample_spacing >= MIN_SAMPLE_SPACING && sample_spacing <= MAX_SAMPLE_SPACING &&
           is_power_of_two(tile_quads) && tile_quads >= MIN_TILE_QUADS && tile_quads <= MAX_TILE_QUADS && tiles_x >= 1 &&
           tiles_x <= MAX_TILES && tiles_z >= 1 && tiles_z <= MAX_TILES && std::isfinite(height_min) &&
           std::isfinite(height_max) && height_max >= height_min + MIN_HEIGHT_RANGE;
}

auto terrain_layout::encode_height(float height) const -> uint16_t
{
    const float range = height_max - height_min;
    const float normalized = std::clamp((height - height_min) / range, 0.0f, 1.0f);
    return uint16_t(std::lround(normalized * float(HEIGHT_STEPS)));
}

auto terrain_layout::get_local_bounds() const -> math::bbox
{
    const math::vec2 size = get_size();
    return math::bbox(0.0f, height_min, 0.0f, size.x, height_max, size.y);
}

auto terrain_layout::get_atlas_level_count() const -> uint32_t
{
    return log2_of_power(tile_quads / MIN_PATCH_QUADS) + 1;
}

auto terrain_layout::get_atlas_width() const -> uint32_t
{
    // Level 0 on the left, the smaller levels stacked in a column beside it.
    const uint32_t level0 = get_atlas_level_samples(0) + 2 * ATLAS_BORDER;
    const uint32_t level1 = get_atlas_level_samples(1) + 2 * ATLAS_BORDER;
    return level0 + level1;
}

auto terrain_layout::get_atlas_height() const -> uint32_t
{
    const uint32_t level0 = get_atlas_level_samples(0) + 2 * ATLAS_BORDER;
    uint32_t column = 0;
    for(uint32_t level = 1; level < get_atlas_level_count(); ++level)
    {
        column += get_atlas_level_samples(level) + 2 * ATLAS_BORDER;
    }
    return std::max(level0, column);
}

auto terrain_layout::get_atlas_level_origin(uint32_t level) const -> math::uvec2
{
    if(level == 0)
    {
        return {0u, 0u};
    }
    uint32_t y = 0;
    for(uint32_t above = 1; above < level; ++above)
    {
        y += get_atlas_level_samples(above) + 2 * ATLAS_BORDER;
    }
    return {get_atlas_level_samples(0) + 2 * ATLAS_BORDER, y};
}

auto terrain_layout::get_node_level_count() const -> uint32_t
{
    return log2_of_power(tile_quads / MIN_PATCH_QUADS) + 1;
}

auto terrain_layout::get_node_level_offset(uint32_t level) const -> uint32_t
{
    uint32_t offset = 0;
    for(uint32_t below = 0; below < level; ++below)
    {
        const uint32_t per_edge = get_nodes_per_edge(below);
        offset += per_edge * per_edge;
    }
    return offset;
}

auto terrain_layout::get_node_count() const -> uint32_t
{
    return get_node_level_offset(get_node_level_count());
}

} // namespace unravel
