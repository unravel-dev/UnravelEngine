#pragma once
#include <engine/engine_export.h>

#include <engine/assets/asset_handle.h>

#include <math/math.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace unravel
{

class mesh;
class material;

/**
 * @struct foliage_type
 * @brief One kind of plant or rock that a Foliage component places many of (a .foliage asset): its mesh with the mesh's
 * levels of detail, its materials, how far and how small it is drawn, its shadow, and how a brush places it.
 *
 * Sizes on screen are shares of the view's height covered by the plant's bounding sphere, as a model's Cull Screen Size
 * and LOD screen sizes are, so a type draws the levels and fades out where a model of its mesh would.
 */
struct foliage_type
{
    using sptr = std::shared_ptr<foliage_type>;

    /// The mesh drawn, with the levels of detail its import made.
    asset_handle<mesh> mesh_asset;
    /// One material per material slot of the mesh; a slot left empty draws the mesh's imported material.
    std::vector<asset_handle<material>> materials;

    /// The screen size each level of detail is drawn down to, level 0 first; empty takes the models' default steps
    /// (1.0, 0.3, then half of the step before each).
    std::vector<float> lod_screen_sizes;
    /// Below this screen size the plant is not drawn and casts no shadow.
    float cull_screen_size = 0.01f;
    /// 0 to 1: the share of a level's screen size over which it dithers into the next level, and of the Cull Screen
    /// Size over which the plant dithers out, so no change pops.
    float fade_width = 0.15f;
    /// Metres: the plant is not drawn past this distance from the camera; 0 for no limit.
    float max_distance = 0.0f;

    /// The plant casts a shadow.
    bool casts_shadows = true;
    /// Metres from the camera within which the plant casts its shadow; 0 as far as it is drawn.
    float shadow_distance = 0.0f;

    /// The smallest and largest uniform scale a brush gives a new plant.
    math::vec2 scale_range{0.8f, 1.2f};
    /// A brush turns each new plant to a random direction about its up axis.
    bool random_yaw = true;
    /// 0 to 1: how far a new plant leans from straight up toward the ground's normal.
    float align_to_normal = 0.0f;
    /// Metres a new plant is set into the ground.
    float sink = 0.0f;
    /// Metres: the least distance a brush keeps between two plants of this type.
    float min_spacing = 2.0f;
    /// Plants a brush places on 100 square metres at full density.
    float density = 4.0f;
    /// Degrees: a brush places no plant on ground steeper than this.
    float max_slope = 45.0f;
};

/// The models' default LOD screen sizes for @p lod_count levels: 1.0, 0.3, then half of the size before.
ENGINE_EXPORT auto get_default_foliage_lod_screen_sizes(uint32_t lod_count) -> std::vector<float>;

/// What a plant of a type draws for one view: a level, and the dither it draws it with (lod_params.x of the G-buffer
/// shaders: above 0 the share of the pixels it keeps, below 0 the share a fading-in level keeps, 0 all of them).
struct foliage_lod_draw
{
    uint8_t lod = 0;
    float param = 0.0f;
};

/// The levels a plant of a type draws in a view: none, one, or two while it dithers from one level into the next.
struct foliage_lod_choice
{
    foliage_lod_draw draws[2]{};
    uint8_t count = 0;
};

/**
 * @brief The screen size thresholds of a type, prepared once per type and view for the per-plant choice.
 */
struct foliage_lod_table
{
    /// The screen size each level is drawn down to (foliage_type::lod_screen_sizes or the default steps), one per level.
    std::vector<float> screen_sizes;
    float cull_screen_size = 0.01f;
    float fade_width = 0.15f;
    uint8_t lod_count = 1;

    /// Fills the table for a mesh of @p lod_count levels.
    ENGINE_EXPORT void prepare(const foliage_type& type, uint32_t lod_count);

    /**
     * @brief The levels a plant covering @p screen_size of the view's height draws: the coarsest level whose size still
     * holds it, dithered into the next one within fade_width of their boundary, and dithered out within fade_width
     * above cull_screen_size. The two levels of a transition get +p and -(1 - p), which cover every pixel once.
     */
    ENGINE_EXPORT auto choose(float screen_size) const -> foliage_lod_choice;

    /// The one level a shadow draws for @p screen_size: the level that covers most of the plant, none once it is mostly
    /// faded out.
    ENGINE_EXPORT auto choose_single(float screen_size) const -> int;
};

/**
 * @brief The screen size (share of the view's height) of a sphere of @p radius whose centre is @p distance_squared
 * from the eye, under a projection whose larger focal scale is @p focal (max of |P[0][0]|, |P[1][1]|): as
 * compute_bounds_screen_radius_squared measures a model, doubled to a diameter.
 */
inline auto get_foliage_screen_size(float radius, float distance_squared, float focal) -> float
{
    constexpr float min_distance_squared = 0.0001f;
    return focal * radius / std::sqrt(std::max(distance_squared, min_distance_squared));
}

} // namespace unravel
