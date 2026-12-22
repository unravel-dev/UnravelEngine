#include "traced_geometry.h"

#include "tree_rows.h"

namespace unravel
{

auto triangle_bytes::operator+=(const triangle_bytes& other) -> triangle_bytes&
{
    trees += other.trees;
    vertices += other.vertices;
    return *this;
}

auto triangle_bytes::operator-=(const triangle_bytes& other) -> triangle_bytes&
{
    trees -= other.trees;
    vertices -= other.vertices;
    return *this;
}

auto traced_extent::get_bytes() const -> triangle_bytes
{
    return {uint64_t(tree_rows) * sizeof(triangle_row), uint64_t(vertex_slots) * triangle_rows::vertex * sizeof(triangle_row)};
}

auto place_triangle_submesh(const traced_extent& extent, const triangle_place& place) -> triangle_submesh
{
    triangle_submesh placed;
    placed.first_node_row = place.tree_row;
    placed.first_block_row = place.tree_row + extent.first_block_row;
    placed.first_vertex = place.vertex_slot + extent.first_vertex_slot;
    placed.first_triangle = place.vertex_slot * triangles_per_slot;
    return placed;
}

auto make_traced_geometry(const std::vector<uint32_t>& vertices,
                          const std::vector<uint32_t>& indices,
                          const raytracing::gpu_tree& tree) -> traced_geometry
{
    traced_geometry made;
    traced_extent& extent = made.extent;
    extent.first_block_row = uint32_t(get_tree_node_rows(tree));
    extent.tree_rows = extent.first_block_row + uint32_t(get_tree_block_rows(tree));
    made.trees.resize(extent.tree_rows);
    write_tree_nodes(made.trees, 0, tree);
    write_tree_blocks(made.trees, extent.first_block_row, tree);

    const auto triangle_count = uint32_t(indices.size() / 3);
    extent.first_vertex_slot = (triangle_count + triangles_per_slot - 1) / triangles_per_slot;
    extent.vertex_slots = extent.first_vertex_slot + uint32_t(vertices.size() / traced_vertex_words);
    // The rows start as zeros: the indices may end before the vertices start.
    made.vertices.resize(size_t(extent.vertex_slots) * triangle_rows::vertex);
    copy_row_words(made.vertices, 0, indices.data(), indices.size());
    copy_row_words(made.vertices, size_t(extent.first_vertex_slot) * triangle_rows::vertex, vertices.data(), vertices.size());
    return made;
}

} // namespace unravel
