#pragma once

#include "terrain_layout.h"

#include <filesystem/filesystem.h>
#include <hpp/optional.hpp>
#include <math/math.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace unravel
{

class terrain_gpu_data;
class mesh;
struct terrain_tile_gi;

/**
 * @brief One tile of a baked terrain: its heights, holes, culling bounds and collision, as the renderer, the physics
 * and the height queries read them.
 *
 * Heights are stored once, in the layout the GPU reads (the height atlas), and the CPU queries read the same samples:
 * what a ray or a script measures is what is drawn.
 */
struct terrain_tile
{
    /**
     * The tile's heights as the renderer reads them: level 0 holds every sample, each next level every second sample of
     * the one before, filtered over the whole terrain so neighbouring tiles agree at their seams. Each level keeps a
     * border of one sample from the neighbouring tiles (the terrain's edge repeated where there is none), so normals
     * read across a seam. terrain_layout::get_atlas_width by get_atlas_height numbers, row by row along z.
     */
    std::vector<uint16_t> atlas;
    /// The least and greatest stored height of each node, two numbers a node, every node level after the one before
    /// (terrain_layout::get_node_level_offset).
    std::vector<uint16_t> node_bounds;
    /**
     * How far each node's surface drawn at each coarser level lies from its level-0 surface at most, in height steps
     * rounded up: per node (every node level, as node_bounds) one number for each atlas level from 1
     * (terrain_layout::get_node_error_index). The renderer draws a node at a coarser level only where this error
     * projects to no more pixels than it allows.
     */
    std::vector<uint16_t> node_errors;
    /// One bit per quad, row by row along z, set where the quad is a hole; empty when the tile has none.
    std::vector<uint8_t> holes;
    /// The tile's Box3D height field (b3HeightFieldData, holes and all), cooked when it was baked; empty when the
    /// project's physics does not use Box3D.
    std::vector<uint8_t> box3d_height_field;
    /**
     * The tile's control map: per level-0 sample, row by row along z, the two layers painted most there and how far
     * the second covers the first (make_terrain_control). Empty where nothing is painted: the first layer everywhere.
     */
    std::vector<uint32_t> control;
    /// What global illumination represents the tile by (terrain_gi.h), baked with it; shared by the bakes that keep
    /// the tile.
    std::shared_ptr<const terrain_tile_gi> gi;

    /// The stored height of sample (@p x, @p z) of level 0, both from 0 to tile_quads.
    auto get_height(const terrain_layout& layout, uint32_t x, uint32_t z) const -> uint16_t;

    /// How far node @p node's surface drawn at atlas level @p level lies from its level-0 surface at most, in metres
    /// (node_errors); 0 at level 0.
    auto get_node_error(const terrain_layout& layout, uint32_t node, uint32_t level) const -> float;

    /// Whether quad (@p x, @p z) is a hole.
    auto is_hole(const terrain_layout& layout, uint32_t x, uint32_t z) const -> bool;

    /// Whether any quad of the tile is a hole.
    auto has_holes() const -> bool
    {
        return !holes.empty();
    }

    /// The control value of sample (@p x, @p z) of level 0 (make_terrain_control); 0 where nothing is painted.
    auto get_control(const terrain_layout& layout, uint32_t x, uint32_t z) const -> uint32_t;

    /// The layer painted most over quad (@p x, @p z), from the control values of its four corners; 0 where nothing is
    /// painted.
    auto get_quad_layer(const terrain_layout& layout, uint32_t x, uint32_t z) const -> uint32_t;

    /// The layer painted most over the whole tile: the one most of its quads have; 0 where nothing is painted.
    auto get_main_layer(const terrain_layout& layout) const -> uint32_t;
};

/// A control value: @p base, the layer painted most at a sample, @p overlay, the next, and @p blend (0 to 255), how far
/// the overlay covers the base. The bytes are the control map's red, green and blue.
inline auto make_terrain_control(uint32_t base, uint32_t overlay, uint32_t blend) -> uint32_t
{
    return (base & 0xffu) | ((overlay & 0xffu) << 8u) | ((blend & 0xffu) << 16u);
}

/// The parts of a control value (make_terrain_control).
struct terrain_control
{
    /// The layer painted most at the sample.
    uint32_t base = 0;
    /// The next layer.
    uint32_t overlay = 0;
    /// 0 to 255: how far the overlay covers the base.
    uint32_t blend = 0;
};

/// Control value @p value taken apart.
inline auto decode_terrain_control(uint32_t value) -> terrain_control
{
    return {value & 0xffu, (value >> 8u) & 0xffu, (value >> 16u) & 0xffu};
}

/// A ray's hit on a terrain, in its local space.
struct terrain_ray_hit
{
    /// Distance along the ray, in multiples of its direction.
    float distance = 0.0f;
    math::vec3 position{0.0f};
    math::vec3 normal{0.0f, 1.0f, 0.0f};
};

/**
 * @brief A baked terrain: its layout and its tiles, as one bake of the terrain's modifiers made them.
 *
 * Immutable once published: a change of the terrain makes a new terrain_data, so readers hold the one they started
 * with. The GPU copy is made by the renderer at the first draw and lives as long as this object.
 */
class terrain_data
{
public:
    terrain_data();
    ~terrain_data();
    terrain_data(const terrain_data&) = delete;
    auto operator=(const terrain_data&) -> terrain_data& = delete;

    /// The version of the file format and of what a bake writes: files of another version are baked again.
    static constexpr uint32_t FORMAT_VERSION = 6;

    terrain_layout layout;
    /// layout.tiles_x by layout.tiles_z tiles, row by row along z.
    std::vector<terrain_tile> tiles;
    /// The content hash of what the terrain was baked from (terrain_component::get_bake_key).
    uint64_t key = 0;

    auto get_tile(uint32_t tile_x, uint32_t tile_z) const -> const terrain_tile&
    {
        return tiles[size_t(tile_z) * layout.tiles_x + tile_x];
    }

    /// Whether the data holds every tile its layout names, each of the size the layout gives.
    auto is_complete() const -> bool;

    /// Whether any tile has a hole.
    auto has_holes() const -> bool;

    /// The stored height of sample (@p x, @p z) of the whole terrain (0 to get_samples_x - 1, 0 to get_samples_z - 1).
    auto get_sample(uint32_t x, uint32_t z) const -> uint16_t;

    /// Whether quad (@p x, @p z) of the whole terrain is a hole.
    auto is_hole(uint32_t x, uint32_t z) const -> bool;

    /**
     * @brief The height of the surface above @p local (x and z of the terrain's local space), in metres, on the
     * triangle the renderer and the physics draw there. None outside the terrain and over a hole.
     */
    auto sample_height(const math::vec2& local) const -> hpp::optional<float>;

    /// The surface's unit normal at @p local: the normal of the triangle there; up outside the terrain.
    auto sample_normal(const math::vec2& local) const -> math::vec3;

    /// The layer painted most at @p local (the quad there, as the physics reads it); none outside the terrain and over a
    /// hole.
    auto sample_layer(const math::vec2& local) const -> hpp::optional<uint32_t>;

    /// How much of the ground layer @p layer covers at @p local, 0 to 1: the share each corner of the quad there gives
    /// it (the control map's base and overlay), blended across the quad. 0 outside the terrain and over a hole; layer 0
    /// covers ground nothing is painted on.
    auto sample_layer_weight(const math::vec2& local, uint32_t layer) const -> float;

    /// The control value of sample (@p x, @p z) of the whole terrain (make_terrain_control); 0 where nothing is painted.
    auto get_control(uint32_t x, uint32_t z) const -> uint32_t;

    /**
     * @brief The first point where the ray from @p origin along @p direction (local space) meets the surface within
     * @p max_distance multiples of @p direction. Holes let the ray through.
     */
    auto raycast(const math::vec3& origin, const math::vec3& direction, float max_distance) const
        -> hpp::optional<terrain_ray_hit>;

    /// The renderer's copy on the GPU, made at its first draw (terrain_renderer).
    auto get_gpu_data() const -> terrain_gpu_data*
    {
        return gpu_.get();
    }
    void set_gpu_data(std::unique_ptr<terrain_gpu_data> gpu) const;

    /// The mesh global illumination places the terrain by (make_terrain_gi_mesh), made while GI runs.
    auto get_gi_mesh() const -> const std::shared_ptr<mesh>&
    {
        return gi_mesh_;
    }
    void set_gi_mesh(std::shared_ptr<mesh> gi_mesh) const
    {
        gi_mesh_ = std::move(gi_mesh);
    }

private:
    mutable std::unique_ptr<terrain_gpu_data> gpu_;
    mutable std::shared_ptr<mesh> gi_mesh_;
};

/**
 * @brief The bytes of @p tile's Box3D height field: its level-0 heights over the terrain's whole height range, so tiles
 * line up exactly, its holes, and as each cell's material the layer painted most there (get_quad_layer). Empty when the
 * tile has no heights.
 */
auto cook_box3d_height_field(const terrain_layout& layout, const terrain_tile& tile) -> std::vector<uint8_t>;

/// What a deployed terrain carries besides its heights: what the game's physics and renderer read.
struct terrain_contents
{
    /// Box3D height fields on every tile (cooked when missing), or on none.
    bool box3d_height_fields = true;
    /// Each tile's global illumination representation, or none: a profile without GI ships none.
    bool gi = true;
};

/**
 * @brief @p data carrying what @p wanted names: a deploy ships what its physics and renderer read. @p data itself when
 * it is so already, else a copy. GI is only ever left out: a bake that has none keeps none.
 */
auto match_terrain_contents(const std::shared_ptr<const terrain_data>& data, const terrain_contents& wanted)
    -> std::shared_ptr<const terrain_data>;

/// Writes @p data to the file at @p path as a binary document. False when it could not be written.
auto save_terrain_data(const fs::path& path, const terrain_data& data) -> bool;

/// Reads the terrain at @p path; null when there is none or it is of another FORMAT_VERSION.
auto load_terrain_data(const fs::path& path) -> std::shared_ptr<terrain_data>;

} // namespace unravel
