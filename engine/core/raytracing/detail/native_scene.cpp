#include "binary_tree.h"
#include "lane_box.h"
#include "scene_backend.h"

#include <math/vec4_lanes.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <limits>
#include <utility>
#include <vector>

/// For the tests of a ray against a node and a block, whose rows of lanes a call would send through memory.
#if defined(_MSC_VER) && !defined(__clang__)
#define RAYTRACING_FORCEINLINE __forceinline
#else
#define RAYTRACING_FORCEINLINE inline __attribute__((always_inline))
#endif

namespace raytracing::detail
{
namespace
{

/// Leaves hold at most this many triangles.
constexpr uint32_t k_max_leaf_triangles = 4 * k_block_triangles;
/// Costs of a traversal step and of testing one triangle block, for the surface area heuristic.
constexpr float k_traversal_cost = 1.0f;
constexpr float k_block_cost = 1.0f;
/// Children of a traversal node.
constexpr uint32_t k_node_width = 4;
/// Sign combinations of a direction's three components.
constexpr uint32_t k_octants = 8;
/// Rays a packet traces together, one per lane of a math::vec4.
constexpr uint32_t k_packet_rays = 4;
/// Traversal stack entries: a node pushes at most k_node_width - 1 more than it pops, and widening the binary tree
/// makes no path longer.
constexpr uint32_t k_stack_size = 256;
static_assert(k_stack_size > (k_node_width - 1u) * (k_max_tree_depth + 1u), "the stack holds the deepest path");
/// A box's exit distance is widened by 1 + 2 gamma(3), gamma(n) = n u / (1 - n u) for the float unit roundoff u, so
/// rounding in the slab test never culls a box the ray touches.
constexpr float k_unit_roundoff = 0.5f * std::numeric_limits<float>::epsilon();
constexpr float k_box_exit_widening = 1.0f + 2.0f * (3.0f * k_unit_roundoff) / (1.0f - 3.0f * k_unit_roundoff);
/// The largest inverse of a direction component the slab test takes, with its sign: a component of zero has none, and
/// an infinite one times a distance of zero to a plane is no number.
constexpr float k_max_inverse_direction = 1e20f;

/// Rows of a wide node's bounds: the minimum and the maximum along x, then y, then z, as the GPU tree's.
constexpr uint32_t k_bounds_rows = gpu_tree::bounds_rows;

static_assert(gpu_tree::lanes == k_node_width && gpu_tree::lanes == k_block_triangles, "as wide as the GPU tree's");
static_assert(get_block_count(k_max_leaf_triangles) < (1u << (32u - gpu_tree::leaf_blocks_shift)), "block count fits");

/// The alignment of nodes and blocks: a node is two cache lines of this size, a block three.
constexpr size_t k_cache_line = 64;

/**
 * @brief A traversal node: the bounds of up to four children, laid out so one ray tests all four at once.
 *
 * Lanes without a child come last. They hold a box no ray enters (k_no_box_min, k_no_box_max), so a test needs no mask.
 */
struct alignas(k_cache_line) wide_node
{
    ///< One row per plane, minimum x, maximum x, minimum y, ..., one lane per child: a ray reads the row it enters a
    ///< box through and the row it leaves through by index (box_frame::near_plane).
    std::array<math::vec4, k_bounds_rows> bounds{};
    ///< Each child as the GPU tree's: its node index, a leaf by its blocks (gpu_tree::make_leaf) so that it is one word
    ///< too, or gpu_tree::empty_child.
    std::array<uint32_t, k_node_width> child{};
    ///< Per box_frame::octant, the lanes from the nearest child to the farthest as such a ray meets them, two bits
    ///< each, the nearest lowest. Known before the boxes are tested, so a processor can go on with the likely next
    ///< child.
    std::array<uint8_t, k_octants> order{};
};
static_assert(sizeof(wide_node) == 2 * k_cache_line, "a node is two cache lines");

/// The box of a lane without a child: its minimum lies past its maximum along every axis, so a ray leaves it before it
/// enters it, whichever way it runs.
constexpr float k_no_box_min = std::numeric_limits<float>::infinity();
constexpr float k_no_box_max = -std::numeric_limits<float>::infinity();

/**
 * @brief Up to four triangles of a leaf, laid out so one ray tests all of them at once.
 *
 * Each corner is three rows (x, y, z) of four lanes, one triangle per lane. A block of fewer than four repeats its last
 * triangle in the lanes left over, which finds the same hits again.
 */
struct alignas(k_cache_line) triangle_block
{
    std::array<math::vec4, 3> a{};
    std::array<math::vec4, 3> b{};
    std::array<math::vec4, 3> c{};
    ///< Each lane's triangle, indexed as in the input.
    std::array<uint32_t, k_block_triangles> id{};
};

/// A node or leaf waiting on a traversal stack: its wide_node::child, and where the ray enters its bounds. Trivial, as
/// a stack of them is not cleared.
struct stack_entry
{
    uint32_t child;
    float distance;
};

/// A node or leaf waiting on a packet's traversal stack: the rays that enter it, one bit each, and where each enters.
/// Trivial, as stack_entry.
struct packet_stack_entry
{
    ///< As wide_node::child.
    uint32_t child;
    uint32_t rays;
    math::vec4 distance;
};

/// Where a ray enters each child box of a node, and the children it enters before it leaves them and within its range,
/// one bit each. Trivial, as stack_entry.
struct child_entries
{
    math::vec4 enter;
    uint32_t entered;
};

/// What a ray's slab tests precompute, each value spread across the four lanes. Trivial, as stack_entry.
struct box_frame
{
    ///< The origin, one row per axis.
    std::array<math::vec4, 3> origin;
    ///< One over the direction, one row per axis (k_max_inverse_direction), and the same widened by k_box_exit_widening
    ///< for the planes a ray leaves a box through.
    std::array<math::vec4, 3> inverse;
    std::array<math::vec4, 3> exit_inverse;
    ///< Per axis, the wide_node::bounds row a ray enters a box through: the minimum along a positive direction, the
    ///< maximum along a negative one. It leaves through the other of the two, whose index differs in the lowest bit.
    ///< Picked once per ray, so a node needs no minimum and maximum of the two per axis (Embree's nearX / farX).
    std::array<uint32_t, 3> near_plane;
    ///< Per axis one bit, x lowest, set where the direction is negative.
    uint32_t octant;
};

/// What a ray's triangle tests precompute, each value spread across the four lanes. Trivial, as stack_entry.
struct triangle_frame
{
    ///< The origin along each of the axes below.
    math::vec4 origin_x;
    math::vec4 origin_y;
    math::vec4 origin_z;
    ///< The shear that maps the direction onto axis_z.
    math::vec4 shear_x;
    math::vec4 shear_y;
    math::vec4 shear_z;
    ///< The axes reordered so the direction's largest component comes last.
    uint32_t axis_x;
    uint32_t axis_y;
    uint32_t axis_z;
};

auto make_box_frame(const math::vec3& origin, const math::vec3& direction) -> box_frame
{
    box_frame frame;
    // One division for the three components.
    const math::vec4 limit(k_max_inverse_direction);
    const math::vec4 inverses = math::min(math::max(math::vec4(1.0f) / math::vec4(direction, 1.0f), -limit), limit);
    const std::array<float, 4> inverse = math::get_lanes(inverses);
    frame.origin = {math::vec4(origin.x), math::vec4(origin.y), math::vec4(origin.z)};
    frame.inverse = {math::vec4(inverse[0]), math::vec4(inverse[1]), math::vec4(inverse[2])};
    const math::vec4 widening(k_box_exit_widening);
    frame.exit_inverse = {frame.inverse[0] * widening, frame.inverse[1] * widening, frame.inverse[2] * widening};
    // Not negative rather than negative, as the mask compares.
    frame.octant = ~math::get_less_equal_mask(math::vec4(0.0f), inverses) & (k_octants - 1u);
    frame.near_plane = {frame.octant & 1u, 2u + ((frame.octant >> 1) & 1u), 4u + (frame.octant >> 2)};
    return frame;
}

auto make_triangle_frame(const math::vec3& origin, const math::vec3& direction) -> triangle_frame
{
    triangle_frame frame;
    const math::vec3 magnitude = math::abs(direction);
    frame.axis_z =
        magnitude.x > magnitude.y ? (magnitude.x > magnitude.z ? 0u : 2u) : (magnitude.y > magnitude.z ? 1u : 2u);
    frame.axis_x = frame.axis_z == 2u ? 0u : frame.axis_z + 1u;
    frame.axis_y = frame.axis_x == 2u ? 0u : frame.axis_x + 1u;
    const std::array<float, 3> origins = {origin.x, origin.y, origin.z};
    const std::array<float, 3> components = {direction.x, direction.y, direction.z};
    frame.origin_x = math::vec4(origins[frame.axis_x]);
    frame.origin_y = math::vec4(origins[frame.axis_y]);
    frame.origin_z = math::vec4(origins[frame.axis_z]);
    const float inverse_z = 1.0f / components[frame.axis_z];
    frame.shear_x = math::vec4(-components[frame.axis_x] * inverse_z);
    frame.shear_y = math::vec4(-components[frame.axis_y] * inverse_z);
    frame.shear_z = math::vec4(inverse_z);
    return frame;
}

/// One corner of each lane's triangle, relative to the ray origin in the ray's sheared frame: there the ray runs along
/// +z from (0, 0). Its z is @ref along times triangle_frame::shear_z, which only a hit needs.
struct sheared_corners
{
    math::vec4 x;
    math::vec4 y;
    math::vec4 along;
};

/// One function for every corner, so a corner several triangles share lands on exactly the same point for each.
RAYTRACING_FORCEINLINE auto shear_corners(const triangle_frame& frame, const std::array<math::vec4, 3>& corner)
    -> sheared_corners
{
    const math::vec4 along = corner[frame.axis_z] - frame.origin_z;
    return {corner[frame.axis_x] - frame.origin_x + frame.shear_x * along,
            corner[frame.axis_y] - frame.origin_y + frame.shear_y * along,
            along};
}

/// A block's triangles in one ray's sheared frame, with their edge functions and the lanes that may hold a hit.
struct block_test
{
    sheared_corners a;
    sheared_corners b;
    sheared_corners c;
    math::vec4 edge_a;
    math::vec4 edge_b;
    math::vec4 edge_c;
    ///< One bit per lane: no two of its edge functions have opposite signs.
    uint32_t candidates;
    ///< One bit per lane: an edge function is zero, or two of them have a product too small for a float, so the signs
    ///< have not settled it.
    uint32_t undecided;
};

/**
 * @brief Watertight ray-triangle test, two-sided, on every triangle of a block at once: this half finds the lanes
 *        that may hold a hit, @ref take_block_hits takes them.
 *
 * In the sheared frame the ray is the z axis, so the ray hits a triangle when the origin lies inside the triangle's
 * projection: when its three edge functions share a sign. Two triangles sharing an edge compute exactly opposite
 * values on it, so no ray slips between them; this file is compiled without fused multiply-adds, which would round the
 * two differently. An edge function rounded to zero has no sign to go by: it rules nothing out here, and the other half
 * decides it in double. One that is not zero has the sign of the exact value, as rounding keeps the order of the two
 * products it subtracts, so two of opposite signs rule a triangle out whatever the third is.
 *
 * Most rays miss every triangle of most leaves they reach, so this half settles that for all four lanes without a
 * branch, and stays small enough for the compiler to inline into both traversals.
 */
RAYTRACING_FORCEINLINE auto test_block(const triangle_frame& frame, const triangle_block& block) -> block_test
{
    block_test test;
    test.a = shear_corners(frame, block.a);
    test.b = shear_corners(frame, block.b);
    test.c = shear_corners(frame, block.c);
    test.edge_a = test.b.x * test.c.y - test.b.y * test.c.x;
    test.edge_b = test.c.x * test.a.y - test.c.y * test.a.x;
    test.edge_c = test.a.x * test.b.y - test.a.y * test.b.x;
    // The lowest edge function times the highest is negative exactly where two have opposite signs.
    const math::vec4 lowest = math::min(test.edge_a, math::min(test.edge_b, test.edge_c));
    const math::vec4 highest = math::max(test.edge_a, math::max(test.edge_b, test.edge_c));
    const math::vec4 product = lowest * highest;
    test.candidates = math::get_less_equal_mask(math::vec4(0.0f), product);
    test.undecided = math::get_less_equal_mask(product, math::vec4(0.0f));
    return test;
}

/**
 * @brief Decides one lane with a float edge function of exactly zero in double, where the products of two floats are
 *        exact, so a ray through an edge or a corner is decided alike by every triangle there; points on an edge count
 *        as inside. False when the ray misses the triangle; otherwise @p t is where it hits.
 */
auto intersect_lane_in_double(const triangle_frame& frame, const block_test& test, uint32_t lane, float& t) -> bool
{
    const double a_x = test.a.x[lane];
    const double a_y = test.a.y[lane];
    const double b_x = test.b.x[lane];
    const double b_y = test.b.y[lane];
    const double c_x = test.c.x[lane];
    const double c_y = test.c.y[lane];
    const double edge_a = b_x * c_y - b_y * c_x;
    const double edge_b = c_x * a_y - c_y * a_x;
    const double edge_c = a_x * b_y - a_y * b_x;
    const bool has_negative = edge_a < 0.0 || edge_b < 0.0 || edge_c < 0.0;
    const bool has_positive = edge_a > 0.0 || edge_b > 0.0 || edge_c > 0.0;
    const double determinant = edge_a + edge_b + edge_c;
    if((has_negative && has_positive) || determinant == 0.0)
    {
        return false;
    }
    const float shear_z = frame.shear_z[lane];
    const double scaled = edge_a * double(shear_z * test.a.along[lane]) +
                          edge_b * double(shear_z * test.b.along[lane]) +
                          edge_c * double(shear_z * test.c.along[lane]);
    t = float(scaled / determinant);
    return true;
}

/**
 * @brief The second half of the watertight test, for the lanes @ref test_block could not rule out: takes a hit with t
 *        in [@p t_near, @p best.t]; a tie replaces the earlier hit, as Embree's does.
 */
RAYTRACING_FORCEINLINE void take_block_hits(const triangle_frame& frame,
                                            const block_test& test,
                                            const triangle_block& block,
                                            const math::vec4& near_limit,
                                            float t_near,
                                            uint32_t skip_triangle,
                                            ray_hit& best)
{
    const math::vec4 scaled = test.edge_a * (frame.shear_z * test.a.along) +
                              test.edge_b * (frame.shear_z * test.b.along) +
                              test.edge_c * (frame.shear_z * test.c.along);
    const math::vec4 distances = scaled / (test.edge_a + test.edge_b + test.edge_c);
    const uint32_t in_range = math::get_less_equal_mask(near_limit, distances) &
                              math::get_less_equal_mask(distances, math::vec4(best.t));
    uint32_t candidates = test.candidates & (in_range | test.undecided);
    if(candidates == 0)
    {
        return;
    }
    const std::array<float, 4> distance = math::get_lanes(distances);
    for(; candidates != 0; candidates &= candidates - 1u)
    {
        const uint32_t lane = uint32_t(std::countr_zero(candidates));
        if(block.id[lane] == skip_triangle)
        {
            continue;
        }
        float t = distance[lane];
        if(((test.undecided >> lane) & 1u) != 0 && !intersect_lane_in_double(frame, test, lane, t))
        {
            continue;
        }
        if(!(t >= t_near && t <= best.t))
        {
            continue;
        }
        best.t = t;
        best.triangle = block.id[lane];
        best.is_hit = true;
    }
}

auto to_lanes(const std::array<float, 4>& values) -> math::vec4
{
    return math::vec4(values[0], values[1], values[2], values[3]);
}

/// How the subtree of a binary node becomes children of a wide one, at the least cost.
struct child_choice
{
    ///< What the subtree costs as at most one, two and three children.
    std::array<float, k_node_width - 1> cost{};
    ///< Of two, three and four children, how many its left half makes up. Zero where fewer children cost no more.
    std::array<uint8_t, k_node_width - 1> left_slots{};
    ///< Whether the subtree as one child is a leaf rather than a node.
    bool is_leaf = false;
};

/// What a leaf of @p triangles costs a ray that enters it.
auto get_leaf_cost(uint32_t triangles) -> float
{
    return k_block_cost * float(get_block_count(triangles));
}

/**
 * @brief The cheapest way to widen @p tree, by the surface area heuristic: for every subtree, from the leaves up,
 *        whether it is best a leaf, a node of its own, or two or three children of the node above it (Ylitie, Karras
 *        and Laine 2017).
 */
auto choose_children(const binary_tree& tree) -> std::vector<child_choice>
{
    std::vector<child_choice> choices(tree.nodes.size());
    for(size_t index = tree.nodes.size(); index-- > 0;)
    {
        const binary_node& node = tree.nodes[index];
        child_choice& choice = choices[index];
        const float surface = node.bounds.get_surface();
        const float leaf_cost = surface * get_leaf_cost(node.count);
        if(node.is_leaf())
        {
            choice.is_leaf = true;
            choice.cost.fill(leaf_cost);
            continue;
        }
        const child_choice& left = choices[index + 1];
        const child_choice& right = choices[node.right];
        // The cheapest split of two, three and four children between the halves.
        std::array<float, k_node_width - 1> split_cost;
        for(uint32_t slots = 2; slots <= k_node_width; ++slots)
        {
            float best = std::numeric_limits<float>::max();
            for(uint32_t left_slots = 1; left_slots < slots; ++left_slots)
            {
                const float cost = left.cost[left_slots - 1] + right.cost[slots - left_slots - 1];
                // The first is taken whatever it costs: bounds of huge numbers have a surface past all floats.
                if(left_slots == 1 || cost < best)
                {
                    best = cost;
                    choice.left_slots[slots - 2] = uint8_t(left_slots);
                }
            }
            split_cost[slots - 2] = best;
        }
        const float node_cost = surface * k_traversal_cost + split_cost[k_node_width - 2];
        choice.is_leaf = node.count <= k_max_leaf_triangles && leaf_cost <= node_cost;
        choice.cost[0] = choice.is_leaf ? leaf_cost : node_cost;
        for(uint32_t slots = 2; slots < k_node_width; ++slots)
        {
            const float fewer = choice.cost[slots - 2];
            const bool is_better = split_cost[slots - 2] < fewer;
            choice.cost[slots - 1] = is_better ? split_cost[slots - 2] : fewer;
            if(!is_better)
            {
                choice.left_slots[slots - 2] = 0;
            }
        }
    }
    return choices;
}

/// Adds the children the subtree at @p binary_index becomes where @p slots are free to @p picked.
void pick_children(const binary_tree& tree,
                   const std::vector<child_choice>& choices,
                   uint32_t binary_index,
                   uint32_t slots,
                   std::array<uint32_t, k_node_width>& picked,
                   uint32_t& picked_count)
{
    const child_choice& choice = choices[binary_index];
    while(slots > 1 && choice.left_slots[slots - 2] == 0)
    {
        --slots;
    }
    if(slots == 1)
    {
        picked[picked_count++] = binary_index;
        return;
    }
    const uint32_t left_slots = choice.left_slots[slots - 2];
    pick_children(tree, choices, binary_index + 1u, left_slots, picked, picked_count);
    pick_children(tree, choices, tree.nodes[binary_index].right, slots - left_slots, picked, picked_count);
}

/**
 * @brief The native backend: a spatial-split surface-area-heuristic tree widened to four children per node, traversed
 *        by one ray, or by a packet of four that walk it together, with the four child boxes and a block's four
 *        triangles each tested together on the math library's SIMD vectors.
 */
class native_scene final : public scene_backend
{
public:
    auto build(const std::vector<math::vec3>& positions, const std::vector<uint32_t>& indices) -> bool override
    {
        blocks_.clear();
        nodes_.clear();
        const binary_tree tree = build_binary_tree(positions, indices);
        if(tree.nodes.empty())
        {
            return true;
        }
        blocks_.reserve(tree.triangles.size() / 2);
        nodes_.reserve(tree.triangles.size() / 4 + 1);
        widen(positions, indices, tree, choose_children(tree), 0);
        // A child carries its index in 29 bits; a scene past that cannot be addressed.
        constexpr uint32_t k_max_child_index = (1u << gpu_tree::leaf_blocks_shift) - 1u;
        if(blocks_.size() > k_max_child_index || nodes_.size() > k_max_child_index)
        {
            blocks_.clear();
            nodes_.clear();
            return false;
        }
        return true;
    }

