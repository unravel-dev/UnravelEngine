#pragma once
#include <engine/engine_export.h>

#include <math/math.h>

#include <array>
#include <cstdint>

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

} // namespace unravel
