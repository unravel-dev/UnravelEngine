#pragma once

#include "traced_geometry.h"

#include <hpp/span.hpp>
#include <math/math.h>
#include <raytracing/triangle_scene.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

/**
 * @file tree_rows.h
 * @brief How a tree is written into rows, for the trees over a submesh's triangles and the one over the instances.
 */

namespace unravel
{

constexpr size_t words_per_triangle_row = 4;

static_assert(sizeof(math::vec4) == sizeof(triangle_row), "A row of bounds, corners or a matrix is a triangle_row.");

/// Copies @p count words at @p words to the words from row @p first_row of @p rows on.
inline void copy_row_words(hpp::span<triangle_row> rows, size_t first_row, const void* words, size_t count)
{
    if(count > 0)
    {
        std::memcpy(rows.data() + first_row, words, count * sizeof(uint32_t));
    }
}

inline auto get_tree_node_rows(const raytracing::gpu_tree& tree) -> size_t
{
    return tree.node_children.size() / raytracing::gpu_tree::lanes * triangle_rows::node;
}

inline auto get_tree_block_rows(const raytracing::gpu_tree& tree) -> size_t
{
    return tree.block_triangles.size() / raytracing::gpu_tree::lanes * triangle_rows::block;
}

/**
 * @brief A node as its rows hold it: its children's bounds in steps of a grid over them, a byte a side.
 *
 * Side s of child c along an axis lies at corner + step * s, never inside the child's own bounds. A lane without a child
 * has its low sides above its high ones and, should rounding let a far ray into it all the same, the child word of the
 * node's first child, which the ray then only meets twice. A tree without children keeps gpu_tree::empty_child.
 */
struct packed_node
{
    /// The least corner of the children's bounds, and the grid's step along x.
    float corner[3];
    float step_x;
    /// The children's low and high sides along x, then along y, a byte a lane from the lowest one on.
    uint32_t sides_xy[4];
    /// The same along z, then the grid's steps along y and z.
    uint32_t sides_z[2];
    float step_y;
    float step_z;
    uint32_t children[4];
};

/// The row of a node that holds its child words.
constexpr size_t packed_node_children_row = offsetof(packed_node, children) / sizeof(triangle_row);

static_assert(sizeof(packed_node) == sizeof(triangle_row) * triangle_rows::node, "A node is its rows.");

/// Writes the nodes of @p tree from row @p first_row on (packed_node).
ENGINE_EXPORT void write_tree_nodes(hpp::span<triangle_row> rows, size_t first_row, const raytracing::gpu_tree& tree);

/// Writes the blocks of @p tree from row @p first_row on: a block's rows of corners, then its triangles.
ENGINE_EXPORT void write_tree_blocks(hpp::span<triangle_row> rows, size_t first_row, const raytracing::gpu_tree& tree);

} // namespace unravel
