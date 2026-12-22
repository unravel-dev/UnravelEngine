#include "world_triangle_rows.h"

#include "tree_rows.h"

namespace unravel
{
namespace
{

/// The bits of an instance record's second word: its sides, whether its material decides, its mask. Mirrored by
/// RT_INSTANCE_* in tracing/rt_world_triangles.sh.
constexpr uint32_t instance_decides_bit = 1u << 2;
constexpr uint32_t instance_mask_shift = 8;
/// The rows of an instance that say where its submesh's data starts, and its record.
constexpr uint32_t instance_submesh_row = 6;
constexpr uint32_t instance_record_row = 7;

auto get_submesh_row(const triangle_submesh& submesh) -> triangle_row
{
    return {submesh.first_node_row, submesh.first_block_row, submesh.first_vertex, submesh.first_triangle};
}

/// Writes the three rows of the 3x4 matrix @p m (column-major) maps points by from row @p first_row on.
void write_matrix(hpp::span<triangle_row> rows, size_t first_row, const math::mat4& m)
{
    for(int row = 0; row < 3; ++row)
    {
        const math::vec4 values = glm::row(m, row);
        copy_row_words(rows, first_row + size_t(row), &values, words_per_triangle_row);
    }
}

} // namespace

auto make_triangle_instance_rows(hpp::span<const triangle_instance> instances) -> std::vector<triangle_row>
{
    std::vector<math::bbox> bounds;
    bounds.reserve(instances.size());
    for(const triangle_instance& instance : instances)
    {
        bounds.push_back(instance.bounds);
    }
    const raytracing::gpu_tree tree = raytracing::build_gpu_box_tree(bounds);

    const size_t first_instance_row = triangle_rows::sections + get_tree_node_rows(tree);
    std::vector<triangle_row> rows(first_instance_row + instances.size() * triangle_rows::instance);
    // The submeshes' rows count from the start of the trees' buffer (rt_triangle_sections says why that is written).
    rows[0] = {uint32_t(first_instance_row), uint32_t(instances.size()), 0u, 0u};
    write_tree_nodes(rows, triangle_rows::sections, tree);
    size_t row = first_instance_row;
    for(const triangle_instance& instance : instances)
    {
        write_matrix(rows, row, instance.world);
        write_matrix(rows, row + 3, math::mat4(glm::inverse(glm::dmat4(instance.world))));
        rows[row + instance_submesh_row] = get_submesh_row(instance.submesh);
        rows[row + instance_record_row] = {instance.material_slot,
                         uint32_t(instance.sides) | (instance.decides ? instance_decides_bit : 0u) |
                             (uint32_t(instance.mask) << instance_mask_shift),
                         uint32_t(instance.blend),
                         0u};
        row += triangle_rows::instance;
    }
    return rows;
}

void set_instance_submesh(std::vector<triangle_row>& rows, uint32_t instance, const triangle_submesh& submesh)
{
    const uint32_t first_instance_row = rows[0].words[0];
    rows[first_instance_row + size_t(instance) * triangle_rows::instance + instance_submesh_row] = get_submesh_row(submesh);
}

} // namespace unravel
