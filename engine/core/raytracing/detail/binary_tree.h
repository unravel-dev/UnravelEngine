#pragma once

#include "lane_box.h"

#include <math/math.h>

#include <cstdint>
#include <vector>

/**
 * @file binary_tree.h
 * @brief The binary tree over a triangle soup that the native backend widens into its own.
 */

namespace raytracing::detail
{

/// A node of the binary tree. Its children come after it, the left one right behind it.
struct binary_node
{
    lane_bounds bounds;
    ///< The right child; zero for a leaf. The left child is the node after this one.
    uint32_t right = 0;
    ///< Its triangles: [first, first + count) of @ref binary_tree::triangles, a leaf's own or all under a node.
    uint32_t first = 0;
    uint32_t count = 0;

    auto is_leaf() const -> bool
    {
        return right == 0;
    }
};

/// The tree and the order it puts the triangles in.
struct binary_tree
{
    ///< Node 0 is the root. Empty for a soup without a triangle that can be hit.
    std::vector<binary_node> nodes;
    ///< Indexed as in the input. A triangle cut by spatial splits comes up once for each of its parts.
    std::vector<uint32_t> triangles;
};

/// The triangles a ray tests at a time. A leaf of the tree holds no more.
constexpr uint32_t k_block_triangles = 4;

/// The blocks that hold @p triangles, which is what testing them costs.
constexpr auto get_block_count(uint32_t triangles) -> uint32_t
{
    return (triangles + k_block_triangles - 1u) / k_block_triangles;
}

/// No node of the tree lies more than this many levels below the root.
constexpr uint32_t k_max_tree_depth = 80;

/**
 * @brief Builds the tree over the triangles @p indices make of @p positions, by the surface area heuristic with spatial
 *        splits.
 *
 * Each node takes the cheaper of the best binned object split and, where that split's two boxes overlap, the best
 * spatial split: a plane that cuts the triangles across it into a reference on each side, each with the box of its
 * part. The extra references come out of a budget; what a node leaves of its share goes to its children in halves.
 * Triangles with a corner that is not finite are left out. Every leaf holds at most @ref k_block_triangles.
 */
auto build_binary_tree(const std::vector<math::vec3>& positions, const std::vector<uint32_t>& indices) -> binary_tree;

} // namespace raytracing::detail