    auto intersect(const math::vec3& origin,
                   const math::vec3& direction,
                   float t_near,
                   uint32_t skip_triangle,
                   float t_far) const -> ray_hit override
    {
        return trace(origin, direction, t_near, skip_triangle, t_far);
    }

    void intersect(hpp::span<const ray> rays, hpp::span<ray_hit> hits) const override
    {
        for(size_t first = 0; first < rays.size(); first += k_packet_rays)
        {
            const size_t count = std::min<size_t>(k_packet_rays, rays.size() - first);
            if(count == 1)
            {
                // A lone ray is cheaper on its own than as a packet of one.
                const ray& lone = rays[first];
                hits[first] =
                    trace(lone.origin, lone.direction, lone.t_near, triangle_scene::invalid_triangle, lone.t_far);
                continue;
            }
            trace_packet(rays.subspan(first, count), hits.subspan(first, count));
        }
    }

private:
    /// The closest hit of one ray: the single-ray intersect, and a batch's lone ray.
    auto trace(const math::vec3& origin,
               const math::vec3& direction,
               float t_near,
               uint32_t skip_triangle,
               float t_far) const -> ray_hit
    {
        ray_hit best;
        best.t = t_far;
        if(nodes_.empty())
        {
            return best;
        }
        const box_frame frame = make_box_frame(origin, direction);
        const math::vec4 near_limit(t_near);
        math::vec4 far_limit(best.t * k_box_exit_widening);
        // Made at the first leaf: many rays reach none.
        triangle_frame triangles;
        bool has_triangles = false;
        std::array<stack_entry, k_stack_size> stack;
        uint32_t stack_size = 0;
        uint32_t current = 0;
        while(true)
        {
            if(const uint32_t blocks = gpu_tree::get_leaf_blocks(current); blocks > 0)
            {
                if(!has_triangles)
                {
                    triangles = make_triangle_frame(origin, direction);
                    has_triangles = true;
                }
                const triangle_block* block = blocks_.data() + gpu_tree::get_child_index(current);
                for(const triangle_block* end = block + blocks; block != end; ++block)
                {
                    const block_test test = test_block(triangles, *block);
                    if(test.candidates != 0)
                    {
                        take_block_hits(triangles, test, *block, near_limit, t_near, skip_triangle, best);
                        far_limit = math::vec4(best.t * k_box_exit_widening);
                    }
                }
            }
            else if(enter_children(frame, near_limit, far_limit, nodes_[current], current, stack, stack_size))
            {
                continue;
            }
            // Next from the stack, skipping whatever the hits found since lie beyond.
            stack_entry next;
            do
            {
                if(stack_size == 0)
                {
                    return best;
                }
                next = stack[--stack_size];
            } while(next.distance > best.t);
            current = next.child;
        }
    }

