#pragma once
#include <engine/engine_export.h>

#include <math/math.h>

#include <array>
#include <cstdint>
#include <vector>

namespace unravel
{

/**
 * @brief How an impostor's frames map directions: the frames of a grid laid over an octahedron unfolded into a square,
 * each frame the mesh seen from the direction at its grid point. foliage_impostor.sh mirrors these functions.
 *
 * Directions point from the mesh's centre toward the eye, in mesh space (y up). Grid coordinates run from 0 to
 * frames - 1 along each side, a frame at each whole point, so a direction between frames blends the three frames of
 * the grid triangle that holds it.
 */
struct foliage_impostor_layout
{
    /// Frames along each side of the atlas.
    uint32_t frames = 8;
    /// Only directions of the upper half (y >= 0): the square holds the upper hemisphere alone, so the frames are
    /// finer for plants that are seen from above and the side.
    bool upper_half = true;
};

/// The three frames a direction blends, and their weights (which sum to 1).
struct foliage_impostor_blend
{
    std::array<math::ivec2, 3> frames{};
    math::vec3 weights{1.0f, 0.0f, 0.0f};
};

/// A frame's orthographic camera axes in mesh space: right and up across its image, forward from the eye to the mesh.
struct foliage_impostor_basis
{
    math::vec3 right{1.0f, 0.0f, 0.0f};
    math::vec3 up{0.0f, 1.0f, 0.0f};
    math::vec3 forward{0.0f, 0.0f, -1.0f};
};

/// The point in [0, 1]^2 of unit direction @p direction on the unfolded octahedron of @p upper_half.
ENGINE_EXPORT auto encode_foliage_impostor_direction(const math::vec3& direction, bool upper_half) -> math::vec2;

/// The unit direction at point @p point in [0, 1]^2 of the unfolded octahedron of @p upper_half.
ENGINE_EXPORT auto decode_foliage_impostor_direction(const math::vec2& point, bool upper_half) -> math::vec3;

/// The direction frame @p frame of @p layout sees the mesh from.
ENGINE_EXPORT auto get_foliage_impostor_frame_direction(const foliage_impostor_layout& layout, const math::ivec2& frame) -> math::vec3;

/// The frames, and their weights, of @p layout that a view from unit @p direction blends.
ENGINE_EXPORT auto get_foliage_impostor_blend(const foliage_impostor_layout& layout, const math::vec3& direction) -> foliage_impostor_blend;

/// The camera axes of a frame seen from unit @p direction: up follows the mesh's y unless the view is nearly along it,
/// then its z.
ENGINE_EXPORT auto get_foliage_impostor_basis(const math::vec3& direction) -> foliage_impostor_basis;

/// Texels, each way, round a covered texel of an impostor's atlas whose normals widen its roughness: the patch an
/// impostor's pixel covers soon after it takes over from the mesh.
constexpr uint32_t FOLIAGE_IMPOSTOR_SPREAD_REACH = 2;

/**
 * @brief Widens the roughness of each covered texel of a baked impostor by how far the normals round it disagree.
 *
 * An impostor is drawn small, so each of its pixels averages many needles or leaves into one normal; lit with that
 * normal and the leaves' own roughness, a crown shows one smooth sheen that the mesh, its leaves facing every way,
 * never has. The normals of the covered texels within @p reach in the texel's own frame are averaged; the shorter
 * their mean, the wider the spread they stand for (as a von Mises-Fisher lobe), and that spread is added to the
 * squared roughness the lighting's distribution reads. Roughness never falls, and a texel among normals that agree
 * keeps its own.
 *
 * @p normal is @p size x @p size RGBA8 of @p frames x @p frames frames: the normal's octahedron (as the G-buffer
 * encodes it) in red and green, roughness in blue. A texel is covered where @p color's alpha is not 0; the others are
 * left as they are.
 */
ENGINE_EXPORT void widen_foliage_impostor_roughness(const std::vector<uint8_t>& color,
                                                    std::vector<uint8_t>& normal,
                                                    uint32_t size,
                                                    uint32_t frames,
                                                    uint32_t reach);

/**
 * @brief A plant's colour seen from afar (foliage_type::impostor_far_colour): the mean of the linear base colour of the
 * covered texels of its impostor's @p color atlas (RGBA8, sRGB colour, coverage in alpha), each weighed by its
 * coverage; its alpha is 1, or the whole is 0 when no texel is covered.
 */
ENGINE_EXPORT auto get_foliage_impostor_far_colour(const std::vector<uint8_t>& color) -> math::vec4;

} // namespace unravel
