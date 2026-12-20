#pragma once
#include <engine/engine_export.h>

#include <engine/assets/asset_handle.h>
#include <math/math.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace unravel
{
class mesh;
class material;

/// How the pieces of a destructible are laid out. Persisted by value: new values go last.
enum class fracture_pattern : std::uint8_t
{
    /// Pieces of similar size spread through the whole object.
    uniform = 0,
    /// Small pieces gathered around a few points, large ones elsewhere: an object that took a hit.
    clustered = 1,
    /// Rings and sectors around a point, cut straight through the object's thinnest side: glass, a panel.
    radial = 2,
    /// Parallel slabs across one axis: planks, a log.
    slices = 3,
    /// Rows of offset boxes: masonry.
    bricks = 4,
};

/// An axis of the object's own space. Persisted by value: new values go last.
enum class fracture_axis : std::uint8_t
{
    /// Chosen from the object's size: the thinnest side for radial cuts, the longest for slices.
    automatic = 0,
    x = 1,
    y = 2,
    z = 3,
};

/**
 * @struct destructible_recipe
 * @brief How a model is cut into pieces: the content of a .destructible file. The editor cuts the model when the
 * asset compiles; the game loads only the pieces.
 */
struct destructible_recipe
{
    /// The recipe format this build writes. Older files are upgraded when they load.
    static constexpr std::uint32_t current_version = 1;

    /// The format of the file this recipe was read from.
    std::uint32_t version{current_version};

    /// The model to cut.
    asset_handle<mesh> source;

    /// How the pieces are laid out.
    fracture_pattern pattern{fracture_pattern::uniform};

    /// How many pieces to cut, for the uniform and clustered patterns. Parts of a piece that do not touch end up as
    /// pieces of their own, and pieces smaller than min_piece_volume join a neighbour.
    std::uint32_t piece_count{24};

    /// How many larger groups the pieces are cut inside, 0 for none. Large objects break into these groups first.
    std::uint32_t chunk_count{0};

    /// The same seed always cuts the same pieces.
    std::uint32_t seed{1};

    /// Clustered: how many points the small pieces gather around.
    std::uint32_t cluster_count{3};
    /// Clustered: how far the small pieces spread from their point, as a fraction of the object's size.
    float cluster_spread{0.15f};

    /// Radial: the centre of the rings, offset from the middle of the object, in the object's own space.
    math::vec3 radial_center{0.0f};
    /// Radial: the axis the cuts run along.
    fracture_axis radial_axis{fracture_axis::automatic};
    /// Radial: how many rings of pieces surround the centre.
    std::uint32_t radial_rings{4};
    /// Radial: how many pieces each ring has.
    std::uint32_t radial_sectors{8};
    /// Radial: how far pieces stray from a regular pattern, 0 to 1.
    float radial_jitter{0.3f};

    /// Slices: the axis the slabs are stacked along.
    fracture_axis slice_axis{fracture_axis::automatic};
    /// Slices: how many slabs.
    std::uint32_t slice_count{6};
    /// Slices: how far the cuts stray from even spacing, 0 to 1.
    float slice_jitter{0.2f};

    /// Bricks: the size of one brick in meters: length along the object's longer horizontal side, height, depth.
    math::vec3 brick_size{0.4f, 0.2f, 0.2f};
    /// Bricks: how far every other row is shifted, as a fraction of a brick's length.
    float brick_row_offset{0.5f};

    /// The material of the faces the cut opens. Without one they show the model's first material.
    asset_handle<material> interior_material;
    /// Meters per texture repeat on the faces the cut opens.
    float interior_uv_scale{1.0f};

    /// Pieces smaller than this, in cubic meters, join the neighbour they touch most.
    float min_piece_volume{0.0f};
    /// The scale the model is drawn at: the model is cut as if stretched by it, so the pieces come out evenly sized
    /// where it is drawn, and sizes in meters (brick size, minimum piece volume) are measured there. The pieces stay in
    /// the model's own space.
    math::vec3 cut_scale{1.0f};

    /// The cut scale the cut uses: each axis made positive and kept between a thousandth and a thousand, 1 where it is
    /// not a number or zero.
    auto get_cut_scale() const -> math::vec3
    {
        math::vec3 scale(1.0f);
        for(int axis = 0; axis < 3; ++axis)
        {
            const float value = std::abs(cut_scale[axis]);
            scale[axis] = std::isfinite(value) && value > 0.0f ? std::clamp(value, 1e-3f, 1e3f) : 1.0f;
        }
        return scale;
    }
};

} // namespace unravel
