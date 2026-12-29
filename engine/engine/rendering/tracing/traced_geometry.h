#pragma once
#include <engine/engine_export.h>

#include <raytracing/triangle_scene.h>

#include <cstdint>
#include <vector>

/**
 * @file traced_geometry.h
 * @brief How triangles lie in the buffers rays are traced through: the CPU side of what tracing/rt_world_triangles.sh reads
 *        of a submesh.
 */

namespace unravel
{

/// Four 32-bit words, floats as their bits: what the buffers are made of (gpu_resource::make_uint4_buffer).
struct triangle_row
{
    uint32_t words[4];
};

/// Rows each thing takes. Mirrored by RT_NODE_ROWS, RT_BLOCK_ROWS and RT_VERTEX_ROWS in tracing/rt_world_triangles.sh.
namespace triangle_rows
{
/// A node: its children's bounds on a grid, then its child words (packed_node in tree_rows.h).
constexpr uint32_t node = 4;
/// A block: its corners, then its triangles.
constexpr uint32_t block = raytracing::gpu_tree::corner_rows + 1;
/// A vertex: one slot of the vertices' buffer.
constexpr uint32_t vertex = 3;
} // namespace triangle_rows

/// The triangles whose indices, three words each, fill one slot of the vertices' buffer.
constexpr uint32_t triangles_per_slot = triangle_rows::vertex * 4 / 3;
/// uint32 words per vertex.
constexpr uint32_t traced_vertex_words = triangle_rows::vertex * 4;

/// The bytes something takes in each buffer.
struct triangle_bytes
{
    uint64_t trees = 0;
    uint64_t vertices = 0;

    auto get_total() const -> uint64_t
    {
        return trees + vertices;
    }
    /// Whether @p bytes fit into these, buffer by buffer.
    auto holds(const triangle_bytes& bytes) const -> bool
    {
        return bytes.trees <= trees && bytes.vertices <= vertices;
    }
    auto operator+=(const triangle_bytes& other) -> triangle_bytes&;
    auto operator-=(const triangle_bytes& other) -> triangle_bytes&;
};

/**
 * @brief The room a traced_geometry takes in the buffers, and where its parts start in it.
 *
 * The vertices' buffer is counted in slots of three rows: a vertex takes one, and so do the indices of four triangles. The
 * shaders count vertices and triangles from the buffer's start, so nothing in it starts within a slot.
 */
struct traced_extent
{
    /// Rows of the trees' buffer: the nodes from the first one on, then the blocks.
    uint32_t tree_rows = 0;
    uint32_t first_block_row = 0;
    /// Slots of the vertices' buffer: the triangles' indices from the first one on, then the vertices.
    uint32_t vertex_slots = 0;
    uint32_t first_vertex_slot = 0;

    auto get_bytes() const -> triangle_bytes;
};

/// Where a traced_geometry lies in the buffers: the first of its rows and slots.
struct triangle_place
{
    uint32_t tree_row = 0;
    uint32_t vertex_slot = 0;
};

/// Where the data of a submesh starts in the buffers.
struct triangle_submesh
{
    /// Rows of the trees' buffer.
    uint32_t first_node_row = 0;
    uint32_t first_block_row = 0;
    /// Vertices and triangles of the vertices' buffer, as if it held nothing else: what its indices and its trees'
    /// triangles count from.
    uint32_t first_vertex = 0;
    uint32_t first_triangle = 0;
};

/// Where the parts of a traced_geometry of @p extent start that lies at @p place.
ENGINE_EXPORT auto place_triangle_submesh(const traced_extent& extent, const triangle_place& place) -> triangle_submesh;

/**
 * @brief Triangles as rays meet and shade them, whole in themselves: every number in them counts from their own first
 *        node, block, triangle or vertex, so they can lie anywhere in the buffers.
 */
struct traced_geometry
{
    traced_extent extent;
    std::vector<triangle_row> trees;
    std::vector<triangle_row> vertices;
};

/**
 * @brief Lays triangles out in rows.
 * @param vertices traced_vertex_words words per vertex: the position (three floats) and the normal; the tangent, the
 *        bitangent and the first texture coordinate (two floats); the second one, the colour (RGBA8) and a word unused. The
 *        normal, the tangent and the bitangent are octahedral, two 16-bit signed components each.
 * @param indices Three per triangle, into @p vertices.
 * @param tree The tree over the triangles.
 */
ENGINE_EXPORT auto make_traced_geometry(const std::vector<uint32_t>& vertices,
                                        const std::vector<uint32_t>& indices,
                                        const raytracing::gpu_tree& tree) -> traced_geometry;

} // namespace unravel
