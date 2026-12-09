#pragma once

#include <engine/engine_export.h>

#include <hpp/span.hpp>

#include <cstdint>

namespace unravel
{
namespace shadow
{

/// The most cascades a directional light renders.
constexpr std::uint32_t max_cascade_count = 4;

/// Share of a cascade map's width at each edge that receivers leave to the next cascade: the lighting shaders take a
/// receiver from a cascade only while its map coordinates lie inside [band, 1 - band] (fs_pbr_lighting.sh).
constexpr float cascade_edge_band = 0.01f;

/// A stabilized cascade's depth centre snaps to this share of the Shadow Distance (1/16 of its 2 * far deep range).
constexpr float cascade_depth_snap_fraction = 1.0f / 8.0f;

/// Texels a stabilized cascade moves by: every second texel of absolute light space. The GPU shades pixels in 2x2 quads
/// whose differences pick the casters' texture mips, so a cascade that moved by an odd count of texels would pair other
/// texels of the world and clip its casters' edges a little differently.
constexpr std::uint32_t cascade_snap_texels = 2;

/// Sections of the view, from the Near Plane to the Shadow Distance in equal ratios of depth, that the receivers' area
/// is sorted into: a cascade before the last holds a share of each section's area, from the nearest section on.
constexpr std::uint32_t cascade_receiver_sections = 64;

/// A box around something the camera sees, which receives the cascades' shadows: a model, a terrain patch, a cell of
/// plants, lines and trails, instanced meshes. From the cascades' origin, in world axes.
struct cascade_receiver
{
    float min[3] = {0.0f, 0.0f, 0.0f};
    float max[3] = {0.0f, 0.0f, 0.0f};
};

/**
 * @brief View depth where cascade @p index of @p count ends under a practical split of [near_depth, far_depth]: a
 * blend of the logarithmic (@p distribution 1) and the uniform (0) split; the last ends at far_depth. What a light
 * saved with a split distribution turns into split ends.
 */
ENGINE_EXPORT auto get_practical_split_depth(float near_depth,
                                             float far_depth,
                                             float distribution,
                                             std::uint32_t index,
                                             std::uint32_t count) -> float;

/**
 * @brief Share of the Shadow Distance @p far_depth where the lighting starts to fade the last cascade out, for a fade
 * over the last @p border metres (Last Border): u_params2.w in fs_pbr_lighting.sh. Below 1, so the fade has a width.
 */
ENGINE_EXPORT auto get_cascade_fade_start(float far_depth, float border) -> float;

/**
 * @brief What places a directional light's cascades: the light's settings, the camera's lens and where the camera
 * sits and faces in light space.
 */
struct cascade_placement_input
{
    /// The light's Near Plane: the view depth the first cascade starts at.
    float near_plane = 0.2f;
    /// The Shadow Distance: the view depth the last cascade ends at.
    float far_plane = 200.0f;
    /// View depths where cascades 0, 1 and 2 end (Split 1 to 3), in metres: each cascade before the last is sized for
    /// its slice of the view. Taken in order, from the Near Plane to the Shadow Distance; a light with fewer cascades
    /// reads the first of them.
    float split_ends[max_cascade_count - 1] = {10.9f, 25.1f, 58.5f};
    /// Share of the Shadow Distance where the last cascade starts to fade out (get_cascade_fade_start): the last crop
    /// centres its depth range on the view before it.
    float fade_start = 0.9f;
    /// Number of cascades, 1 to max_cascade_count.
    std::uint32_t cascade_count = max_cascade_count;
    /// The camera's vertical field of view, in degrees.
    float fov_y_degrees = 60.0f;
    /// The camera's width over its height.
    float aspect = 16.0f / 9.0f;
    /// Edge of each cascade's map, in texels.
    std::uint32_t map_size = 1024;
    /// Whether sizes are rounded to steady values and crops snap to steps of cascade_snap_texels whole texels of
    /// absolute light space (Stabilize).
    bool stabilize = true;
    /// Camera space to light space, bx layout (a point p maps to p * M, the translation in elements 12 to 14): the
    /// camera's inverse view, taken from the cascades' origin, then the light's view, a rotation.
    float camera_to_light[16] = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                                 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    /// Camera space to the cascades' origin space, bx layout: the camera's inverse view, taken from the origin, a
    /// rotation and a move. The receivers are cut to the view in it.
    float camera_to_origin[16] = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                                  0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    /// What the camera sees: the cascades before the last are placed over the parts of these boxes inside a strip down
    /// the middle of the view, nearest first. With none they are placed over the view from the Near Plane.
    hpp::span<const cascade_receiver> receivers;
    /// The cascades' origin in light space: the snapping grids are fixed in absolute light space.
    double origin_light[3] = {0.0, 0.0, 0.0};
};

/// One placed cascade: its crop of light space and the section of the view it is placed over.
struct cascade_crop
{
    /// Half the crop's width in light space, in metres. It depends only on the settings and the lens.
    float half_size = 0.0f;
    /// The crop's scale and offset: light space x (or y), from the origin, times scale plus offset gives the map's
    /// -1..1 range.
    float scale = 0.0f;
    float offset[2] = {0.0f, 0.0f};
    /// Light-space depth, from the origin, that the crop's depth range of +-Shadow Distance is centred on.
    float depth_center = 0.0f;
    /// One texel of the map, in metres.
    float texel_world = 0.0f;
    /// View depth where this cascade's slice ends (its split, the Shadow Distance for the last). The shaders scale the
    /// filter by it and fade the last cascade out toward it (u_csmFarDistances).
    float split_far = 0.0f;
    /// View depths of the section of the view the crop is placed over: the whole view for the last cascade.
    float section_near = 0.0f;
    float section_far = 0.0f;
    /// View depth up to which this cascade and the ones before it would hold the view whichever way the camera faces,
    /// were they placed over the view from the Near Plane.
    float guaranteed_reach = 0.0f;
    /// Whether the crop is placed over receivers: then its section runs from the nearest of them to the depth it holds
    /// them to.
    bool holds_receivers = false;
};

/// A directional light's placed cascades.
struct cascade_placement
{
    std::uint32_t count = 0;
    cascade_crop crops[max_cascade_count];
};

/**
 * @brief Sizes and places a directional light's cascades over the camera's view.
 *
 * Every size depends only on the settings and the lens, never on where the camera is or faces, and a stabilized
 * crop moves only in steps of cascade_snap_texels whole texels of absolute light space: shadow edges hold still while
 * the camera moves or turns.
 * Cascade i before the last is sized to hold its slice of the view (from the split before it to its own) whichever
 * way the camera faces. The last cascade is sized to hold the whole view up to the Shadow Distance whichever way the
 * camera faces, and placed over it, so every point of the view lies in the usable part of some crop. The usable part
 * leaves the shaders' edge band (cascade_edge_band), half the step a snap moves the crop by and a texel and a half for
 * the filter.
 *
 * The cascades before the last are placed over what the camera sees: the receivers' faces are cut to a strip down the
 * middle of the view, half as wide as the cascade's usable part at the middle of the view and wider toward its
 * bottom, and their area sorted by depth into cascade_receiver_sections sections. Receivers as near as each other on
 * the left and on the right of the view then never pull a cascade from one to the other, and the nearest ground, at
 * the bottom of the view, stays in. A strip holding little area (a camera so high that the strip meets no receiver
 * before the Shadow Distance) takes in the whole view for the share it lacks. Each cascade holds that area from the
 * nearest section on: of each section the share that keeps the spread of what it holds across the map inside the
 * usable part, the share falling evenly as the spread comes to fill it, and never less than a quarter of the usable
 * part's area, nearest first. It centres on the middle of what it holds. Each larger cascade holds the same nearest
 * area and reaches farther; once a cascade holds all of it, it centres on all of it. Every share follows the
 * surfaces' areas evenly, so a crop glides as the surfaces do when the camera moves or turns, and never jumps. When
 * the view holds no receivers, the cascades cover the view section by section from the Near Plane, each to the
 * farthest depth whose section still fits its usable part.
 */
ENGINE_EXPORT auto place_cascades(const cascade_placement_input& input) -> cascade_placement;

/// Pixels the shadow casters' dither pattern repeats over (ign16x16 in shaderlib.sh).
constexpr std::uint32_t cascade_dither_period = 16;

/// The pixel of a cascade's map, in x and y, that its casters' dither counts from (gfx::set_view_dither_origin).
struct cascade_dither_origin
{
    float x = 0.0f;
    float y = 0.0f;
};

/**
 * @brief The map pixel, modulo cascade_dither_period, where @p crop puts texel 0 of absolute light space's texel grid
 * (@p origin_light: the cascades' origin in light space; @p map_size: the map's edge in texels). A caster's dither
 * counted from it lands on the same texels of the world wherever a stabilized crop moves over that grid, so the edges
 * the dither cuts hold still with the rest of the shadow. Map rows run from the top, against light-space y.
 */
ENGINE_EXPORT auto get_cascade_dither_origin(const cascade_crop& crop,
                                             const double origin_light[3],
                                             std::uint32_t map_size) -> cascade_dither_origin;

} // namespace shadow
} // namespace unravel
