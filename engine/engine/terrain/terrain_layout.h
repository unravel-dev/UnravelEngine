#pragma once

#include <math/math.h>

#include <cstdint>

namespace unravel
{

/**
 * @brief The grid a terrain is baked to: height samples a fixed distance apart, split into square tiles that share
 * their edge samples, and the height range every sample is stored in.
 *
 * The terrain's local space has its first sample at the origin, x across the columns and z along the rows, y up.
 * Heights are 16-bit over [height_min, height_max] for the whole terrain, so neighbouring tiles store an edge sample
 * as the same number and their seams match exactly, on the GPU and in the physics height fields alike.
 */
struct terrain_layout
{
    /// The least and most quads along a tile's edge.
    static constexpr uint32_t MIN_TILE_QUADS = 32;
    static constexpr uint32_t MAX_TILE_QUADS = 1024;
    /// The most tiles along each side.
    static constexpr uint32_t MAX_TILES = 64;
    /// The quads along the edge of the smallest patch the renderer draws: the height atlas holds the levels down to
    /// patches of this size.
    static constexpr uint32_t MIN_PATCH_QUADS = 16;
    /// The largest number a stored height takes.
    static constexpr uint32_t HEIGHT_STEPS = 65535;

    /// Distance between neighbouring samples, in metres.
    float sample_spacing = 1.0f;
    /// Quads along a tile's edge: a power of two from MIN_TILE_QUADS to MAX_TILE_QUADS.
    uint32_t tile_quads = 256;
    /// Tiles across x and along z.
    uint32_t tiles_x = 2;
    uint32_t tiles_z = 2;
    /// The height range samples are stored in, in metres of the terrain's local space.
    float height_min = -100.0f;
    float height_max = 400.0f;

    /// The layout with every value moved into its allowed range.
    auto sanitized() const -> terrain_layout;

    /// Whether every value is in its allowed range.
    auto is_valid() const -> bool;

    /// A tile's edge, in metres.
    auto get_tile_size() const -> float
    {
        return float(tile_quads) * sample_spacing;
    }

    /// The terrain's extent across x and z, in metres.
    auto get_size() const -> math::vec2
    {
        return {float(tiles_x) * get_tile_size(), float(tiles_z) * get_tile_size()};
    }

    /// Samples across x and along z, for the whole terrain.
    auto get_samples_x() const -> uint32_t
    {
        return tiles_x * tile_quads + 1;
    }
    auto get_samples_z() const -> uint32_t
    {
        return tiles_z * tile_quads + 1;
    }

    auto get_tile_count() const -> uint32_t
    {
        return tiles_x * tiles_z;
    }

    /// Metres one height step stands for.
    auto get_height_step() const -> float
    {
        return (height_max - height_min) / float(HEIGHT_STEPS);
    }

    /// @p height in metres as the stored number, clamped to the range.
    auto encode_height(float height) const -> uint16_t;

    /// The stored number @p value in metres.
    auto decode_height(uint16_t value) const -> float
    {
        return height_min + float(value) * get_height_step();
    }

    /// The box the terrain can fill in its local space: its extent and its height range.
    auto get_local_bounds() const -> math::bbox;

    /// Levels of the height atlas: level 0 is every sample, each next one every second sample of the one before,
    /// down to patches of MIN_PATCH_QUADS.
    auto get_atlas_level_count() const -> uint32_t;

    /// Width and height, in samples, of one tile's height atlas (terrain_tile::atlas).
    auto get_atlas_width() const -> uint32_t;
    auto get_atlas_height() const -> uint32_t;

    /// Where level @p level of a tile's height atlas starts: the corner of its border, in samples.
    auto get_atlas_level_origin(uint32_t level) const -> math::uvec2;

    /// Samples along each edge of level @p level, its border not counted.
    auto get_atlas_level_samples(uint32_t level) const -> uint32_t
    {
        return (tile_quads >> level) + 1;
    }

    /// Node sizes the min/max tree keeps, from MIN_PATCH_QUADS quads to a whole tile.
    auto get_node_level_count() const -> uint32_t;

    /// Nodes along an edge of node level @p level (nodes of MIN_PATCH_QUADS << level quads).
    auto get_nodes_per_edge(uint32_t level) const -> uint32_t
    {
        return tile_quads / (MIN_PATCH_QUADS << level);
    }

    /// Where node level @p level starts in terrain_tile::node_bounds, in nodes.
    auto get_node_level_offset(uint32_t level) const -> uint32_t;

    /// Every node of a tile, all levels together.
    auto get_node_count() const -> uint32_t;

    /// Where node @p node's error at atlas level @p level (from 1) is in terrain_tile::node_errors.
    auto get_node_error_index(uint32_t node, uint32_t level) const -> size_t
    {
        return size_t(node) * (get_atlas_level_count() - 1) + (level - 1);
    }

    /// Every node's error at every atlas level from 1: the size of terrain_tile::node_errors.
    auto get_node_error_count() const -> size_t
    {
        return size_t(get_node_count()) * (get_atlas_level_count() - 1);
    }

    friend auto operator==(const terrain_layout& a, const terrain_layout& b) -> bool
    {
        return a.sample_spacing == b.sample_spacing && a.tile_quads == b.tile_quads && a.tiles_x == b.tiles_x &&
               a.tiles_z == b.tiles_z && a.height_min == b.height_min && a.height_max == b.height_max;
    }
    friend auto operator!=(const terrain_layout& a, const terrain_layout& b) -> bool
    {
        return !(a == b);
    }
};

} // namespace unravel