    /**
     * @brief The closest hits of two to four rays traced together: the tree is walked once for all of them, each node
     *        fetched and its children ordered once for the rays that enter it.
     *
     * Each ray tests boxes and triangles exactly as @ref trace does, against its own closest hit so far, so it finds
     * its hit at the same distance; only the order of the walk is shared. That pays for short rays leaving one point,
     * such as a sign vote's, which walk the same nodes; long rays part too early to share much.
     */
    void trace_packet(hpp::span<const ray> rays, hpp::span<ray_hit> hits) const
    {
        const uint32_t count = uint32_t(rays.size());
        std::array<box_frame, k_packet_rays> frames;
        std::array<triangle_frame, k_packet_rays> triangles;
        std::array<float, k_packet_rays> t_near{};
        std::array<ray_hit, k_packet_rays> best;
        for(uint32_t lane = 0; lane < count; ++lane)
        {
            const ray& source = rays[lane];
            frames[lane] = make_box_frame(source.origin, source.direction);
            triangles[lane] = make_triangle_frame(source.origin, source.direction);
            t_near[lane] = source.t_near;
            best[lane].t = source.t_far;
        }
        if(!nodes_.empty())
        {
            walk_packet(frames, triangles, t_near, (1u << count) - 1u, best);
        }
        for(uint32_t lane = 0; lane < count; ++lane)
        {
            hits[lane] = best[lane];
        }
    }

