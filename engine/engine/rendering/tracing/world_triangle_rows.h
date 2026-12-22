#pragma once
#include <engine/engine_export.h>

#include "traced_mesh.h"
#include "triangle_lod_choice.h"

#include <engine/rendering/material_graph/material_graph.h>
#include <hpp/span.hpp>
#include <math/math.h>

#include <cstddef>
#include <cstdint>
#include <vector>

/**
 * @file world_triangle_rows.h
 * @brief How the scene's triangles lie in the buffers rays are traced through: the CPU side of
 *        tracing/rt_world_triangles.sh.
 */

namespace unravel
{

/// Four 32-bit words, floats as their bits: what the buffers are made of (gpu_resource::make_uint4_buffer).
struct triangle_row
{
    uint32_t words[4];
};

/// Rows each thing takes. Mirrored by RT_NODE_ROWS, RT_BLOCK_ROWS, RT_INSTANCE_ROWS, RT_VERTEX_ROWS and RT_TOP_NODES_ROW
/// in tracing/rt_world_triangles.sh.
namespace triangle_rows
{
/// A node: its children's bounds, then its child words.
constexpr uint32_t node = raytracing::gpu_tree::bounds_rows + 1;
/// A block: its corners, then its triangles.
constexpr uint32_t block = raytracing::gpu_tree::corner_rows + 1;
/// An instance: its object to world and its world to object matrix, three rows each, where its submesh's data starts, and
/// its record.
constexpr uint32_t instance = 8;
constexpr uint32_t vertex = traced_vertex_words / 4;
/// Where the sections lie, at the start of the instances' buffer.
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

/// Where the data of a submesh starts, in nodes, blocks, vertices and triangles of the buffers.
struct triangle_submesh
{
    uint32_t first_node = 0;
    uint32_t first_block = 0;
    uint32_t first_vertex = 0;
    uint32_t first_triangle = 0;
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

/// Where the meshes go in the trees' and the vertices' buffers, in rows.
struct triangle_layout
{
    /// The trees' buffer: the nodes start it, then the blocks.
    size_t blocks = 0;
    size_t tree_rows = 0;
    /// The vertices' buffer: the triangles' indices start it, then the vertices.
    size_t vertices = 0;
    size_t vertex_rows = 0;
    /// Per mesh, per submesh.
    std::vector<std::vector<triangle_submesh>> submeshes;
};

/// Where @p meshes go.
ENGINE_EXPORT auto place_triangles(hpp::span<const traced_mesh* const> meshes) -> triangle_layout;

/// Writes the trees of @p meshes, which @p layout was made for, into the layout.tree_rows rows at @p rows.
ENGINE_EXPORT void write_triangle_trees(const triangle_layout& layout,
                                        hpp::span<const traced_mesh* const> meshes,
                                        hpp::span<triangle_row> rows);

/// Writes the triangles and vertices of @p meshes, which @p layout was made for, into the layout.vertex_rows rows at
/// @p rows.
ENGINE_EXPORT void write_triangle_vertices(const triangle_layout& layout,
                                           hpp::span<const traced_mesh* const> meshes,
                                           hpp::span<triangle_row> rows);

/// The instances' buffer: where the sections of @p layout lie, a tree over @p instances and the instances.
ENGINE_EXPORT auto make_triangle_instance_rows(const triangle_layout& layout, hpp::span<const triangle_instance> instances)
    -> std::vector<triangle_row>;

/// The bytes @p built takes in the buffers.
ENGINE_EXPORT auto get_triangle_bytes(const traced_mesh& built) -> triangle_bytes;

} // namespace unravel
