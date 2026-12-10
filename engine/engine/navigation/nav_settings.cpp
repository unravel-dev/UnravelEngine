#include "nav_settings.h"

#define XXH_INLINE_ALL
#include <filesystem/xxhash.h>

#include <algorithm>
#include <cmath>

namespace unravel
{
namespace
{
/// The fewest voxels along a tile's side, however coarse the detail or small the tile.
constexpr int min_tile_cells = 8;
/// The most voxels along a tile's side: a finer grid makes tiles whose builds take seconds.
constexpr int max_tile_cells = 1024;
/// Voxels past the agent's radius that a tile's border reads, so contours at the tile edge agree with the
/// neighbour's.
constexpr int border_margin_cells = 3;
/// The longest contour edge along a wall, in metres.
constexpr float max_edge_length_metres = 12.0f;
/// Regions with a side shorter than this many metres are dropped.
constexpr float min_region_side_metres = 2.0f;
/// Regions with a side shorter than this many metres are merged into a neighbour.
constexpr float merge_region_side_metres = 6.0f;
/// The detail mesh samples the ground every this many voxels.
constexpr float detail_sample_cells = 6.0f;

/// The share of the agent radius a voxel spans at @p detail.
auto get_detail_divisor(nav_detail detail) -> float
{
    switch(detail)
    {
        case nav_detail::coarse:
            return 2.0f;
        case nav_detail::fine:
            return 4.0f;
        case nav_detail::standard:
        default:
            return 3.0f;
    }
}

/// The tile index of world coordinate @p value on tiles of @p tile_size metres.
auto to_tile_index(float value, float tile_size) -> int32_t
{
    return int32_t(std::floor(value / tile_size));
}
} // namespace

auto get_builtin_nav_areas() -> std::vector<nav_area_type>
{
    return {
        nav_area_type{"Walkable", 1.0f, math::color(0.25f, 0.62f, 1.0f, 1.0f)},
        nav_area_type{"Not Walkable", 1.0f, math::color(0.9f, 0.2f, 0.2f, 1.0f)},
        nav_area_type{"Jump", 1.0f, math::color(1.0f, 0.78f, 0.2f, 1.0f)},
    };
}

auto nav_build_config::get_tile_bounds(const nav_tile_coord& coord, float min_y, float max_y) const -> math::bbox
{
    math::bbox bounds = get_tile_square(coord, min_y, max_y);
    const float border = float(border_cells) * cell_size;
    bounds.min.x -= border;
    bounds.min.z -= border;
    bounds.max.x += border;
    bounds.max.z += border;
    return bounds;
}

auto nav_build_config::get_tile_square(const nav_tile_coord& coord, float min_y, float max_y) const -> math::bbox
{
    const float x0 = float(coord.x) * tile_size;
    const float z0 = float(coord.z) * tile_size;
    return math::bbox(math::vec3(x0, min_y, z0), math::vec3(x0 + tile_size, max_y, z0 + tile_size));
}

auto make_nav_build_config(const nav_agent_type& agent, nav_detail detail, float tile_size) -> nav_build_config
{
    nav_build_config config;
    const float radius = std::max(agent.radius, 0.01f);
    const float height = std::max(agent.height, 0.05f);
    const float climb = std::max(agent.step_height, 0.0f);

    config.tile_size = std::max(tile_size, 1.0f);
    const float wanted_cell = radius / get_detail_divisor(detail);
    config.tile_cells = std::clamp(int(std::lround(config.tile_size / wanted_cell)), min_tile_cells, max_tile_cells);
    config.cell_size = config.tile_size / float(config.tile_cells);
    config.cell_height = config.cell_size * 0.5f;

    config.walkable_height = std::max(3, int(std::ceil(height / config.cell_height)));
    config.walkable_climb = int(std::floor(climb / config.cell_height));
    config.walkable_radius = int(std::ceil(radius / config.cell_size));
    config.walkable_slope = std::clamp(agent.max_slope, 0.0f, 89.0f);
    config.border_cells = config.walkable_radius + border_margin_cells;
    config.generate_links = agent.generate_links;
    if(config.generate_links)
    {
        config.max_drop = std::max(agent.max_drop, 0.0f);
        config.max_jump = std::max(agent.max_jump, 0.0f);
        // A tile reads far enough past its edge to see across the widest gap it jumps, with a landing beyond.
        const float reach = config.max_jump * 2.0f + radius * 4.0f;
        config.border_cells = std::max(config.border_cells, int(std::ceil(reach / config.cell_size)) + border_margin_cells);
    }

    config.agent_height = height;
    config.agent_radius = radius;
    config.agent_climb = climb;

    config.max_edge_length = int(std::lround(max_edge_length_metres / config.cell_size));
    config.max_simplification_error = 1.3f;
    const float min_side = min_region_side_metres / config.cell_size;
    const float merge_side = merge_region_side_metres / config.cell_size;
    config.min_region_area = int(std::lround(min_side * min_side));
    config.merge_region_area = int(std::lround(merge_side * merge_side));
    config.detail_sample_distance = config.cell_size * detail_sample_cells;
    config.detail_sample_max_error = config.cell_height;
    config.max_vertices_per_polygon = 6;
    return config;
}

auto hash_nav_build_config(const nav_build_config& config) -> uint64_t
{
    const float floats[] = {config.tile_size,
                            config.cell_size,
                            config.cell_height,
                            config.walkable_slope,
                            config.agent_height,
                            config.agent_radius,
                            config.agent_climb,
                            config.max_simplification_error,
                            config.detail_sample_distance,
                            config.detail_sample_max_error};
    const int32_t ints[] = {config.tile_cells,
                            config.border_cells,
                            config.walkable_height,
                            config.walkable_climb,
                            config.walkable_radius,
                            config.max_edge_length,
                            config.min_region_area,
                            config.merge_region_area,
                            config.max_vertices_per_polygon};
    const uint64_t hash = XXH3_64bits_withSeed(ints, sizeof(ints), XXH3_64bits(floats, sizeof(floats)));
    if(!config.generate_links)
    {
        return hash;
    }
    const float links[] = {config.max_drop, config.max_jump};
    return XXH3_64bits_withSeed(links, sizeof(links), hash);
}

auto get_nav_tiles_in(const math::bbox& bounds, float tile_size) -> std::vector<nav_tile_coord>
{
    std::vector<nav_tile_coord> tiles;
    if(!(tile_size > 0.0f) || bounds.max.x < bounds.min.x || bounds.max.z < bounds.min.z)
    {
        return tiles;
    }
    const int32_t x0 = to_tile_index(bounds.min.x, tile_size);
    const int32_t z0 = to_tile_index(bounds.min.z, tile_size);
    // A box that ends exactly on a tile edge does not reach into the next tile.
    const int32_t x1 = std::max(x0, int32_t(std::ceil(bounds.max.x / tile_size)) - 1);
    const int32_t z1 = std::max(z0, int32_t(std::ceil(bounds.max.z / tile_size)) - 1);
    tiles.reserve(size_t(x1 - x0 + 1) * size_t(z1 - z0 + 1));
    for(int32_t z = z0; z <= z1; ++z)
    {
        for(int32_t x = x0; x <= x1; ++x)
        {
            tiles.push_back({x, z});
        }
    }
    return tiles;
}

auto to_recast_area(uint8_t area) -> uint8_t
{
    if(area == nav_area::not_walkable || area >= NAV_MAX_AREAS)
    {
        return 0;
    }
    return uint8_t(area + 1);
}

auto from_recast_area(uint8_t area_id) -> uint8_t
{
    if(area_id == 0 || area_id > NAV_MAX_AREAS)
    {
        return nav_area::not_walkable;
    }
    return uint8_t(area_id - 1);
}

} // namespace unravel