    /// The traversal of @ref trace_packet, for the rays of @p lanes.
    void walk_packet(const std::array<box_frame, k_packet_rays>& frames,
                     const std::array<triangle_frame, k_packet_rays>& triangles,
                     const std::array<float, k_packet_rays>& t_near,
                     uint32_t lanes,
                     std::array<ray_hit, k_packet_rays>& best) const
    {
        std::array<math::vec4, k_packet_rays> near_limits;
        for(uint32_t lane = 0; lane < k_packet_rays; ++lane)
        {
            near_limits[lane] = math::vec4(t_near[lane]);
        }
        std::array<packet_stack_entry, k_stack_size> stack;
        uint32_t stack_size = 0;
        packet_stack_entry current;
        current.child = 0u;
        current.rays = lanes;
        current.distance = to_lanes(t_near);
        while(true)
        {
            if(const uint32_t blocks = gpu_tree::get_leaf_blocks(current.child); blocks > 0)
            {
                const uint32_t first = gpu_tree::get_child_index(current.child);
                for(uint32_t block = first; block < first + blocks; ++block)
                {
                    for(uint32_t rays = current.rays; rays != 0; rays &= rays - 1u)
                    {
                        const uint32_t lane = uint32_t(std::countr_zero(rays));
                        const block_test test = test_block(triangles[lane], blocks_[block]);
                        if(test.candidates != 0)
                        {
                            take_block_hits(triangles[lane],
                                            test,
                                            blocks_[block],
                                            near_limits[lane],
                                            t_near[lane],
                                            triangle_scene::invalid_triangle,
                                            best[lane]);
                        }
                    }
                }
            }
            else if(enter_children_packet(frames, near_limits, best, nodes_[current.child], current, stack, stack_size))
            {
                continue;
            }
            // Next from the stack, for the rays whose hits found since do not lie before it.
            do
            {
                if(stack_size == 0)
                {
                    return;
                }
                current = stack[--stack_size];
                const math::vec4 limit(best[0].t, best[1].t, best[2].t, best[3].t);
                current.rays &= math::get_less_equal_mask(current.distance, limit);
            } while(current.rays == 0);
        }
    }

public:
    auto collect_triangles(const math::bbox& region, float reach, hpp::span<uint32_t> out) const -> uint32_t override
    {
        if(nodes_.empty())
        {
            return 0;
        }
        const uint32_t capacity = uint32_t(out.size());
        const float reach_squared = reach * reach;
        const std::array<math::vec4, 3> region_min = {math::vec4(region.min.x),
                                                      math::vec4(region.min.y),
                                                      math::vec4(region.min.z)};
        const std::array<math::vec4, 3> region_max = {math::vec4(region.max.x),
                                                      math::vec4(region.max.y),
                                                      math::vec4(region.max.z)};
        uint32_t count = 0;
        std::array<uint32_t, k_stack_size> stack;
        uint32_t stack_size = 0;
        stack[stack_size++] = 0u;
        while(stack_size > 0)
        {
            const wide_node& node = nodes_[stack[--stack_size]];
            const std::array<float, 4> distance_squared = get_gap_squared(node.bounds[0],
                                                                          node.bounds[2],
                                                                          node.bounds[4],
                                                                          node.bounds[1],
                                                                          node.bounds[3],
                                                                          node.bounds[5],
                                                                          region_min,
                                                                          region_max);
            for(uint32_t lane = 0; lane < k_node_width; ++lane)
            {
                if(node.child[lane] == gpu_tree::empty_child || !(distance_squared[lane] <= reach_squared))
                {
                    continue;
                }
                const uint32_t blocks = gpu_tree::get_leaf_blocks(node.child[lane]);
                if(blocks == 0)
                {
                    assert(stack_size < stack.size());
                    stack[stack_size++] = node.child[lane];
                    continue;
                }
                const uint32_t first = gpu_tree::get_child_index(node.child[lane]);
                for(uint32_t block = first; block < first + blocks; ++block)
                {
                    if(!collect_block(blocks_[block], region_min, region_max, reach_squared, out, count))
                    {
                        return capacity + 1;
                    }
                }
            }
        }
        return count;
    }

