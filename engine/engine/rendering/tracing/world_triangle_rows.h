#pragma once
#include <engine/engine_export.h>

#include "traced_geometry.h"

#include <engine/rendering/material_graph/material_graph.h>
#include <hpp/span.hpp>
#include <math/math.h>

#include <cstdint>
#include <vector>

/**
 * @file world_triangle_rows.h
 * @brief How the scene's instances lie in the buffer that places its submeshes' triangles (traced_geometry.h): the CPU side
 *        of tracing/rt_world_triangles.sh.
 */

namespace unravel
{

/// Rows each thing takes. Mirrored by RT_INSTANCE_ROWS and RT_TOP_NODES_ROW in tracing/rt_world_triangles.sh.
namespace triangle_rows
{
/// An instance: its object to world and its world to object matrix, three rows each, where its submesh's data starts, and
/// its record.
constexpr uint32_t instance = 8;
/// Where the instances start, how many there are and the row of the trees' buffer the submeshes' rows count from, at the
/// start of their buffer.
constexpr uint32_t sections = 1;
} // namespace triangle_rows

/// The sides of its triangles rays meet an instance from. Mirrored by RT_SIDES_* in tracing/rt_world_triangles.sh.
enum class triangle_sides : uint32_t
{
    /// Two-sided materials.
    both = 0,
    /// The side the triangle's corners wind clockwise around, in the mesh's own space: its front faces.
    front = 1,
    /// The other side, for materials that cull front faces.
    back = 2,
};

/// The category an instance belongs to, which a ray may leave out. Mirrored by RT_MASK_* in tracing/rt_world.sh.
enum class triangle_mask : uint32_t
{
    shadow_caster = 1u << 0,
    /// Its material casts no shadow: a Dithered surface, a surface of the translucency pass that casts none.
    shadowless = 1u << 1,
};

/// A placement of a submesh, as the top tree holds it.
struct triangle_instance
{
    triangle_submesh submesh;
    uint32_t material_slot = 0;
    triangle_sides sides = triangle_sides::both;
    /// Its material decides at each hit whether it stops a ray that asks for any hit.
    bool decides = false;
    triangle_mask mask = triangle_mask::shadow_caster;
    /// How its surface blends over what is behind it. Mirrored by RT_BLEND_* in tracing/rt_world_triangles.sh.
    material_blend_mode blend = material_blend_mode::opaque;
    math::mat4 world{1.0f};
    /// Its bounds in the world.
    math::bbox bounds;
};

/// The instances' buffer: its sections, a tree over @p instances and the instances.
ENGINE_EXPORT auto make_triangle_instance_rows(hpp::span<const triangle_instance> instances) -> std::vector<triangle_row>;

/// Has instance @p instance of @p rows (make_triangle_instance_rows) stand for @p submesh, another LOD of what it stood for.
ENGINE_EXPORT void set_instance_submesh(std::vector<triangle_row>& rows, uint32_t instance, const triangle_submesh& submesh);

} // namespace unravel
