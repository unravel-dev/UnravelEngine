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

/// Writes entries of @p entry_rows rows each from row @p first_row on: an entry is its rows of vec4 out of @p vectors, then
/// its row of words out of @p words.
inline void write_tree_entries(hpp::span<triangle_row> rows,
                               size_t first_row,
                               size_t entry_rows,
                               const std::vector<math::vec4>& vectors,
                               const std::vector<uint32_t>& words)
{
    const size_t vector_rows = entry_rows - 1;
    for(size_t entry = 0; entry < words.size() / words_per_triangle_row; ++entry)
    {
        const size_t row = first_row + entry * entry_rows;
        copy_row_words(rows, row, vectors.data() + entry * vector_rows, vector_rows * words_per_triangle_row);
        copy_row_words(rows, row + vector_rows, words.data() + entry * words_per_triangle_row, words_per_triangle_row);
    }
}

/// Writes the nodes of @p tree from row @p first_row on.
inline void write_tree_nodes(hpp::span<triangle_row> rows, size_t first_row, const raytracing::gpu_tree& tree)
{
    write_tree_entries(rows, first_row, triangle_rows::node, tree.node_bounds, tree.node_children);
}

/// Writes the blocks of @p tree from row @p first_row on.
inline void write_tree_blocks(hpp::span<triangle_row> rows, size_t first_row, const raytracing::gpu_tree& tree)
{
    write_tree_entries(rows, first_row, triangle_rows::block, tree.block_corners, tree.block_triangles);
}

} // namespace unravel