    auto export_gpu_tree(gpu_tree& out) const -> bool override
    {
        out.node_bounds.reserve(nodes_.size() * gpu_tree::bounds_rows);
        out.node_children.reserve(nodes_.size() * gpu_tree::lanes);
        for(const wide_node& node : nodes_)
        {
            out.node_bounds.insert(out.node_bounds.end(), node.bounds.begin(), node.bounds.end());
            out.node_children.insert(out.node_children.end(), node.child.begin(), node.child.end());
        }
        out.block_corners.reserve(blocks_.size() * gpu_tree::corner_rows);
        out.block_triangles.reserve(blocks_.size() * gpu_tree::lanes);
        for(const triangle_block& block : blocks_)
        {
            for(const auto* corner : {&block.a, &block.b, &block.c})
            {
                out.block_corners.insert(out.block_corners.end(), corner->begin(), corner->end());
            }
            out.block_triangles.insert(out.block_triangles.end(), block.id.begin(), block.id.end());
        }
        return true;
    }

private:
    /**
     * @brief Adds the triangles of @p block whose bounds come within reach of the region to @p out, once each: a
     *        spatial split leaves a triangle in more than one leaf. False when @p out overflows.
     */
    static auto collect_block(const triangle_block& block,
                              const std::array<math::vec4, 3>& region_min,
                              const std::array<math::vec4, 3>& region_max,
                              float reach_squared,
                              hpp::span<uint32_t> out,
                              uint32_t& count) -> bool
    {
        const std::array<float, 4> distance_squared =
            get_gap_squared(math::min(block.a[0], math::min(block.b[0], block.c[0])),
                            math::min(block.a[1], math::min(block.b[1], block.c[1])),
                            math::min(block.a[2], math::min(block.b[2], block.c[2])),
                            math::max(block.a[0], math::max(block.b[0], block.c[0])),
                            math::max(block.a[1], math::max(block.b[1], block.c[1])),
                            math::max(block.a[2], math::max(block.b[2], block.c[2])),
                            region_min,
                            region_max);
        for(uint32_t lane = 0; lane < k_block_triangles; ++lane)
        {
            if(!(distance_squared[lane] <= reach_squared))
            {
                continue;
            }
            const auto found = out.begin() + count;
            if(std::find(out.begin(), found, block.id[lane]) != found)
            {
                continue;
            }
            if(count == uint32_t(out.size()))
            {
                return false;
            }
            out[count++] = block.id[lane];
        }
        return true;
    }

