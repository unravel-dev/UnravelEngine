#pragma once

#include <raytracing/backend.h>

#include <math/math.h>

#include <hpp/span.hpp>

#include <array>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

namespace raytracing
{

namespace detail
{
class scene_backend;
} // namespace detail

/// A ray for the batched @ref triangle_scene::intersect.
struct ray
{
    math::vec3 origin{};
    ///< t is measured in units of its length.
    math::vec3 direction{};
    float t_near = 0.0f;
    float t_far = std::numeric_limits<float>::max();
};

/// The closest hit of a ray against a @ref triangle_scene.
struct ray_hit
{
    ///< Distance along the ray, in units of the direction's length.
    float t = std::numeric_limits<float>::max();
    ///< The triangle hit, indexed as in the indices the scene was built from.
    uint32_t triangle = std::numeric_limits<uint32_t>::max();
    bool is_hit = false;
};

/**
 * @brief A built scene's tree in the layout a GPU traversal reads: four-wide nodes over blocks of four triangles, as the
 *        native backend traverses them (@ref triangle_scene::export_gpu_tree).
 *
 * Node 0 is the root. A child word is a node's index, or a leaf: its first block with its block count shifted up by
 * @ref leaf_blocks_shift. Lanes a node does not use come after those it does. They hold @ref empty_child and bounds
 * that contain nothing (the minimum above the maximum), so a traversal can test all four lanes alike.
 */
struct gpu_tree
{
    /// Where a leaf child keeps its block count: (blocks << leaf_blocks_shift) | first block.
    static constexpr uint32_t leaf_blocks_shift = 29;
    /// The child word of a lane a node does not use.
    static constexpr uint32_t empty_child = std::numeric_limits<uint32_t>::max();
    /// Children of a node, triangles of a block.
    static constexpr uint32_t lanes = 4;
    /// Rows of node_bounds per node.
    static constexpr uint32_t bounds_rows = 6;
    /// Rows of block_corners per block.
    static constexpr uint32_t corner_rows = 9;

    /// The child word of a leaf of @p blocks blocks from @p first_block.
    static constexpr auto make_leaf(uint32_t first_block, uint32_t blocks) -> uint32_t
    {
        return (blocks << leaf_blocks_shift) | first_block;
    }

    /// A child word's block count: zero for a node.
    static constexpr auto get_leaf_blocks(uint32_t child) -> uint32_t
    {
        return child >> leaf_blocks_shift;
    }

    /// A child word's node index, or a leaf's first block.
    static constexpr auto get_child_index(uint32_t child) -> uint32_t
    {
        return child & ((1u << leaf_blocks_shift) - 1u);
    }

    /// Writes @p bounds into lane @p lane of a node's bound rows @p rows; an empty box makes a lane that holds nothing.
    static void set_lane_bounds(std::array<math::vec4, bounds_rows>& rows, uint32_t lane, const math::bbox& bounds)
    {
        for(uint32_t axis = 0; axis < 3; ++axis)
        {
            rows[2 * axis + 0][lane] = bounds.min[axis];
            rows[2 * axis + 1][lane] = bounds.max[axis];
        }
    }

    /// The bounds of all it holds: of the root's children.
    auto get_bounds() const -> math::bbox
    {
        return node_children.empty() ? math::bbox{} : get_node_bounds(0);
    }

    /// The bounds of the children of node @p node.
    auto get_node_bounds(size_t node) const -> math::bbox
    {
        math::bbox bounds;
        const uint32_t* children = node_children.data() + node * lanes;
        const math::vec4* rows = node_bounds.data() + node * bounds_rows;
        for(uint32_t lane = 0; lane < lanes; ++lane)
        {
            if(children[lane] != empty_child)
            {
                bounds.add_point({rows[0][lane], rows[2][lane], rows[4][lane]});
                bounds.add_point({rows[1][lane], rows[3][lane], rows[5][lane]});
            }
        }
        return bounds;
    }

