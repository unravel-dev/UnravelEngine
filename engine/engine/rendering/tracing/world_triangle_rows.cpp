#include "world_triangle_rows.h"

#include <cstring>

namespace unravel
{
namespace
{

/// The bits of an instance record's second word: its sides, whether its material decides, its mask. Mirrored by
/// RT_INSTANCE_* in tracing/rt_world_triangles.sh.
constexpr uint32_t instance_decides_bit = 1u << 2;
constexpr uint32_t instance_mask_shift = 8;
constexpr size_t words_per_row = 4;

static_assert(sizeof(math::vec4) == sizeof(triangle_row), "A row of bounds, corners or a matrix is a triangle_row.");

/// Copies @p count words at @p words to the words from word @p first_word of @p rows on.
void copy_words(hpp::span<triangle_row> rows, size_t first_word, const void* words, size_t count)
{
    if(count > 0)
    {
        std::memcpy(reinterpret_cast<uint32_t*>(rows.data()) + first_word, words, count * sizeof(uint32_t));
    }
}

/// Copies @p count words at @p words to the words from row @p first_row of @p rows on.
void copy_row_words(hpp::span<triangle_row> rows, size_t first_row, const void* words, size_t count)
{
    copy_words(rows, first_row * words_per_row, words, count);
}

/// Writes @p count entries of @p entry_rows rows each from row @p first_row on: an entry is its rows of vec4 out of
/// @p vectors, then its row of words out of @p words.
void write_tree_entries(hpp::span<triangle_row> rows,
                        size_t first_row,
                        size_t count,
                        size_t entry_rows,
                        const std::vector<math::vec4>& vectors,
                        const std::vector<uint32_t>& words)
{
    const size_t vector_rows = entry_rows - 1;
    for(size_t entry = 0; entry < count; ++entry)
    {
        const size_t row = first_row + entry * entry_rows;
        copy_row_words(rows, row, vectors.data() + entry * vector_rows, vector_rows * words_per_row);
        copy_row_words(rows, row + vector_rows, words.data() + entry * words_per_row, words_per_row);
    }
}

auto get_node_count(const raytracing::gpu_tree& tree) -> size_t
{
    return tree.node_children.size() / raytracing::gpu_tree::lanes;
}

auto get_block_count(const raytracing::gpu_tree& tree) -> size_t
{
    return tree.block_triangles.size() / raytracing::gpu_tree::lanes;
}

/// Writes the nodes of @p tree from row @p first_row on.
void write_nodes(hpp::span<triangle_row> rows, size_t first_row, const raytracing::gpu_tree& tree)
{
    write_tree_entries(rows, first_row, get_node_count(tree), triangle_rows::node, tree.node_bounds, tree.node_children);
}

/// Writes the three rows of the 3x4 matrix @p m (column-major) maps points by from row @p first_row on.
void write_matrix(hpp::span<triangle_row> rows, size_t first_row, const math::mat4& m)
{
    for(int row = 0; row < 3; ++row)
    {
        const math::vec4 values = glm::row(m, row);
        copy_row_words(rows, first_row + size_t(row), &values, words_per_row);
    }
}

} // namespace

auto place_triangles(hpp::span<const traced_mesh* const> meshes) -> triangle_layout
{
    triangle_layout layout;
    size_t nodes = 0;
    size_t blocks = 0;
    size_t indices = 0;
    size_t vertices = 0;
    for(const traced_mesh* mesh : meshes)
    {
        auto& submeshes = layout.submeshes.emplace_back();
        for(const traced_submesh& submesh : mesh->submeshes)
        {
            submeshes.push_back({uint32_t(nodes),
                                 uint32_t(blocks),
                                 uint32_t(vertices),
                                 uint32_t(indices / 3) + submesh.first_triangle});
            nodes += get_node_count(submesh.tree);
            blocks += get_block_count(submesh.tree);
        }
        indices += mesh->indices.size();
        vertices += mesh->vertices.size() / traced_vertex_words;
    }
    layout.blocks = nodes * triangle_rows::node;
    layout.tree_rows = layout.blocks + blocks * triangle_rows::block;
    layout.vertices = (indices + words_per_row - 1) / words_per_row;
    layout.vertex_rows = layout.vertices + vertices * triangle_rows::vertex;
    return layout;
}

void write_triangle_trees(const triangle_layout& layout,
                          hpp::span<const traced_mesh* const> meshes,
                          hpp::span<triangle_row> rows)
{
    for(size_t mesh = 0; mesh < meshes.size(); ++mesh)
    {
        for(size_t index = 0; index < meshes[mesh]->submeshes.size(); ++index)
        {
            const raytracing::gpu_tree& tree = meshes[mesh]->submeshes[index].tree;
            const triangle_submesh& start = layout.submeshes[mesh][index];
            write_nodes(rows, size_t(start.first_node) * triangle_rows::node, tree);
            write_tree_entries(rows,
                               layout.blocks + size_t(start.first_block) * triangle_rows::block,
                               get_block_count(tree),
                               triangle_rows::block,
                               tree.block_corners,
                               tree.block_triangles);
        }
    }
}

void write_triangle_vertices(const triangle_layout& layout,
                             hpp::span<const traced_mesh* const> meshes,
                             hpp::span<triangle_row> rows)
{
    if(layout.vertices > 0)
    {
        // The indices may end within their last row.
        rows[layout.vertices - 1] = {};
    }
    size_t index_word = 0;
    size_t vertex_row = layout.vertices;
    for(const traced_mesh* mesh : meshes)
    {
        // The meshes' indices follow each other word by word, so a mesh may start within a row.
        copy_words(rows, index_word, mesh->indices.data(), mesh->indices.size());
        copy_row_words(rows, vertex_row, mesh->vertices.data(), mesh->vertices.size());
        index_word += mesh->indices.size();
        vertex_row += mesh->vertices.size() / words_per_row;
    }
}

auto make_triangle_instance_rows(const triangle_layout& layout, hpp::span<const triangle_instance> instances)
    -> std::vector<triangle_row>
{
    std::vector<math::bbox> bounds;
    bounds.reserve(instances.size());
    for(const triangle_instance& instance : instances)
    {
        bounds.push_back(instance.bounds);
    }
    const raytracing::gpu_tree tree = raytracing::build_gpu_box_tree(bounds);

    const size_t first_instance_row = triangle_rows::sections + get_node_count(tree) * triangle_rows::node;
    std::vector<triangle_row> rows(first_instance_row + instances.size() * triangle_rows::instance);
    rows[0] = {uint32_t(first_instance_row), uint32_t(instances.size()), uint32_t(layout.blocks), uint32_t(layout.vertices)};
    write_nodes(rows, triangle_rows::sections, tree);
    size_t row = first_instance_row;
    for(const triangle_instance& instance : instances)
    {
        write_matrix(rows, row, instance.world);
        write_matrix(rows, row + 3, math::mat4(glm::inverse(glm::dmat4(instance.world))));
        const triangle_submesh& submesh = instance.submesh;
        rows[row + 6] = {submesh.first_node, submesh.first_block, submesh.first_vertex, submesh.first_triangle};
        rows[row + 7] = {instance.material_slot,
                         uint32_t(instance.sides) | (instance.decides ? instance_decides_bit : 0u) |
                             (uint32_t(instance.mask) << instance_mask_shift),
                         uint32_t(instance.blend),
                         0u};
        row += triangle_rows::instance;
    }
    return rows;
}

auto get_triangle_bytes(const traced_mesh& built) -> triangle_bytes
{
    const traced_mesh* const alone[] = {&built};
    const triangle_layout layout = place_triangles(alone);
    return {layout.tree_rows * sizeof(triangle_row), layout.vertex_rows * sizeof(triangle_row)};
}

} // namespace unravel