    /**
     * @brief Tests a ray against a node's children: makes the nearest one it enters @p current and pushes the others,
     *        farthest first. False when the ray enters none of them.
     */
    RAYTRACING_FORCEINLINE static auto enter_children(const box_frame& frame,
                                                      const math::vec4& near_limit,
                                                      const math::vec4& far_limit,
                                                      const wide_node& node,
                                                      uint32_t& current,
                                                      std::array<stack_entry, k_stack_size>& stack,
                                                      uint32_t& stack_size) -> bool
    {
        const child_entries tested = test_children(frame, near_limit, far_limit, node);
        const uint32_t entered = tested.entered;
        if(entered == 0)
        {
            return false;
        }
        const uint32_t order = node.order[frame.octant];
        const uint32_t first = order & 3u;
        const uint32_t second = (order >> 2) & 3u;
        const uint32_t third = (order >> 4) & 3u;
        const uint32_t fourth = order >> 6;
        const std::array<float, 4> enter_lanes = math::get_lanes(tested.enter);
        const auto push = [&](uint32_t lane)
        {
            stack[stack_size] = {node.child[lane], enter_lanes[lane]};
            stack_size += (entered >> lane) & 1u;
        };
        assert(stack_size + k_node_width - 1u <= stack.size());
        if((entered >> first) & 1u)
        {
            push(fourth);
            push(third);
            push(second);
            current = node.child[first];
        }
        else if((entered >> second) & 1u)
        {
            push(fourth);
            push(third);
            current = node.child[second];
        }
        else if((entered >> third) & 1u)
        {
            push(fourth);
            current = node.child[third];
        }
        else
        {
            current = node.child[fourth];
        }
        return true;
    }