    /// Per node, one lane per child: the minimum x, the maximum x, the minimum y, ... the maximum z.
    std::vector<math::vec4> node_bounds;
    /// Per node, its four child words.
    std::vector<uint32_t> node_children;
    /// Per block, one lane per triangle: a.x, a.y, a.z, b.x, ... c.z of its corners.
    std::vector<math::vec4> block_corners;
    /// Per block, the triangle of each lane, indexed as in the input; lanes past a leaf's last triangle repeat it.
    std::vector<uint32_t> block_triangles;
};

/**
 * @brief A @ref gpu_tree over @p boxes, such as a top-level tree over instances: four-wide nodes split by the surface
 *        area heuristic, whose leaves are single boxes.
 *
 * A leaf names its box as a leaf of one block whose first block is the box's index; the tree has no blocks of its own.
 * Node 0 is the root, which exists for no boxes too.
 */
auto build_gpu_box_tree(hpp::span<const math::bbox> boxes) -> gpu_tree;

/**
 * @brief How far @p point lies from the nearest triangle of @p tree; infinity for a tree of none.
 *
 * The search ends at the first triangle within @p enough: a result up to that says only that one is so near.
 */
auto get_distance(const gpu_tree& tree, const math::vec3& point, float enough = 0.0f) -> float;

/**
 * @brief A triangle mesh prepared for closest-hit ray queries on the CPU, by one of the @ref backend ray tracers.
 *
 * Triangles are two-sided for intersection; which side a ray hit is the caller's to decide, from @ref get_normal,
 * the normal of each triangle's winding. Of hits at the same distance, which one is reported is up to the backend.
 *
 * Queries on a built scene are thread-safe. A build runs on the calling thread: the bakes that use this parallelise
 * over many scenes rather than inside one.
 */
class triangle_scene
{
public:
    static constexpr uint32_t invalid_triangle = std::numeric_limits<uint32_t>::max();
    /// Rays a batch for @ref intersect should hold to fill the backends' packets: one of Embree's, two native ones.
    static constexpr uint32_t packet_size = 8;

    triangle_scene();
    ~triangle_scene();
    triangle_scene(triangle_scene&& other) noexcept;
    auto operator=(triangle_scene&& other) noexcept -> triangle_scene&;
    triangle_scene(const triangle_scene&) = delete;
    auto operator=(const triangle_scene&) -> triangle_scene& = delete;

    /**
     * @brief Builds the scene on @p kind, replacing any previous one.
     * @param indices Three per triangle, into @p positions.
     * @return false when this build lacks @p kind (@ref is_backend_available), the backend could not build it, or an
     *         index is past @p positions; queries then report no hits.
     */
    auto build(const std::vector<math::vec3>& positions,
               const std::vector<uint32_t>& indices,
               backend kind = get_default_backend()) -> bool;

    /// The backend of the last build.
    auto get_backend() const -> backend;

    /// The closest hit with t in [@p t_near, @p t_far], ignoring @p skip_triangle.
    auto intersect(const math::vec3& origin,
                   const math::vec3& direction,
                   float t_near,
                   uint32_t skip_triangle = invalid_triangle,
                   float t_far = std::numeric_limits<float>::max()) const -> ray_hit;

    /**
     * @brief The closest hit of each of @p rays into the same element of @p hits, which must be as long.
     *
     * Both backends trace the rays in packets (Embree @ref packet_size at a time, the native backend four), which
     * costs less than one by one when they are coherent, such as rays leaving one point.
     */
    void intersect(hpp::span<const ray> rays, hpp::span<ray_hit> hits) const;

    /**
     * @brief Every triangle that has a point within @p reach of @p region, and possibly others whose bounds come that
     *        close.
     *
     * Each is listed once, in no particular order. Collection stops as soon as @p out is full and another one turns up.
     * @return how many were written, or out.size() + 1 when there were more than @p out holds.
     */
    auto collect_triangles(const math::bbox& region, float reach, hpp::span<uint32_t> out) const -> uint32_t;

    /// The normalized normal of the triangle's winding, (0, 0, 1) for a degenerate one.
    auto get_normal(uint32_t triangle) const -> const math::vec3&;

    /**
     * @brief Writes the tree of the last build into @p out, replacing its contents.
     * @return false when the last build failed or ran on another backend than the native one, which alone keeps such a
     *         tree. A scene of no triangle that can be hit has no nodes.
     */
    auto export_gpu_tree(gpu_tree& out) const -> bool;

private:
    std::unique_ptr<detail::scene_backend> implementation_;
    std::vector<math::vec3> normals_;
    backend backend_ = backend::native;
};

} // namespace raytracing
