#pragma once
#include <engine/engine_export.h>

#include "traced_mesh.h"

#include <hpp/span.hpp>

#include <cstdint>
#include <limits>
#include <vector>

/**
 * @file triangle_detail.h
 * @brief Which LOD of each submesh rays are traced through.
 */

namespace unravel
{

/// The room there is for the triangles.
struct triangle_budget
{
    /// The most bytes of one buffer.
    uint64_t buffer_bytes = 0;
    /// The most bytes of both.
    uint64_t total_bytes = 0;

    /// Whether @p bytes stay within it.
    auto holds(const triangle_bytes& bytes) const -> bool;
};

/**
 * @brief How large a unit of the space @p world places shows from @p view_position at most, where @p bounds, in that space,
 *        come nearest to it: what turns an error into the one that shows. An angle in radians, for a unit seen from afar.
 */
ENGINE_EXPORT auto get_shown_unit(const math::bbox& bounds, const math::mat4& world, const math::vec3& view_position) -> float;

/// A submesh that asks for room.
struct detail_demand
{
    /// One without LODs, which rays do not meet, is left out.
    const traced_submesh* submesh = nullptr;
    /// The largest over its placements (get_shown_unit).
    float shown_unit = 0.0f;
};

/// choose_triangle_detail: the submesh is left out.
constexpr uint32_t triangle_lod_left_out = std::numeric_limits<uint32_t>::max();

/**
 * @brief The LOD each of @p demands gets within @p budget, or triangle_lod_left_out.
 *
 * Every submesh is in at its coarsest LOD, as far as those fit, the ones that show largest first. The room left goes to the
 * LOD that shows the largest error, again and again, until none shows more than @p wanted_error or no finer LOD fits. With a
 * wanted error of 0 that is the full detail of every submesh, also where a coarser LOD measures no error.
 */
ENGINE_EXPORT auto choose_triangle_detail(hpp::span<const detail_demand> demands,
                                          const triangle_budget& budget,
                                          float wanted_error) -> std::vector<uint32_t>;

/// The error LOD @p lod of the submesh of @p demand shows; infinite for triangle_lod_left_out, and none when rays do not meet
/// the submesh.
ENGINE_EXPORT auto get_shown_error(const detail_demand& demand, uint32_t lod) -> float;

/**
 * @brief Whether the LODs @p next show @p demands so much better than @p last that it is worth reading them: of the submeshes
 *        that would change, the largest error falls to three quarters or less. What neither choice can better does not count.
 */
ENGINE_EXPORT auto shows_better(hpp::span<const detail_demand> demands,
                                hpp::span<const uint32_t> last,
                                hpp::span<const uint32_t> next) -> bool;

/// The room the device has for the triangles of a scene: its largest buffers, and half of the memory it may use.
ENGINE_EXPORT auto get_device_triangle_budget() -> triangle_budget;

} // namespace unravel