    /// The slab test of one ray against a node's four child boxes, with the ray's range [@p near_limit, @p far_limit],
    /// the far limit widened as the exits are (k_box_exit_widening).
    RAYTRACING_FORCEINLINE static auto test_children(const box_frame& frame,
                                                     const math::vec4& near_limit,
                                                     const math::vec4& far_limit,
                                                     const wide_node& node) -> child_entries
    {
        const uint32_t near_x = frame.near_plane[0];
        const uint32_t near_y = frame.near_plane[1];
        const uint32_t near_z = frame.near_plane[2];
        const math::vec4 enter_x = (node.bounds[near_x] - frame.origin[0]) * frame.inverse[0];
        const math::vec4 enter_y = (node.bounds[near_y] - frame.origin[1]) * frame.inverse[1];
        const math::vec4 enter_z = (node.bounds[near_z] - frame.origin[2]) * frame.inverse[2];
        const math::vec4 exit_x = (node.bounds[near_x ^ 1u] - frame.origin[0]) * frame.exit_inverse[0];
        const math::vec4 exit_y = (node.bounds[near_y ^ 1u] - frame.origin[1]) * frame.exit_inverse[1];
        const math::vec4 exit_z = (node.bounds[near_z ^ 1u] - frame.origin[2]) * frame.exit_inverse[2];
        child_entries tested;
        tested.enter = math::max(math::max(enter_x, enter_y), math::max(enter_z, near_limit));
        const math::vec4 exit = math::min(math::min(exit_x, exit_y), math::min(exit_z, far_limit));
        tested.entered = math::get_less_equal_mask(tested.enter, exit);
        return tested;
    }

    /**
     * @brief The packet form of @ref enter_children: each ray of @p current tests the children as it would alone, and
     *        the children any of them enters are walked nearest first, by the nearest entry of any ray.
     */
    static auto enter_children_packet(const std::array<box_frame, k_packet_rays>& frames,
                                      const std::array<math::vec4, k_packet_rays>& near_limits,
                                      const std::array<ray_hit, k_packet_rays>& best,
                                      const wide_node& node,
                                      packet_stack_entry& current,
                                      std::array<packet_stack_entry, k_stack_size>& stack,
                                      uint32_t& stack_size) -> bool
    {
        std::array<std::array<float, k_node_width>, k_packet_rays> enter_lanes{};
        std::array<uint32_t, k_packet_rays> entered{};
        uint32_t entered_by_any = 0;
        // Only an order: a ray's entry counts here even for a child it misses.
        math::vec4 nearest(std::numeric_limits<float>::infinity());
        for(uint32_t rays = current.rays; rays != 0; rays &= rays - 1u)
        {
            const uint32_t lane = uint32_t(std::countr_zero(rays));
            const math::vec4 far_limit(best[lane].t * k_box_exit_widening);
            const child_entries tested = test_children(frames[lane], near_limits[lane], far_limit, node);
            entered[lane] = tested.entered;
            entered_by_any |= tested.entered;
            enter_lanes[lane] = math::get_lanes(tested.enter);
            nearest = math::min(nearest, tested.enter);
        }
        if(entered_by_any == 0)
        {
            return false;
        }
        const std::array<float, k_node_width> order = math::get_lanes(nearest);
        const auto make_entry = [&](uint32_t child) -> packet_stack_entry
        {
            packet_stack_entry entry;
            entry.child = node.child[child];
            entry.rays = 0;
            for(uint32_t lane = 0; lane < k_packet_rays; ++lane)
            {
                entry.rays |= ((entered[lane] >> child) & 1u) << lane;
            }
            entry.distance = math::vec4(enter_lanes[0][child],
                                        enter_lanes[1][child],
                                        enter_lanes[2][child],
                                        enter_lanes[3][child]);
            return entry;
        };
        const uint32_t first = uint32_t(std::countr_zero(entered_by_any));
        entered_by_any &= entered_by_any - 1u;
        if(entered_by_any == 0)
        {
            current = make_entry(first);
            return true;
        }
        const uint32_t second = uint32_t(std::countr_zero(entered_by_any));
        if((entered_by_any & (entered_by_any - 1u)) == 0)
        {
            const bool second_is_nearer = order[second] < order[first];
            assert(stack_size < stack.size());
            stack[stack_size++] = make_entry(second_is_nearer ? first : second);
            current = make_entry(second_is_nearer ? second : first);
            return true;
        }
        entered_by_any |= 1u << first;
        std::array<uint32_t, k_node_width> sorted;
        uint32_t sorted_count = 0;
        for(; entered_by_any != 0; entered_by_any &= entered_by_any - 1u)
        {
            const uint32_t child = uint32_t(std::countr_zero(entered_by_any));
            uint32_t position = sorted_count++;
            while(position > 0 && order[sorted[position - 1]] < order[child])
            {
                sorted[position] = sorted[position - 1];
                --position;
            }
            sorted[position] = child;
        }
        // Farthest first, as enter_children.
        assert(stack_size + sorted_count - 1u <= stack.size());
        for(uint32_t i = 0; i + 1 < sorted_count; ++i)
        {
            stack[stack_size++] = make_entry(sorted[i]);
        }
        current = make_entry(sorted[sorted_count - 1]);
        return true;
    }

    /// Appends the blocks of a leaf of @p triangles and returns its child word.
    auto append_leaf(const std::vector<math::vec3>& positions,
                     const std::vector<uint32_t>& indices,
                     hpp::span<const uint32_t> triangles) -> uint32_t
    {
        // A spatial split may have left two parts of a triangle here, which are one in a leaf.
        std::array<uint32_t, k_max_leaf_triangles> unique;
        uint32_t count = 0;
        for(const uint32_t triangle : triangles)
        {
            if(std::find(unique.begin(), unique.begin() + count, triangle) == unique.begin() + count)
            {
                unique[count++] = triangle;
            }
        }
        const uint32_t first = uint32_t(blocks_.size());
        for(uint32_t skipped = 0; skipped < count; skipped += k_block_triangles)
        {
            const uint32_t lanes = std::min(k_block_triangles, count - skipped);
            blocks_.push_back(make_block(positions, indices, unique.data() + skipped, lanes));
        }
        return gpu_tree::make_leaf(first, uint32_t(blocks_.size()) - first);
    }

    /// @p lanes triangles of a leaf in lanes; fewer than four repeat the last one in the lanes left over.
    static auto make_block(const std::vector<math::vec3>& positions,
                           const std::vector<uint32_t>& indices,
                           const uint32_t* triangles,
                           uint32_t lanes) -> triangle_block
    {
        triangle_block block;
        // Rows a.x, a.y, a.z, b.x, ... c.z, one lane per triangle.
        std::array<std::array<float, k_block_triangles>, 9> rows{};
        for(uint32_t lane = 0; lane < k_block_triangles; ++lane)
        {
            const uint32_t id = triangles[std::min(lane, lanes - 1u)];
            block.id[lane] = id;
            for(uint32_t corner = 0; corner < 3; ++corner)
            {
                const math::vec3& position = positions[indices[size_t(id) * 3 + corner]];
                for(uint32_t axis = 0; axis < 3; ++axis)
                {
                    rows[corner * 3 + axis][lane] = position[axis];
                }
            }
        }
        for(uint32_t axis = 0; axis < 3; ++axis)
        {
            block.a[axis] = to_lanes(rows[0 + axis]);
            block.b[axis] = to_lanes(rows[3 + axis]);
            block.c[axis] = to_lanes(rows[6 + axis]);
        }
        return block;
    }

    /// wide_node::order of children with bounds @p rows: sorted by where a ray along the octant's diagonal meets the
    /// corner of each box that faces it. A lane without a child comes last.
    static auto get_child_order(const std::array<math::vec4, k_bounds_rows>& rows) -> std::array<uint8_t, k_octants>
    {
        std::array<uint8_t, k_octants> order{};
        for(uint32_t octant = 0; octant < k_octants; ++octant)
        {
            const auto get_facing_side = [&](uint32_t axis)
            {
                return ((octant >> axis) & 1u) != 0 ? -rows[2 * axis + 1] : rows[2 * axis];
            };
            const std::array<float, k_node_width> distance =
                math::get_lanes(get_facing_side(0) + get_facing_side(1) + get_facing_side(2));
            std::array<uint32_t, k_node_width> lanes = {0, 1, 2, 3};
            const auto sort = [&](uint32_t nearer, uint32_t farther)
            {
                if(distance[lanes[farther]] < distance[lanes[nearer]])
                {
                    std::swap(lanes[nearer], lanes[farther]);
                }
            };
            // A sorting network of four.
            sort(0, 1);
            sort(2, 3);
            sort(0, 2);
            sort(1, 3);
            sort(1, 2);
            order[octant] = uint8_t(lanes[0] | (lanes[1] << 2) | (lanes[2] << 4) | (lanes[3] << 6));
        }
        return order;
    }

    /**
     * @brief Turns the binary subtree at @p binary_index into wide nodes and returns the index of its top one, whose
     *        children are those @p choices picks (choose_children).
     */
    auto widen(const std::vector<math::vec3>& positions,
               const std::vector<uint32_t>& indices,
               const binary_tree& tree,
               const std::vector<child_choice>& choices,
               uint32_t binary_index) -> uint32_t
    {
        std::array<uint32_t, k_node_width> picked{};
        uint32_t picked_count = 0;
        // The root of a tree that is one leaf is a node's only child.
        const uint32_t slots = choices[binary_index].is_leaf ? 1u : k_node_width;
        pick_children(tree, choices, binary_index, slots, picked, picked_count);
        const uint32_t index = uint32_t(nodes_.size());
        nodes_.emplace_back();
        // Built aside: widening a child appends to nodes_, which may move this node.
        wide_node node;
        node.child.fill(gpu_tree::empty_child);
        std::array<std::array<float, k_node_width>, k_bounds_rows> rows;
        for(uint32_t axis = 0; axis < 3; ++axis)
        {
            rows[2 * axis + 0].fill(k_no_box_min);
            rows[2 * axis + 1].fill(k_no_box_max);
        }
        for(uint32_t lane = 0; lane < picked_count; ++lane)
        {
            const binary_node& child = tree.nodes[picked[lane]];
            const std::array<float, 4> minimum = math::get_lanes(child.bounds.min);
            const std::array<float, 4> maximum = math::get_lanes(child.bounds.max);
            for(uint32_t axis = 0; axis < 3; ++axis)
            {
                rows[2 * axis + 0][lane] = minimum[axis];
                rows[2 * axis + 1][lane] = maximum[axis];
            }
            const hpp::span<const uint32_t> triangles(tree.triangles.data() + child.first, child.count);
            node.child[lane] = choices[picked[lane]].is_leaf ? append_leaf(positions, indices, triangles)
                                                             : widen(positions, indices, tree, choices, picked[lane]);
        }
        for(uint32_t row = 0; row < k_bounds_rows; ++row)
        {
            node.bounds[row] = to_lanes(rows[row]);
        }
        node.order = get_child_order(node.bounds);
        nodes_[index] = node;
        return index;
    }

    std::vector<triangle_block> blocks_;
    std::vector<wide_node> nodes_;
};

} // namespace

auto make_native_scene() -> std::unique_ptr<scene_backend>
{
    return std::make_unique<native_scene>();
}

} // namespace raytracing::detail
