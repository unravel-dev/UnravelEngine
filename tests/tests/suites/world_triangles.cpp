/*
 * Validation suite for the triangles rays are traced through (engine/engine/rendering/tracing): the file kept beside a
 * mesh, the buffers the shaders read and the choice of each submesh's LOD.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "world triangles"
 *
 *   - a walk of the packed rows alone, as tracing/rt_world_triangles.sh reads them, finds the hits a brute-force search
 *     of the placed triangles finds, on the same instance and triangle, with mirrored and scaled placements;
 *   - a node's packed bounds hold its children's, and a ray that enters a child's bounds enters its packed ones with the
 *     shader's own arithmetic, from however far away;
 *   - the row counts, bits and values in the shader are those of traced_geometry.h, world_triangle_rows.h and
 *     material_graph.h;
 *   - each LOD of each submesh packs its own triangles and only the vertices they use, and its error is the distance of
 *     the farthest vertex of the full detail from its surface;
 *   - a mesh's file gives back what was written, the coarsest LODs first, and nothing for another mesh's, a damaged or a
 *     missing file;
 *   - ranges of a buffer are handed out without overlap, wherever there is a gap, and all of it when nothing was given back;
 *   - a pool's size follows what the scene needs and the device allows, does not flip, and seldom changes while a scene loads;
 *   - when its gaps are too small, the fewest units move to make one that is large enough;
 *   - whatever is wanted, read late, lost or dropped in between, the pool ends up holding the rows of every LOD that is
 *     wanted, never two in one place, without more read ahead, uploaded or moved a frame than allowed, and reads none twice;
 *   - a submesh that is traced stays so while its LODs come and go;
 *   - the chosen LODs never pass their room, keep the full detail while all fits, take detail where its loss shows least,
 *     leave no room unused, and never show a larger error for more room; an error shows by its distance and scale.
 */

#include "../tests.h"
#include "soup_distance.h"

#include <engine/rendering/mesh.h>
#include <engine/rendering/tracing/traced_mesh.h>
#include <engine/rendering/tracing/triangle_detail.h>
#include <engine/rendering/tracing/triangle_pool.h>
#include <engine/rendering/tracing/triangle_residency.h>
#include <engine/rendering/free_ranges.h>
#include <engine/rendering/tracing/tree_rows.h>
#include <engine/rendering/tracing/world_triangle_rows.h>

#include <raytracing/triangle_scene.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <numeric>
#include <random>
#include <regex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace unravel;
using namespace unravel::test;

namespace
{

/// A soup of small triangles, and its rows.
struct soup
{
    std::vector<uint32_t> vertices;
    std::vector<uint32_t> indices;
    traced_geometry geometry;
};

auto make_soup(std::mt19937& random, uint32_t triangle_count) -> soup
{
    std::uniform_real_distribution<float> place(-2.0f, 2.0f);
    std::uniform_real_distribution<float> offset(-0.5f, 0.5f);
    soup made;
    std::vector<math::vec3> positions;
    for(uint32_t triangle = 0; triangle < triangle_count; ++triangle)
    {
        const math::vec3 center(place(random), place(random), place(random));
        for(uint32_t corner = 0; corner < 3; ++corner)
        {
            made.indices.push_back(uint32_t(positions.size()));
            positions.push_back(center + math::vec3(offset(random), offset(random), offset(random)));
        }
    }
    for(const math::vec3& position : positions)
    {
        uint32_t words[traced_vertex_words] = {};
        std::memcpy(words, &position, sizeof(float) * 3);
        made.vertices.insert(made.vertices.end(), std::begin(words), std::end(words));
    }
    raytracing::triangle_scene scene;
    raytracing::gpu_tree tree;
    require(scene.build(positions, made.indices, raytracing::backend::native) && scene.export_gpu_tree(tree),
            "a soup's tree builds");
    made.geometry = make_traced_geometry(made.vertices, made.indices, tree);
    return made;
}

/// A hit as the shaders name it.
struct row_hit
{
    bool is_hit = false;
    double t = 0.0;
    uint32_t instance = 0;
    /// In the vertices' buffer.
    uint32_t primitive = 0;
};

struct test_ray
{
    math::dvec3 origin{0.0};
    math::dvec3 direction{0.0, 0.0, 1.0};
};

/// Where @p ray meets the triangle @p a, @p b, @p c; infinity where it does not (Moeller and Trumbore).
auto intersect_triangle(const test_ray& ray, const math::dvec3& a, const math::dvec3& b, const math::dvec3& c) -> double
{
    constexpr double miss = std::numeric_limits<double>::infinity();
    const math::dvec3 ab = b - a;
    const math::dvec3 ac = c - a;
    const math::dvec3 p = math::cross(ray.direction, ac);
    const double det = math::dot(ab, p);
    if(std::abs(det) < 1e-14)
    {
        return miss;
    }
    const math::dvec3 to_origin = ray.origin - a;
    const double u = math::dot(to_origin, p) / det;
    const math::dvec3 q = math::cross(to_origin, ab);
    const double v = math::dot(ray.direction, q) / det;
    const double t = math::dot(ac, q) / det;
    return u >= 0.0 && v >= 0.0 && u + v <= 1.0 && t > 0.0 ? t : miss;
}

/// The two sides of a box along one axis.
struct axis_sides
{
    double low = 0.0;
    double high = 0.0;
};

using box_sides = std::array<axis_sides, 3>;

/// The bytes that hold a node's low and high sides along one axis, a lane each, and the grid they count steps of.
struct packed_axis
{
    uint32_t low = 0;
    uint32_t high = 0;
    float corner = 0.0f;
    float step = 0.0f;

    static auto get_steps(uint32_t sides, uint32_t lane) -> uint32_t
    {
        return (sides >> (lane * 8)) & 255u;
    }
};

auto get_packed_axes(const packed_node& node) -> std::array<packed_axis, 3>
{
    return {packed_axis{node.sides_xy[0], node.sides_xy[1], node.corner[0], node.step_x},
            packed_axis{node.sides_xy[2], node.sides_xy[3], node.corner[1], node.step_y},
            packed_axis{node.sides_z[0], node.sides_z[1], node.corner[2], node.step_z}};
}

/// The bounds lane @p lane of @p node packs.
auto get_packed_sides(const packed_node& node, uint32_t lane) -> box_sides
{
    box_sides sides;
    const std::array<packed_axis, 3> axes = get_packed_axes(node);
    for(size_t axis = 0; axis < axes.size(); ++axis)
    {
        const packed_axis& packed = axes[axis];
        sides[axis] = {double(packed.corner) + double(packed.step) * packed_axis::get_steps(packed.low, lane),
                       double(packed.corner) + double(packed.step) * packed_axis::get_steps(packed.high, lane)};
    }
    return sides;
}

/// Whether @p ray enters the box of @p sides before @p t_far; a box whose sides are the wrong way round holds nothing.
auto enters_sides(const box_sides& sides, const test_ray& ray, double t_far, double tolerance) -> bool
{
    double t_near = 0.0;
    for(int axis = 0; axis < 3; ++axis)
    {
        if(sides[axis].low > sides[axis].high)
        {
            return false;
        }
        const double inverse = 1.0 / (std::abs(ray.direction[axis]) > 1e-12 ? ray.direction[axis] : 1e-12);
        const double first = (sides[axis].low - ray.origin[axis]) * inverse;
        const double second = (sides[axis].high - ray.origin[axis]) * inverse;
        t_near = std::max(t_near, std::min(first, second));
        t_far = std::min(t_far, std::max(first, second));
    }
    return t_near <= t_far * (1.0 + tolerance) + tolerance;
}

auto load_node(const triangle_row* rows) -> packed_node
{
    packed_node node;
    std::memcpy(&node, rows, sizeof(node));
    return node;
}

/// Whether @p ray enters the box of lane @p lane of the node whose rows start at @p node before @p t_far.
auto enters_lane(const triangle_row* node, uint32_t lane, const test_ray& ray, double t_far) -> bool
{
    return enters_sides(get_packed_sides(load_node(node), lane), ray, t_far, 1e-6);
}

/// The buffers as the shaders bind them.
struct packed_scene
{
    std::vector<triangle_row> trees;
    std::vector<triangle_row> vertices;
    std::vector<triangle_row> instances;
};

auto load_float(const triangle_row& row, uint32_t word) -> double
{
    float value = 0.0f;
    std::memcpy(&value, &row.words[word], sizeof(float));
    return double(value);
}

/// The point or, with @p w 0, the vector @p v mapped by the three matrix rows at @p rows.
auto transform_by_rows(const triangle_row* rows, const math::dvec3& v, double w) -> math::dvec3
{
    math::dvec3 mapped(0.0);
    for(int row = 0; row < 3; ++row)
    {
        mapped[row] = load_float(rows[row], 0) * v.x + load_float(rows[row], 1) * v.y + load_float(rows[row], 2) * v.z +
                      load_float(rows[row], 3) * w;
    }
    return mapped;
}

/// Corner @p corner of lane @p lane of the block whose rows start at @p block.
auto load_block_corner(const triangle_row* block, uint32_t corner, uint32_t lane) -> math::dvec3
{
    return {load_float(block[corner * 3], lane), load_float(block[corner * 3 + 1], lane), load_float(block[corner * 3 + 2], lane)};
}

/// The closest hit of @p ray in the leaf @p child of a submesh's tree, nearer than @p best.
void walk_blocks(const packed_scene& scene, uint32_t first_block_row, uint32_t child, uint32_t first_triangle,
                 const test_ray& local, uint32_t instance, row_hit& best)
{
    const uint32_t first = raytracing::gpu_tree::get_child_index(child);
    for(uint32_t block = first; block < first + raytracing::gpu_tree::get_leaf_blocks(child); ++block)
    {
        const triangle_row* rows = scene.trees.data() + first_block_row + block * triangle_rows::block;
        for(uint32_t lane = 0; lane < raytracing::gpu_tree::lanes; ++lane)
        {
            const double t = intersect_triangle(local,
                                                load_block_corner(rows, 0, lane),
                                                load_block_corner(rows, 1, lane),
                                                load_block_corner(rows, 2, lane));
            if(t < best.t)
            {
                best = {true, t, instance, first_triangle + rows[raytracing::gpu_tree::corner_rows].words[lane]};
            }
        }
    }
}

/// The closest hit of @p ray found from the rows alone, down the top tree and each submesh's tree it enters.
auto walk_rows(const packed_scene& scene, const test_ray& ray) -> row_hit
{
    row_hit best;
    best.t = std::numeric_limits<double>::infinity();
    const triangle_row& sections = scene.instances[0];
    if(sections.words[1] == 0)
    {
        return best;
    }
    std::vector<uint32_t> top = {0u};
    while(!top.empty())
    {
        const triangle_row* node = scene.instances.data() + triangle_rows::sections + top.back() * triangle_rows::node;
        top.pop_back();
        for(uint32_t lane = 0; lane < raytracing::gpu_tree::lanes; ++lane)
        {
            const uint32_t child = node[packed_node_children_row].words[lane];
            if(child == raytracing::gpu_tree::empty_child || !enters_lane(node, lane, ray, best.t))
            {
                continue;
            }
            if(raytracing::gpu_tree::get_leaf_blocks(child) == 0)
            {
                top.push_back(child);
                continue;
            }
            const uint32_t index = raytracing::gpu_tree::get_child_index(child);
            const triangle_row* instance = scene.instances.data() + sections.words[0] + index * triangle_rows::instance;
            const test_ray local{transform_by_rows(instance + 3, ray.origin, 1.0),
                                 transform_by_rows(instance + 3, ray.direction, 0.0)};
            const triangle_row& submesh = instance[6];
            std::vector<uint32_t> stack = {0u};
            while(!stack.empty())
            {
                const triangle_row* inner = scene.trees.data() + sections.words[2] + submesh.words[0] +
                                            stack.back() * triangle_rows::node;
                stack.pop_back();
                for(uint32_t inner_lane = 0; inner_lane < raytracing::gpu_tree::lanes; ++inner_lane)
                {
                    const uint32_t inner_child = inner[packed_node_children_row].words[inner_lane];
                    if(inner_child == raytracing::gpu_tree::empty_child || !enters_lane(inner, inner_lane, local, best.t))
                    {
                        continue;
                    }
                    if(raytracing::gpu_tree::get_leaf_blocks(inner_child) == 0)
                    {
                        stack.push_back(inner_child);
                        continue;
                    }
                    walk_blocks(scene,
                                sections.words[2] + submesh.words[1],
                                inner_child,
                                submesh.words[3],
                                local,
                                index,
                                best);
                }
            }
        }
    }
    return best;
}

/// The corners of triangle @p primitive read through the vertices' buffer, whose submesh's vertices start at
/// @p first_vertex.
auto load_corners(const packed_scene& scene, uint32_t primitive, uint32_t first_vertex) -> std::array<math::dvec3, 3>
{
    std::array<math::dvec3, 3> corners;
    for(uint32_t corner = 0; corner < 3; ++corner)
    {
        const uint32_t word = primitive * 3 + corner;
        const uint32_t vertex = scene.vertices[word / 4].words[word % 4] + first_vertex;
        const triangle_row& row = scene.vertices[vertex * triangle_rows::vertex];
        corners[corner] = {load_float(row, 0), load_float(row, 1), load_float(row, 2)};
    }
    return corners;
}

auto make_placement(std::mt19937& random, bool is_mirrored) -> math::mat4
{
    std::uniform_real_distribution<float> place(-12.0f, 12.0f);
    std::uniform_real_distribution<float> angle(-3.0f, 3.0f);
    std::uniform_real_distribution<float> scale(0.5f, 2.0f);
    math::mat4 world(1.0f);
    world = glm::translate(world, math::vec3(place(random), place(random), place(random)));
    world = glm::rotate(world, angle(random), math::normalize(math::vec3(angle(random), angle(random), 1.0f)));
    return glm::scale(world, math::vec3(scale(random) * (is_mirrored ? -1.0f : 1.0f), scale(random), scale(random)));
}

void test_packed_rows_find_the_placed_triangles()
{
    std::printf("test_packed_rows_find_the_placed_triangles\n");
    std::mt19937 random(7u);
    // Triangle counts whose indices end within a row, and before the vertices may start.
    std::vector<soup> soups;
    for(const uint32_t triangle_count : {61u, 1u, 3u, 40u, 122u, 5u})
    {
        soups.push_back(make_soup(random, triangle_count));
    }
    packed_scene scene;
    // Rows of nothing before the first, as in a pool: the numbers count from the buffers' start, not from the first soup's.
    scene.trees.resize(5);
    scene.vertices.resize(size_t(triangle_rows::vertex) * 7);
    std::vector<triangle_submesh> starts;
    for(const soup& item : soups)
    {
        const traced_extent& extent = item.geometry.extent;
        check(extent.tree_rows == item.geometry.trees.size() &&
                  size_t(extent.vertex_slots) * triangle_rows::vertex == item.geometry.vertices.size(),
              "a geometry has the rows its extent says");
        starts.push_back(place_triangle_submesh(
            extent, {uint32_t(scene.trees.size()), uint32_t(scene.vertices.size() / triangle_rows::vertex)}));
        scene.trees.insert(scene.trees.end(), item.geometry.trees.begin(), item.geometry.trees.end());
        scene.vertices.insert(scene.vertices.end(), item.geometry.vertices.begin(), item.geometry.vertices.end());
    }

    std::vector<uint32_t> placed_soups;
    std::vector<triangle_instance> instances;
    for(uint32_t index = 0; index < 48; ++index)
    {
        const uint32_t which = index % uint32_t(soups.size());
        triangle_instance& instance = instances.emplace_back();
        instance.submesh = starts[which];
        instance.world = make_placement(random, index % 2 == 1);
        instance.bounds = math::bbox::mul(math::bbox(math::vec3(-3.0f), math::vec3(3.0f)), instance.world);
        placed_soups.push_back(which);
    }
    scene.instances = make_triangle_instance_rows(instances);
    check_eq(scene.instances[0].words[1], instances.size(), "the instances' buffer counts them");

    std::uniform_real_distribution<double> place(-20.0, 20.0);
    uint32_t hits = 0;
    uint32_t mismatches = 0;
    uint32_t wrong_corners = 0;
    constexpr uint32_t ray_count = 2000;
    for(uint32_t index = 0; index < ray_count; ++index)
    {
        test_ray ray;
        ray.origin = {place(random), place(random), place(random)};
        ray.direction = math::normalize(math::dvec3(place(random), place(random), place(random)) * 0.5 - ray.origin);
        row_hit reference;
        reference.t = std::numeric_limits<double>::infinity();
        for(uint32_t instance = 0; instance < uint32_t(instances.size()); ++instance)
        {
            const soup& item = soups[placed_soups[instance]];
            const triangle_submesh& start = instances[instance].submesh;
            const math::dmat4 inverse = glm::inverse(math::dmat4(instances[instance].world));
            const test_ray local{math::dvec3(inverse * math::dvec4(ray.origin, 1.0)),
                                 math::dvec3(inverse * math::dvec4(ray.direction, 0.0))};
            for(uint32_t triangle = 0; triangle < uint32_t(item.indices.size() / 3); ++triangle)
            {
                const auto corners = load_corners(scene, start.first_triangle + triangle, start.first_vertex);
                for(uint32_t corner = 0; corner < 3; ++corner)
                {
                    float expected[3] = {};
                    const uint32_t vertex = item.indices[size_t(triangle) * 3 + corner];
                    std::memcpy(expected, item.vertices.data() + size_t(vertex) * traced_vertex_words, sizeof(expected));
                    wrong_corners += corners[corner] == math::dvec3(expected[0], expected[1], expected[2]) ? 0u : 1u;
                }
                const double t = intersect_triangle(local, corners[0], corners[1], corners[2]);
                if(t < reference.t)
                {
                    reference = {true, t, instance, start.first_triangle + triangle};
                }
            }
        }
        const row_hit walked = walk_rows(scene, ray);
        hits += reference.is_hit ? 1u : 0u;
        const bool is_same = walked.is_hit == reference.is_hit &&
                             (!walked.is_hit || (walked.instance == reference.instance && walked.primitive == reference.primitive &&
                                                 std::abs(walked.t - reference.t) < 1e-4 * (1.0 + reference.t)));
        mismatches += is_same ? 0u : 1u;
    }
    std::printf("  %zu instances, %u rays, %u hits, %u differ\n", instances.size(), ray_count, hits, mismatches);
    check(hits > ray_count / 5, "the rays meaningfully hit");
    check_eq(mismatches, 0, "every ray finds the instance, the triangle and the distance the brute-force search finds");
    check_eq(wrong_corners, 0, "a triangle's corners read through the vertices' buffer are its mesh's");
}

void test_empty_scene_rows()
{
    std::printf("test_empty_scene_rows\n");
    const auto rows = make_triangle_instance_rows({});
    check(rows.size() > 1 && rows[0].words[1] == 0, "an empty scene has a root and says it holds no instance");
}

/// The value of `#define name value` in @p source, its u suffix left out; UINT32_MAX when it is missing.
auto get_define(const std::string& source, const std::string& name) -> uint32_t
{
    std::smatch match;
    const std::regex pattern("#define " + name + R"( (0x[0-9a-fA-F]+|\d+)u?\b)");
    return std::regex_search(source, match, pattern) ? uint32_t(std::stoul(match[1].str(), nullptr, 0)) : UINT32_MAX;
}

auto read_tracing_shader(const char* name) -> std::string
{
    std::stringstream text;
#if defined(ENGINE_DATA_DIR)
    std::ifstream stream(fs::path(ENGINE_DATA_DIR) / "data" / "shaders" / "tracing" / name);
    text << stream.rdbuf();
#else
    (void)name;
#endif
    return text.str();
}

/// The value of the float define @p name in @p source; 0, which no define here holds, when there is none.
auto get_float_define(const std::string& source, const std::string& name) -> float
{
    std::smatch match;
    const std::regex pattern("#define " + name + R"( ([0-9.]+(e-?\d+)?)\b)");
    return std::regex_search(source, match, pattern) ? std::stof(match[1].str()) : 0.0f;
}

/// How the shader widens a node's sides (RT_GRID_SLACK) and a ray's way out of them (RT_BOX_EXIT_WIDENING).
struct box_widening
{
    float slack = 0.0f;
    float exit = 0.0f;
};

/// rt_enter_boxes in tracing/rt_world_triangles.sh for one lane, in its own order and precision: whether a ray from
/// @p origin along @p direction enters it.
auto enters_as_shader(const packed_node& node, uint32_t lane, const math::vec3& origin, const math::vec3& direction,
                      const box_widening& widening) -> bool
{
    float enter = 0.0f;
    float leave = std::numeric_limits<float>::max();
    const std::array<packed_axis, 3> axes = get_packed_axes(node);
    for(int axis = 0; axis < 3; ++axis)
    {
        const packed_axis& packed = axes[size_t(axis)];
        const float inverse = (direction[axis] < 0.0f ? -1.0f : 1.0f) / std::max(std::abs(direction[axis]), 1.0e-20f);
        const float start = (packed.corner - origin[axis]) * inverse;
        const float step = packed.step * inverse;
        const float slack = std::abs(start) * widening.slack;
        const uint32_t near_sides = inverse >= 0.0f ? packed.low : packed.high;
        const uint32_t far_sides = inverse >= 0.0f ? packed.high : packed.low;
        enter = std::max(enter, float(packed_axis::get_steps(near_sides, lane)) * step + (start - slack));
        leave = std::min(leave, float(packed_axis::get_steps(far_sides, lane)) * step + (start + slack));
    }
    return enter <= leave * widening.exit;
}

/// A node of @p children boxes about @p size large around @p center, some of them flat, as a tree of one node.
auto make_node_tree(std::mt19937& random, uint32_t children, const math::vec3& center, float size) -> raytracing::gpu_tree
{
    std::uniform_real_distribution<float> place(-size, size);
    raytracing::gpu_tree tree;
    std::array<math::vec4, raytracing::gpu_tree::bounds_rows> rows{};
    for(uint32_t lane = 0; lane < raytracing::gpu_tree::lanes; ++lane)
    {
        math::bbox bounds;
        if(lane < children)
        {
            bounds.add_point(center + math::vec3(place(random), place(random), place(random)));
            math::vec3 other = center + math::vec3(place(random), place(random), place(random));
            if(random() % 3 == 0)
            {
                const auto axis = int(random() % 3);
                other[axis] = bounds.min[axis];
            }
            bounds.add_point(other);
        }
        raytracing::gpu_tree::set_lane_bounds(rows, lane, bounds);
        tree.node_children.push_back(lane < children ? raytracing::gpu_tree::make_leaf(lane + 7, 1)
                                                     : raytracing::gpu_tree::empty_child);
    }
    tree.node_bounds.assign(rows.begin(), rows.end());
    return tree;
}

/// What packing the nodes of make_node_tree got wrong.
struct packing_faults
{
    /// A side inside the child's own bounds, or more than a step outside them.
    uint32_t sides = 0;
    /// A lane without a child that holds something, or names a child the node does not have.
    uint32_t empty_lanes = 0;
    /// A ray that enters a child's bounds and not its packed ones.
    uint32_t lost_rays = 0;
    /// The rays that enter a child's bounds.
    uint32_t rays = 0;
};

void check_packed_lane(const raytracing::gpu_tree& tree, const packed_node& node, uint32_t lane, packing_faults& faults)
{
    const box_sides packed = get_packed_sides(node, lane);
    const std::array<packed_axis, 3> axes = get_packed_axes(node);
    for(size_t axis = 0; axis < packed.size(); ++axis)
    {
        const double low = tree.node_bounds[axis * 2][int(lane)];
        const double high = tree.node_bounds[axis * 2 + 1][int(lane)];
        const double step = axes[axis].step;
        const bool holds = packed[axis].low <= low && packed[axis].high >= high;
        const bool is_tight = packed[axis].low >= low - 1.001 * step && packed[axis].high <= high + 1.001 * step;
        faults.sides += holds && is_tight ? 0u : 1u;
    }
    faults.sides += node.children[lane] == tree.node_children[lane] ? 0u : 1u;
}

/// A point on an edge of the bounds of child @p lane of the one node of @p tree: a ray through it grazes them, so rounding
/// alone decides whether it enters.
auto pick_edge_point(std::mt19937& random, const raytracing::gpu_tree& tree, uint32_t lane) -> math::vec3
{
    std::uniform_real_distribution<float> share(0.0f, 1.0f);
    const auto edge_axis = int(random() % 3);
    math::vec3 point;
    for(int axis = 0; axis < 3; ++axis)
    {
        const float low = tree.node_bounds[size_t(axis) * 2][int(lane)];
        const float high = tree.node_bounds[size_t(axis) * 2 + 1][int(lane)];
        const float side = random() % 2 == 0 ? low : high;
        point[axis] = axis == edge_axis ? math::mix(low, high, share(random)) : side;
    }
    return point;
}

/// Sends rays from @p distance away through the children of the one node of @p tree, most of them along their edges.
void check_packed_rays(std::mt19937& random, const raytracing::gpu_tree& tree, const packed_node& node, uint32_t children,
                       const math::vec3& center, float size, float distance, const box_widening& widening, packing_faults& faults)
{
    std::uniform_real_distribution<float> place(-1.0f, 1.0f);
    for(uint32_t i = 0; i < 400; ++i)
    {
        math::vec3 away(place(random), place(random), place(random));
        if(random() % 4 == 0)
        {
            away[int(random() % 3)] = 0.0f;
        }
        const math::vec3 target = i % 8 == 0
                                      ? center + math::vec3(place(random), place(random), place(random)) * size
                                      : pick_edge_point(random, tree, uint32_t(random() % children));
        const math::vec3 origin = target + away * distance;
        const math::vec3 direction = target - origin;
        const test_ray exact{math::dvec3(origin), math::dvec3(direction)};
        for(uint32_t lane = 0; lane < children; ++lane)
        {
            box_sides sides;
            for(size_t axis = 0; axis < sides.size(); ++axis)
            {
                sides[axis] = {tree.node_bounds[axis * 2][int(lane)], tree.node_bounds[axis * 2 + 1][int(lane)]};
            }
            if(enters_sides(sides, exact, std::numeric_limits<double>::infinity(), 0.0))
            {
                ++faults.rays;
                faults.lost_rays += enters_as_shader(node, lane, origin, direction, widening) ? 0u : 1u;
            }
        }
    }
}

void test_packed_nodes_hold_their_children()
{
    std::printf("test_packed_nodes_hold_their_children\n");
#if defined(ENGINE_DATA_DIR)
    const std::string shader = read_tracing_shader("rt_world_triangles.sh");
    const box_widening widening{get_float_define(shader, "RT_GRID_SLACK"), get_float_define(shader, "RT_BOX_EXIT_WIDENING")};
    check(widening.slack > 0.0f && widening.exit > 1.0f, "the shader says how it widens a node's sides");
    std::mt19937 random(41u);
    std::uniform_real_distribution<float> place(-1.0f, 1.0f);
    packing_faults faults;
    for(const float size : {1e-3f, 1.0f, 300.0f})
    {
        for(const float offset : {0.0f, 1.0f, 5000.0f})
        {
            for(const float distance : {0.01f, 1.0f, 100.0f, 50000.0f})
            {
                for(uint32_t children = 1; children <= raytracing::gpu_tree::lanes; ++children)
                {
                    const math::vec3 center = math::vec3(place(random), place(random), place(random)) * offset;
                    const raytracing::gpu_tree tree = make_node_tree(random, children, center, size);
                    std::vector<triangle_row> rows(triangle_rows::node);
                    write_tree_nodes(rows, 0, tree);
                    const packed_node node = load_node(rows.data());
                    for(uint32_t lane = 0; lane < children; ++lane)
                    {
                        check_packed_lane(tree, node, lane, faults);
                    }
                    for(uint32_t lane = children; lane < raytracing::gpu_tree::lanes; ++lane)
                    {
                        const std::array<packed_axis, 3> axes = get_packed_axes(node);
                        const bool is_empty = std::all_of(axes.begin(),
                                                          axes.end(),
                                                          [&](const packed_axis& axis)
                                                          {
                                                              return packed_axis::get_steps(axis.low, lane) >
                                                                     packed_axis::get_steps(axis.high, lane);
                                                          });
                        faults.empty_lanes += is_empty && node.children[lane] == tree.node_children[0] ? 0u : 1u;
                    }
                    check_packed_rays(random, tree, node, children, center, size, distance, widening, faults);
                }
            }
        }
    }
    check_eq(faults.sides, 0u, "packed sides lie outside a child's bounds, by less than a step");
    check_eq(faults.empty_lanes, 0u, "a lane without a child holds nothing and stands for the first child");
    check(faults.rays > 1000, "the rays meaningfully enter children");
    check_eq(faults.lost_rays, 0u, "a ray that enters a child's bounds enters its packed ones");
#endif
}

/// The room a walk of the subtree at @p node needs, whatever order it takes a node's children in: the shader opens a node
/// only with room for all of its lanes but one, whether they hold a child or not.
auto get_stack_need(const raytracing::gpu_tree& tree, uint32_t node = 0) -> uint32_t
{
    using raytracing::gpu_tree;
    uint32_t deepest = 0;
    for(uint32_t lane = 0; lane < gpu_tree::lanes; ++lane)
    {
        const uint32_t child = tree.node_children[node * gpu_tree::lanes + lane];
        if(child != gpu_tree::empty_child && gpu_tree::get_leaf_blocks(child) == 0)
        {
            deepest = std::max(deepest, get_stack_need(tree, gpu_tree::get_child_index(child)));
        }
    }
    return gpu_tree::lanes - 1u + deepest;
}

/// The shader's one stack holds a walk down the instance tree and on down a mesh's, for layouts that make both deep: sizes
/// and distances that shrink over six orders of magnitude, about what float positions tell apart.
void test_deep_trees_fit_the_stack()
{
    std::printf("test_deep_trees_fit_the_stack\n");
    std::mt19937 random(41u);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    constexpr uint32_t count = 30000;
    std::vector<math::bbox> shrinking;
    std::vector<math::bbox> same;
    std::vector<math::vec3> positions;
    std::vector<uint32_t> indices;
    for(uint32_t i = 0; i < count; ++i)
    {
        // Each nearer the origin than the one before: a split by cost cuts off a few of the largest at a time.
        const float scale = std::pow(10.0f, -6.0f * float(i) / float(count));
        const math::vec3 center = scale * math::vec3(100.0f, 60.0f * unit(random), 60.0f * unit(random));
        shrinking.emplace_back(center - math::vec3(scale), center + math::vec3(scale));
        same.emplace_back(math::vec3(-1.0f), math::vec3(1.0f));
        for(uint32_t corner = 0; corner < 3; ++corner)
        {
            indices.push_back(uint32_t(positions.size()));
            positions.push_back(center + scale * math::vec3(unit(random), unit(random), unit(random)));
        }
    }
    raytracing::triangle_scene scene;
    raytracing::gpu_tree of_triangles;
    check(scene.build(positions, indices, raytracing::backend::native) && scene.export_gpu_tree(of_triangles),
          "the triangles' tree builds");
    const uint32_t instances = std::max(get_stack_need(raytracing::build_gpu_box_tree(shrinking)),
                                        get_stack_need(raytracing::build_gpu_box_tree(same)));
    const uint32_t triangles = get_stack_need(of_triangles);
    std::printf("  %u entries down the instances, %u down the triangles\n", instances, triangles);
    // One entry more marks where the walk leaves the instance.
    const uint32_t stack_size = get_define(read_tracing_shader("rt_world_triangles.sh"), "RT_STACK_SIZE");
    check(instances + 1u + triangles <= stack_size, "the deepest walk fits the shader's stack");
}

void test_shader_layout_matches()
{
    std::printf("test_shader_layout_matches\n");
#if defined(ENGINE_DATA_DIR)
    const std::string triangles = read_tracing_shader("rt_world_triangles.sh");
    check_eq(get_define(triangles, "RT_NODE_ROWS"), triangle_rows::node, "RT_NODE_ROWS");
    check_eq(get_define(triangles, "RT_NODE_CHILDREN_ROW"), uint32_t(packed_node_children_row), "RT_NODE_CHILDREN_ROW");
    check_eq(get_define(triangles, "RT_NODE_PUSHES"), raytracing::gpu_tree::lanes - 1u, "RT_NODE_PUSHES");
    check_eq(get_define(triangles, "RT_BLOCK_ROWS"), triangle_rows::block, "RT_BLOCK_ROWS");
    check_eq(get_define(triangles, "RT_BLOCK_TRIANGLES_ROW"), raytracing::gpu_tree::corner_rows, "RT_BLOCK_TRIANGLES_ROW");
    check_eq(get_define(triangles, "RT_INSTANCE_ROWS"), triangle_rows::instance, "RT_INSTANCE_ROWS");
    check_eq(get_define(triangles, "RT_VERTEX_ROWS"), triangle_rows::vertex, "RT_VERTEX_ROWS");
    check_eq(get_define(triangles, "RT_TOP_NODES_ROW"), triangle_rows::sections, "RT_TOP_NODES_ROW");
    check_eq(get_define(triangles, "RT_LEAF_BLOCKS_SHIFT"), raytracing::gpu_tree::leaf_blocks_shift, "RT_LEAF_BLOCKS_SHIFT");
    check_eq(get_define(triangles, "RT_SIDES_BOTH"), uint32_t(triangle_sides::both), "RT_SIDES_BOTH");
    check_eq(get_define(triangles, "RT_SIDES_FRONT"), uint32_t(triangle_sides::front), "RT_SIDES_FRONT");
    check_eq(get_define(triangles, "RT_SIDES_BACK"), uint32_t(triangle_sides::back), "RT_SIDES_BACK");
    check_eq(get_define(triangles, "RT_BLEND_OPAQUE"), uint32_t(material_blend_mode::opaque), "RT_BLEND_OPAQUE");
    check_eq(get_define(triangles, "RT_BLEND_DITHERED"), uint32_t(material_blend_mode::dithered), "RT_BLEND_DITHERED");
    check_eq(get_define(triangles, "RT_BLEND_TRANSLUCENT"), uint32_t(material_blend_mode::translucent), "RT_BLEND_TRANSLUCENT");
    check_eq(get_define(triangles, "RT_BLEND_PREMULTIPLIED"), uint32_t(material_blend_mode::premultiplied), "RT_BLEND_PREMULTIPLIED");
    check_eq(get_define(triangles, "RT_BLEND_ADDITIVE"), uint32_t(material_blend_mode::additive), "RT_BLEND_ADDITIVE");
    check_eq(get_define(triangles, "RT_BLEND_MODULATE"), uint32_t(material_blend_mode::modulate), "RT_BLEND_MODULATE");
    const std::string world = read_tracing_shader("rt_world.sh");
    check_eq(get_define(world, "RT_MASK_SHADOW_CASTER"), uint32_t(triangle_mask::shadow_caster), "RT_MASK_SHADOW_CASTER");
    check_eq(get_define(world, "RT_MASK_SHADOWLESS"), uint32_t(triangle_mask::shadowless), "RT_MASK_SHADOWLESS");

    // The record of one instance, its fields all different, read back with the shader's own rows and bits.
    triangle_instance instance;
    instance.submesh = {11u, 22u, 33u, 44u};
    instance.material_slot = 55;
    instance.sides = triangle_sides::back;
    instance.decides = true;
    instance.mask = triangle_mask::shadowless;
    instance.blend = material_blend_mode::additive;
    instance.bounds = math::bbox(math::vec3(-1.0f), math::vec3(1.0f));
    const std::vector<triangle_instance> instances = {instance};
    const auto rows = make_triangle_instance_rows(instances);
    const triangle_row* first = rows.data() + rows[0].words[0];
    const triangle_row& submesh = first[get_define(triangles, "RT_INSTANCE_SUBMESH_ROW")];
    const triangle_row& record = first[get_define(triangles, "RT_INSTANCE_RECORD_ROW")];
    check(submesh.words[0] == 11 && submesh.words[1] == 22 && submesh.words[2] == 33 && submesh.words[3] == 44,
          "an instance says where its submesh starts");
    check(record.words[0] == 55 && record.words[2] == uint32_t(material_blend_mode::additive),
          "an instance's record holds its material slot and how its surface blends");
    check_eq(record.words[1] & get_define(triangles, "RT_INSTANCE_SIDES_MASK"), uint32_t(triangle_sides::back), "its sides");
    check((record.words[1] & get_define(triangles, "RT_INSTANCE_DECIDES")) != 0, "whether its material decides");
    check_eq(record.words[1] >> get_define(triangles, "RT_INSTANCE_MASK_SHIFT"), uint32_t(triangle_mask::shadowless), "its mask");
#else
    skip("the shader sources are not beside this build");
#endif
}

/// A grid of @p size x @p size squares in two submeshes, a hill so that its LODs keep more than two triangles.
auto make_hill_data(uint32_t size) -> mesh::load_data
{
    mesh::load_data data;
    data.vertex_format.begin(bgfx::RendererType::Noop)
        .add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float)
        .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
        .end();
    data.vertex_count = (size + 1) * (size + 1);
    data.vertex_data.assign(size_t(data.vertex_count) * data.vertex_format.getStride(), 0u);
    data.bbox.reset();
    for(uint32_t index = 0; index < data.vertex_count; ++index)
    {
        const float x = float(index % (size + 1)) / float(size);
        const float z = float(index / (size + 1)) / float(size);
        const float position[4] = {x * 10.0f, 2.0f * std::sin(x * 6.0f) * std::cos(z * 5.0f), z * 10.0f, 0.0f};
        const float uv[4] = {x, z, 0.0f, 0.0f};
        bgfx::vertexPack(position, false, bgfx::Attrib::Position, data.vertex_format, data.vertex_data.data(), index);
        bgfx::vertexPack(uv, false, bgfx::Attrib::TexCoord0, data.vertex_format, data.vertex_data.data(), index);
        data.bbox.add_point(math::vec3(position[0], position[1], position[2]));
    }
    for(uint32_t z = 0; z < size; ++z)
    {
        for(uint32_t x = 0; x < size; ++x)
        {
            const uint32_t a = z * (size + 1) + x;
            const uint32_t b = a + size + 1;
            for(const auto& corners : {std::array<uint32_t, 3>{a, b, a + 1}, std::array<uint32_t, 3>{a + 1, b, b + 1}})
            {
                data.triangle_data.emplace_back().indices = corners;
            }
        }
    }
    data.triangle_count = uint32_t(data.triangle_data.size());
    data.material_count = 1;
    // Two submeshes, the second a third of the hill.
    const uint32_t first_faces = data.triangle_count - data.triangle_count / 3;
    for(const auto& [face_start, face_count] : {std::pair<uint32_t, uint32_t>{0u, first_faces},
                                                std::pair<uint32_t, uint32_t>{first_faces, data.triangle_count - first_faces}})
    {
        auto& submesh = data.submeshes.emplace_back();
        submesh.data_group_id = 0;
        submesh.vertex_start = 0;
        submesh.vertex_count = data.vertex_count;
        submesh.face_start = int32_t(face_start);
        submesh.face_count = face_count;
        submesh.bbox = data.bbox;
    }
    return data;
}

auto get_position(mesh& source, uint32_t vertex) -> math::vec3
{
    float unpacked[4] = {};
    bgfx::vertexUnpack(unpacked, bgfx::Attrib::Position, source.get_vertex_format(), source.get_system_vb(), vertex);
    return {unpacked[0], unpacked[1], unpacked[2]};
}

/// A hill of @p size x @p size squares with its LODs.
void load_hill(uint32_t size, mesh& out)
{
    mesh::load_data data = make_hill_data(size);
    mesh::generate_lods_for_load_data(data, mesh::generate_default_lod_configs(data, 0.01f));
    require(!data.lods.empty(), "the hill has LODs");
    require(out.load_mesh(std::move(data), false), "the hill loads");
}

/// The corners of LOD @p lod of submesh @p index of @p source, as the mesh has them.
auto get_mesh_corners(mesh& source, uint32_t index, uint32_t lod) -> std::vector<math::vec3>
{
    const mesh::submesh* submesh = source.get_submesh(index, lod);
    std::vector<math::vec3> corners;
    for(size_t corner = 0; corner < size_t(submesh->face_count) * 3; ++corner)
    {
        const uint32_t vertex = source.get_system_ib(lod)[size_t(submesh->face_start) * 3 + corner];
        corners.push_back(get_position(source, vertex));
    }
    return corners;
}

/// How far the farthest of @p points lies from the triangles @p corners.
auto measure_by_brute_force(const std::vector<math::vec3>& points, const std::vector<math::vec3>& corners) -> float
{
    std::vector<uint32_t> indices(corners.size());
    std::iota(indices.begin(), indices.end(), 0u);
    float farthest = 0.0f;
    for(const math::vec3& point : points)
    {
        farthest = std::max(farthest, get_soup_distance(corners, indices, point));
    }
    return farthest;
}

void test_mesh_lods_are_packed()
{
    std::printf("test_mesh_lods_are_packed\n");
    mesh source;
    load_hill(48, source);
    const traced_mesh traced = build_traced_mesh(source);
    require(traced.submeshes.size() == 2 && traced.geometries.size() == 2, "each submesh of the hill is there");
    for(uint32_t index = 0; index < 2; ++index)
    {
        const auto& lods = traced.submeshes[index].lods;
        require(lods.size() > 2, "each has LODs");
        const std::vector<math::vec3> full_detail = get_mesh_corners(source, index, 0);
        uint32_t mesh_lod = 0;
        for(uint32_t lod = 0; lod < uint32_t(lods.size()); ++lod, ++mesh_lod)
        {
            const std::string name = "submesh " + std::to_string(index) + " LOD " + std::to_string(lod);
            // A LOD of the mesh in which the submesh takes no less room is not among them.
            while(source.get_submesh(index, mesh_lod)->face_count != lods[lod].triangle_count)
            {
                require(++mesh_lod < source.get_lod_count(), name + ": its triangles are those of a LOD of the mesh");
            }
            const std::vector<math::vec3> corners = get_mesh_corners(source, index, mesh_lod);
            const traced_geometry& geometry = traced.geometries[index][lod];
            const uint32_t vertex_count = geometry.extent.vertex_slots - geometry.extent.first_vertex_slot;
            std::vector<bool> is_vertex_used(vertex_count, false);
            uint32_t wrong_positions = 0;
            for(size_t corner = 0; corner < corners.size(); ++corner)
            {
                const uint32_t vertex = geometry.vertices[corner / 4].words[corner % 4];
                require(vertex < vertex_count, name + ": its indices are within its vertices");
                is_vertex_used[vertex] = true;
                math::vec3 packed(0.0f);
                std::memcpy(&packed,
                            &geometry.vertices[(size_t(geometry.extent.first_vertex_slot) + vertex) * triangle_rows::vertex],
                            sizeof(float) * 3);
                wrong_positions += packed == corners[corner] ? 0u : 1u;
            }
            check_eq(wrong_positions, 0, name + ": every corner is where the mesh has it");
            const auto unused = std::count(is_vertex_used.begin(), is_vertex_used.end(), false);
            check_eq(size_t(unused), 0, name + ": it packs only the vertices it uses");
            const float expected_error = measure_by_brute_force(full_detail, corners);
            std::printf("  %s: %u triangles, %u vertices, %llu bytes, error %.4f (brute force %.4f)\n",
                        name.c_str(),
                        lods[lod].triangle_count,
                        vertex_count,
                        (unsigned long long)lods[lod].extent.get_bytes().get_total(),
                        double(lods[lod].error),
                        double(expected_error));
            const float previous_error = lod > 0 ? lods[lod - 1].error : 0.0f;
            check(std::abs(lods[lod].error - std::max(expected_error, previous_error)) < 1e-4f,
                  name + ": its error is how far the farthest vertex of the full detail lies from it");
            check(lod == 0 || lods[lod].extent.get_bytes().get_total() < lods[lod - 1].extent.get_bytes().get_total(),
                  name + ": it takes less than the LOD before it");
            for(const math::vec3& corner : corners)
            {
                require(traced.submeshes[index].bounds.contains_point(corner), name + ": its submesh's bounds hold it");
            }
        }
        check(lods.front().error == 0.0f && lods.back().error > 0.0f, "the full detail has no error, the coarsest LOD one");
    }
}

void test_skinned_mesh_packs_nothing()
{
    std::printf("test_skinned_mesh_packs_nothing\n");
    mesh::load_data data = make_hill_data(4);
    data.submeshes.front().skinned = true;
    mesh source;
    require(source.load_mesh(std::move(data), false), "the hill with a skinned submesh loads");
    const traced_mesh traced = build_traced_mesh(source);
    require(traced.submeshes.size() == 2, "a skinned submesh keeps its place");
    check(traced.submeshes[0].lods.empty() && traced.submeshes[1].lods.size() == 1, "without a LOD, beside one that has its own");
}

/// The rows of LOD @p lod of submesh @p index as @p source gives them; empty when it does not.
auto read_rows(const traced_mesh& source, uint32_t index, uint32_t lod) -> traced_geometry
{
    traced_geometry read;
    read.extent = source.submeshes[index].lods[lod].extent;
    read.trees.resize(read.extent.tree_rows);
    read.vertices.resize(size_t(read.extent.vertex_slots) * triangle_rows::vertex);
    return read_traced_geometry(source, index, lod, read.trees, read.vertices) ? read : traced_geometry{};
}

auto are_rows_same(const std::vector<triangle_row>& a, const std::vector<triangle_row>& b) -> bool
{
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(triangle_row)) == 0;
}

/// Checks that @p read holds what @p written holds.
void check_same_mesh(const traced_mesh& read, const traced_mesh& written, const std::string& name)
{
    require(read.submeshes.size() == written.submeshes.size(), name + ": its submeshes are all there");
    uint32_t wrong_lods = 0;
    uint32_t wrong_rows = 0;
    for(uint32_t index = 0; index < uint32_t(written.submeshes.size()); ++index)
    {
        const auto& lods = written.submeshes[index].lods;
        require(read.submeshes[index].lods.size() == lods.size(), name + ": every LOD is there");
        for(uint32_t lod = 0; lod < uint32_t(lods.size()); ++lod)
        {
            const traced_lod& a = read.submeshes[index].lods[lod];
            wrong_lods += a.error == lods[lod].error && a.triangle_count == lods[lod].triangle_count ? 0u : 1u;
            const traced_geometry rows = read_rows(read, index, lod);
            const traced_geometry& expected = written.geometries[index][lod];
            wrong_rows += are_rows_same(rows.trees, expected.trees) && are_rows_same(rows.vertices, expected.vertices) ? 0u : 1u;
        }
    }
    check_eq(wrong_lods, 0, name + ": the LODs say what was written");
    check_eq(wrong_rows, 0, name + ": the rows are those written");
}

void test_mesh_files()
{
    std::printf("test_mesh_files\n");
    mesh source;
    load_hill(16, source);
    const traced_mesh built = build_traced_mesh(source);
    const fs::path folder = temp_path("world_triangles");
    fs::error_code ec;
    fs::create_directories(folder, ec);
    const fs::path file = folder / get_traced_mesh_file("rock.fbx.asset");
    fs::remove(file, ec);
    check(file.filename() == "rock.fbx.asset.path_trace", "a mesh's file lies beside its compiled one");
    check(!read_traced_mesh_file(file, "a"), "a missing file gives nothing");
    check(write_traced_mesh_file(file, "a", built), "a mesh is written");
    {
        const auto read = read_traced_mesh_file(file, "a");
        require(read.has_value() && !read->file.empty() && read->geometries.empty(), "a written file is read as it is asked for");
        check_same_mesh(*read, built, "a file");
        check(!read_traced_mesh_file(file, "b"), "the file of another mesh gives nothing");
        uint64_t coarsest_end = 0;
        uint64_t finer_start = std::numeric_limits<uint64_t>::max();
        for(const traced_submesh& submesh : read->submeshes)
        {
            coarsest_end = std::max(coarsest_end, submesh.lods.back().file_offset);
            finer_start = std::min(finer_start, submesh.lods[submesh.lods.size() - 2].file_offset);
        }
        check(coarsest_end < finer_start, "the coarsest LOD of every submesh comes before the finer ones");
        // Another mesh takes the file's place, as a new import does.
        mesh other;
        load_hill(12, other);
        check(write_traced_mesh_file(file, "c", build_traced_mesh(other)), "a file that is in use is replaced");
        check(read_rows(*read, 0, 0).trees.empty(), "a mesh whose file was replaced does not take the new one's rows");
        remove_damaged_file(*read);
        check(fs::exists(file, ec), "nor has it removed as damaged");
    }
    const uintmax_t size = fs::file_size(file, ec);
    {
        const auto open = read_traced_mesh_file(file, "c");
        require(open.has_value(), "the file that took its place is read");
        fs::resize_file(file, size - 1, ec);
        const bool is_first_last = open->submeshes[0].lods[0].file_offset > open->submeshes[1].lods[0].file_offset;
        check(!ec && read_rows(*open, is_first_last ? 0u : 1u, 0).trees.empty(), "rows cut off while the file is open are not given");
        check(!read_rows(*open, 0, uint32_t(open->submeshes[0].lods.size() - 1)).trees.empty(), "those before the cut still are");
        const fs::path moved = temp_path("world_triangles_moved");
        fs::remove_all(moved, ec);
        fs::rename(folder, moved, ec);
        check(!ec, "the folder of a mesh in use can be renamed");
        fs::rename(moved, folder, ec);
    }
    check(!read_traced_mesh_file(file, "c"), "a file cut short gives nothing");
    fs::resize_file(file, 10, ec);
    check(!ec && !read_traced_mesh_file(file, "c"), "nor does one cut within its start");
    check(write_traced_mesh_file(file, "a", built), "a damaged file is written anew");
    const auto damaged = read_traced_mesh_file(file, "a");
    require(damaged.has_value(), "and read");
    remove_damaged_file(*damaged);
    check(!fs::exists(file, ec), "a file that is found damaged later is removed");

    const traced_mesh first = load_or_build_traced_mesh(source, file);
    check(!first.file.empty(), "a mesh that was built is read from the file written for it");
    check_same_mesh(first, built, "a mesh built and written");
    const auto written_time = fs::last_write_time(file, ec);
    check_same_mesh(load_or_build_traced_mesh(source, file), built, "a mesh read again");
    check(fs::last_write_time(file, ec) == written_time, "a file that holds the mesh is not written again");
    const traced_mesh kept = load_or_build_traced_mesh(source, {});
    check(kept.file.empty(), "without a file a mesh stays in memory");
    check_same_mesh(kept, built, "a mesh in memory");
}

/// A submesh of @p lod_count LODs, the full detail of @p size rows and slots, each further one a quarter of the one before,
/// with errors of 0, 1, 2, 4, ... Its bounds are as large as its errors' unit.
auto make_submesh(uint32_t size, uint32_t lod_count) -> traced_submesh
{
    traced_submesh made;
    made.bounds = math::bbox(math::vec3(0.0f), math::vec3(1.0f));
    for(uint32_t lod = 0; lod < lod_count; ++lod)
    {
        traced_lod& added = made.lods.emplace_back();
        added.error = lod > 0 ? float(1u << (lod - 1)) : 0.0f;
        added.extent.tree_rows = std::max(size, 1u);
        added.extent.vertex_slots = std::max(size, 1u);
        size /= 4;
    }
    return made;
}

/// Room for @p tree_rows rows of trees and @p vertex_slots slots of vertices.
auto make_room(uint64_t tree_rows, uint64_t vertex_slots) -> triangle_bytes
{
    return {tree_rows * sizeof(triangle_row), vertex_slots * triangle_rows::vertex * sizeof(triangle_row)};
}

auto get_chosen_bytes(const std::vector<detail_demand>& demands, const std::vector<uint32_t>& lods) -> triangle_bytes
{
    triangle_bytes sum;
    for(size_t index = 0; index < demands.size(); ++index)
    {
        sum += get_resident_bytes(*demands[index].submesh, lods[index]);
    }
    return sum;
}

void test_errors_show_by_distance_and_scale()
{
    std::printf("test_errors_show_by_distance_and_scale\n");
    const math::bbox box(math::vec3(-1.0f), math::vec3(1.0f));
    const math::mat4 there = glm::translate(math::mat4(1.0f), math::vec3(0.0f, 0.0f, 11.0f));
    const math::vec3 view(0.0f);
    check(std::abs(get_shown_unit(box, there, view) - 0.1f) < 1e-6f, "a metre shows as large as the nearest point of its bounds has it");
    const math::mat4 stretched = glm::scale(glm::translate(math::mat4(1.0f), math::vec3(0.0f, 0.0f, 11.0f)), math::vec3(-3.0f, 1.0f, 1.0f));
    check(std::abs(get_shown_unit(box, stretched, view) - 0.3f) < 1e-6f, "scaled by its largest axis, mirrored or not");
    const float inside = get_shown_unit(box, math::mat4(1.0f), view);
    check(std::isfinite(inside) && inside >= get_shown_unit(box, there, view), "and from within its bounds no more than up close");
    const traced_submesh submesh = make_submesh(64, 4);
    const traced_submesh untraced;
    constexpr uint32_t out = triangle_lod_left_out;
    check(get_shown_error({&submesh, 2.0f}, 0) == 0.0f && get_shown_error({&submesh, 2.0f}, 2) == 4.0f, "an error shows by its unit");
    check(std::isinf(get_shown_error({&submesh, 2.0f}, out)) && get_shown_error({&untraced, 2.0f}, out) == 0.0f,
          "a submesh left out shows an infinite one, unless rays do not meet it");

    using lods = std::vector<uint32_t>;
    const std::vector<detail_demand> demands = {{&submesh, 8.0f}, {&submesh, 1.0f}, {&submesh, 0.25f}, {&untraced, 9.0f}};
    check(!shows_better(demands, lods{3, 2, 1, out}, lods{3, 2, 1, out}), "the same choice shows nothing better");
    check(shows_better(demands, lods{3, 3, 0, out}, lods{3, 0, 3, out}), "one submesh's gain at another's small loss does, whatever stays bad");
    check(!shows_better(demands, lods{3, 0, 3, out}, lods{3, 3, 0, out}), "the way back does not");
    const std::vector<detail_demand> alike = {{&submesh, 1.0f}, {&submesh, 0.9f}};
    check(!shows_better(alike, lods{3, 2}, lods{2, 3}), "a gain of less than a quarter does not");
    check(shows_better(demands, lods{0, 0, out, out}, lods{0, 1, 3, out}), "what was left out coming in does");
    traced_submesh flat = make_submesh(64, 2);
    flat.lods[1].error = 0.0f;
    const std::vector<detail_demand> flats = {{&flat, 1.0f}, {&flat, 2.0f}};
    check(!shows_better(flats, lods{0, 1}, lods{1, 0}), "a change where nothing showed an error does not");
}

void test_detail_is_chosen_where_it_shows()
{
    std::printf("test_detail_is_chosen_where_it_shows\n");
    using chosen = std::vector<uint32_t>;
    constexpr uint32_t out = triangle_lod_left_out;
    const traced_submesh whole = make_submesh(800, 3);
    const traced_submesh half = make_submesh(400, 3);
    const traced_submesh single = make_submesh(800, 1);
    const traced_submesh untraced;
    const triangle_bytes tight = make_room(1100, 1100);
    const triangle_bytes roomy = make_room(2000, 2000);
    const std::vector<detail_demand> pair = {{&whole, 1.0f}, {&whole, 5.0f}};
    check(choose_triangle_detail(pair, roomy, 0.0f) == chosen{0, 0}, "submeshes that all fit keep their full detail");
    check(choose_triangle_detail({}, tight, 0.0f).empty(), "no submeshes need no choice");
    check(choose_triangle_detail(pair, tight, 0.0f) == chosen{1, 0}, "the one whose loss shows less gives up detail");
    check(choose_triangle_detail(pair, make_room(1099, 1100), 0.0f) == chosen{2, 0}, "and all of it when the coarsest LODs beside the finer ones leave no room");
    const std::vector<detail_demand> even = {{&whole, 2.0f}, {&whole, 2.0f}};
    check(choose_triangle_detail(even, tight, 0.0f) == chosen{0, 1}, "of two that show alike the one that came first keeps its detail");
    const std::vector<detail_demand> plain = {{&single, 1.0f}, {&single, 5.0f}};
    check(choose_triangle_detail(plain, tight, 0.0f) == chosen{out, 0}, "without LODs the one that shows smaller is left out");
    const std::vector<detail_demand> with_untraced = {{&untraced, 9.0f}, {&half, 1.0f}};
    check(choose_triangle_detail(with_untraced, tight, 0.0f) == chosen{out, 0}, "one that rays do not meet is left out");
    check(choose_triangle_detail(with_untraced, make_room(200, 200), 0.0f) == chosen{out, 1}, "also when not all fits");
    check(choose_triangle_detail(pair, roomy, 1.5f) == chosen{1, 0}, "an error that shows less than wanted stays");
    check(choose_triangle_detail(pair, roomy, 20.0f) == chosen{2, 2}, "and so do all of them for a large one");
    traced_submesh flat = make_submesh(400, 3);
    flat.lods[1].error = 0.0f;
    flat.lods[2].error = 0.0f;
    const std::vector<detail_demand> flats = {{&flat, 1.0f}, {&single, 9.0f}};
    check(choose_triangle_detail(flats, roomy, 0.0f) == chosen{0, 0}, "a wanted error of 0 is the full detail of a flat submesh too");
    check(choose_triangle_detail(flats, make_room(1225, 1225), 0.0f) == chosen{0, 0} &&
              choose_triangle_detail(flats, make_room(950, 950), 0.0f) == chosen{1, 0},
          "or as much of it as fits");
    check(choose_triangle_detail(flats, roomy, 0.1f) == chosen{2, 0}, "any other takes the coarsest LOD without an error");
    traced_submesh deep = make_submesh(400, 2);
    deep.lods[0].extent.tree_rows = 2700;
    deep.lods[1].extent.tree_rows = 600;
    const std::vector<detail_demand> trees = {{&deep, 2.0f}, {&deep, 1.0f}};
    check(choose_triangle_detail(trees, make_room(3900, 9000), 0.0f) == chosen{0, 1}, "one full buffer limits what the other still has room for");
    check(choose_triangle_detail(pair, {}, 0.0f) == chosen{out, out}, "a device without storage buffers holds nothing");
}

/// The largest error @p demands show at the LODs @p lods.
auto get_largest_error(const std::vector<detail_demand>& demands, const std::vector<uint32_t>& lods) -> float
{
    float largest = 0.0f;
    for(size_t index = 0; index < demands.size(); ++index)
    {
        largest = std::max(largest, get_shown_error(demands[index], lods[index]));
    }
    return largest;
}

void test_choices_stay_within_their_room()
{
    std::printf("test_choices_stay_within_their_room\n");
    std::mt19937 random(11u);
    uint32_t over_room = 0;
    uint32_t wasted = 0;
    uint32_t left_out_early = 0;
    uint32_t worse_with_more = 0;
    uint32_t simplified = 0;
    uint32_t left_out = 0;
    for(uint32_t round = 0; round < 2000; ++round)
    {
        std::vector<traced_submesh> submeshes(1 + random() % 12);
        std::vector<detail_demand> demands;
        for(traced_submesh& submesh : submeshes)
        {
            submesh = make_submesh(1 + random() % 10000, 1 + random() % 5);
            demands.push_back({&submesh, float(1 + random() % 64) / 8.0f});
        }
        const uint64_t tree_rows = 1 + random() % 20000;
        const uint64_t vertex_slots = 1 + random() % 20000;
        const triangle_bytes room = make_room(tree_rows, vertex_slots);
        const auto chosen = choose_triangle_detail(demands, room, 0.0f);
        const triangle_bytes used = get_chosen_bytes(demands, chosen);
        over_room += room.holds(used) ? 0u : 1u;
        const bool has_left_out = std::count(chosen.begin(), chosen.end(), triangle_lod_left_out) > 0;
        triangle_bytes coarsest;
        for(size_t index = 0; index < demands.size(); ++index)
        {
            const auto& lods = submeshes[index].lods;
            coarsest += lods.back().extent.get_bytes();
            const uint32_t lod = chosen[index];
            simplified += lod != triangle_lod_left_out && lod > 0 ? 1u : 0u;
            left_out += lod == triangle_lod_left_out ? 1u : 0u;
            if(lod != triangle_lod_left_out && lod > 0)
            {
                triangle_bytes more = used;
                more -= get_resident_bytes(submeshes[index], lod);
                more += get_resident_bytes(submeshes[index], lod - 1);
                wasted += room.holds(more) ? 1u : 0u;
            }
        }
        left_out_early += has_left_out && room.holds(coarsest) ? 1u : 0u;
        const auto with_more = choose_triangle_detail(demands, make_room(tree_rows * 3 / 2, vertex_slots * 3 / 2), 0.0f);
        worse_with_more += get_largest_error(demands, with_more) > get_largest_error(demands, chosen) ? 1u : 0u;
    }
    std::printf("  2000 scenes: %u submeshes simplified, %u left out\n", simplified, left_out);
    check(simplified > 500 && left_out > 500, "the scenes meaningfully pass their room");
    check_eq(over_room, 0, "no choice passes its room");
    check_eq(wasted, 0, "no submesh that gave detail up had the room for its next finer LOD");
    check_eq(left_out_early, 0, "nothing is left out while the coarsest LODs fit");
    check_eq(worse_with_more, 0, "more room never shows a larger error");
}

void test_ranges_never_overlap()
{
    std::printf("test_ranges_never_overlap\n");
    std::mt19937 random(31u);
    constexpr uint32_t count = 5003;
    free_ranges ranges(count);
    check_eq(ranges.get_count(), count, "it has the units it was made with");
    std::vector<std::pair<uint32_t, uint32_t>> held;
    std::vector<bool> is_taken(count, false);
    // Marks a run and counts the units that were already so, or lie past the end.
    const auto mark = [&](uint32_t first, uint32_t size, bool value)
    {
        uint32_t wrong = 0;
        for(uint32_t unit = first; unit < first + size; ++unit)
        {
            const bool is_wrong = unit >= count || is_taken[unit] == value;
            wrong += is_wrong ? 1u : 0u;
            if(!is_wrong)
            {
                is_taken[unit] = value;
            }
        }
        return wrong;
    };
    const auto has_gap = [&](uint32_t size)
    {
        uint32_t run = 0;
        return std::any_of(is_taken.begin(),
                           is_taken.end(),
                           [&](bool value)
                           {
                               run = value ? 0u : run + 1u;
                               return run >= size;
                           });
    };
    uint32_t wrong_units = 0;
    uint32_t wrong_used = 0;
    uint32_t refused = 0;
    uint32_t wrongly_answered = 0;
    for(uint32_t round = 0; round < 4000; ++round)
    {
        if(!held.empty() && random() % 5 < 2)
        {
            std::swap(held[random() % held.size()], held.back());
            const auto [first, size] = held.back();
            held.pop_back();
            ranges.free(first, size);
            wrong_units += mark(first, size, false);
        }
        else
        {
            const uint32_t size = 1 + random() % 300;
            const bool is_possible = has_gap(size);
            const bool answer = ranges.has_gap(size);
            const auto first = ranges.allocate(size);
            refused += first ? 0u : 1u;
            wrongly_answered += answer == is_possible ? 0u : 1u;
            wrongly_answered += first.has_value() == is_possible ? 0u : 1u;
            if(first)
            {
                held.emplace_back(*first, size);
                wrong_units += mark(*first, size, true);
            }
        }
        wrong_used += ranges.get_used() == uint32_t(std::count(is_taken.begin(), is_taken.end(), true)) ? 0u : 1u;
    }
    std::printf("  4000 changes, %zu held at the end, %u refused\n", held.size(), refused);
    check(refused > 100, "it meaningfully runs full");
    check_eq(wrong_units, 0, "nothing handed out overlaps or lies outside");
    check_eq(wrongly_answered, 0, "a run is found exactly when there is a gap for it");
    check_eq(wrong_used, 0, "it says how many units are taken");
    free_ranges fresh(count);
    uint32_t left = count;
    bool is_all_given = true;
    while(left > 0)
    {
        const uint32_t size = std::min(left, uint32_t(1 + random() % 300));
        is_all_given = is_all_given && fresh.allocate(size).has_value();
        left -= size;
    }
    check(is_all_given && !fresh.allocate(1), "a fresh one gives all of its units, in runs of any size, and no more");
}

void test_fewest_units_move_for_a_gap()
{
    std::printf("test_fewest_units_move_for_a_gap\n");
    std::mt19937 random(3u);
    uint32_t too_small = 0;
    uint32_t not_cheapest = 0;
    uint32_t with_moves = 0;
    uint32_t misplaced = 0;
    for(uint32_t round = 0; round < 5000; ++round)
    {
        std::vector<run_move> runs;
        std::vector<uint32_t> gaps;
        uint32_t end = 0;
        const uint32_t run_count = random() % 9;
        for(uint32_t index = 0; index <= run_count; ++index)
        {
            gaps.push_back(random() % 3 == 0 ? 0u : random() % 20);
            end += gaps.back();
            if(index < run_count)
            {
                runs.push_back({end, end, uint32_t(1 + random() % 30)});
                end += runs.back().count;
            }
        }
        const uint32_t free_units = std::accumulate(gaps.begin(), gaps.end(), 0u);
        if(free_units == 0)
        {
            continue;
        }
        const uint32_t needed = 1 + random() % free_units;
        const auto sum_gaps = [&](size_t first, size_t last)
        {
            return std::accumulate(gaps.begin() + ptrdiff_t(first), gaps.begin() + ptrdiff_t(last) + 1, 0u);
        };
        const auto sum_runs = [&](size_t first, size_t last)
        {
            uint32_t units = 0;
            for(size_t index = first; index < last; ++index)
            {
                units += runs[index].count;
            }
            return units;
        };
        uint32_t fewest = std::numeric_limits<uint32_t>::max();
        for(size_t first = 0; first < gaps.size(); ++first)
        {
            for(size_t last = first; last < gaps.size(); ++last)
            {
                fewest = sum_gaps(first, last) >= needed ? std::min(fewest, sum_runs(first, last)) : fewest;
            }
        }
        free_ranges ranges(end);
        // Every run with the gap before it, and then the gaps go back.
        std::vector<uint32_t> firsts(runs.size());
        std::vector<uint32_t> gap_firsts(runs.size());
        std::vector<taken_run> taken;
        for(size_t index = 0; index < runs.size(); ++index)
        {
            gap_firsts[index] = gaps[index] > 0 ? *ranges.allocate(gaps[index]) : 0;
            firsts[index] = *ranges.allocate(runs[index].count);
            taken.push_back({&firsts[index], runs[index].count});
            misplaced += firsts[index] == runs[index].from ? 0u : 1u;
        }
        for(size_t index = 0; index < runs.size(); ++index)
        {
            if(gaps[index] > 0)
            {
                ranges.free(gap_firsts[index], gaps[index]);
            }
        }
        std::shuffle(taken.begin(), taken.end(), random);
        uint32_t moved = 0;
        for(const run_move& move : ranges.make_gap(taken, needed, std::numeric_limits<uint32_t>::max()))
        {
            moved += move.count;
        }
        too_small += ranges.has_gap(needed) ? 0u : 1u;
        not_cheapest += moved != fewest ? 1u : 0u;
        with_moves += moved > 0 ? 1u : 0u;
    }
    check_eq(misplaced, 0, "the runs lie as the test means them to");
    check(with_moves > 1000, "the gaps are meaningfully too small");
    check_eq(too_small, 0, "there is a gap of the size that is needed");
    check_eq(not_cheapest, 0, "no other stretch moves fewer, and none moves when there is a gap already");
}

void test_pool_size_follows_the_scene()
{
    std::printf("test_pool_size_follows_the_scene\n");
    constexpr uint64_t mib = 1024 * 1024;
    const triangle_budget device{2048 * mib, 4000 * mib};
    const triangle_bytes sponza{285 * mib, 207 * mib};
    const triangle_bytes size = get_pool_size(sponza, device, {});
    check(size.holds(sponza) && size.get_total() < sponza.get_total() * 3 / 2, "a pool holds its scene and some spare");
    check(size.trees % sizeof(triangle_row) == 0 && size.vertices % (triangle_rows::vertex * sizeof(triangle_row)) == 0, "in whole rows and slots");
    check(needs_other_pool({}, sponza, device) && !needs_other_pool(size, sponza, device), "a scene without a pool needs one, and that one does");
    check(!needs_other_pool(size, {290 * mib, 210 * mib}, device), "so it does when the scene grows into the spare");
    const triangle_bytes larger{400 * mib, 300 * mib};
    check(needs_other_pool(size, larger, device) && get_pool_size(larger, device, size).trees >= size.trees * 2,
          "a scene that outgrows it needs one of twice the size");
    check(!needs_other_pool(size, {100 * mib, 80 * mib}, device) && needs_other_pool(size, {30 * mib, 20 * mib}, device),
          "a smaller scene keeps it, a far smaller one does not");
    check(needs_other_pool({}, {}, device) && !needs_other_pool(size, {}, device), "an empty scene keeps the pool there is");

    const triangle_bytes giant{9000 * mib, 3000 * mib};
    const triangle_bytes most = get_pool_size(giant, device, {});
    check(device.holds(most) && most.get_total() > device.total_bytes * 3 / 4, "a giant scene gets nearly all the budget");
    check(!needs_other_pool(most, giant, device), "and does not ask for another pool");
    check(!needs_other_pool(most, giant, {2048 * mib, 3800 * mib}), "also when the budget falls a little");
    check(needs_other_pool(most, giant, {2048 * mib, 2000 * mib}), "but when it falls a lot");
    const triangle_budget tight{2048 * mib, 1143 * mib};
    const triangle_bytes first = get_pool_size({400 * mib, 288 * mib}, tight, {});
    const triangle_bytes grown{510 * mib, 370 * mib};
    check(!first.holds(grown) && needs_other_pool(first, grown, tight) && get_pool_size(grown, tight, first).holds(grown),
          "a scene that grew gets a pool that holds it whenever there is one, however little larger");
    const triangle_bytes lopsided{1800 * mib, 1300 * mib};
    check(get_pool_size(lopsided, {2048 * mib, 3600 * mib}, {}).holds(lopsided), "a scene that just fits is held whole, whichever buffer is near its limit");
    const triangle_budget narrow{100 * mib, 4000 * mib};
    const triangle_bytes narrowed = get_pool_size(sponza, narrow, {});
    check(narrow.holds(narrowed) && !needs_other_pool(narrowed, sponza, narrow), "no buffer is larger than the device allows");
    const triangle_bytes room = get_choice_room(most, giant);
    check(room.trees < most.trees && room.vertices < most.vertices && most.holds(room), "a scene that does not fit leaves some of its pool free");
    check(get_choice_room(size, sponza).holds(size), "one that fits may take all of it");

    std::mt19937 random(5u);
    uint32_t flips = 0;
    uint32_t past_budget = 0;
    uint32_t cut_short = 0;
    for(uint32_t round = 0; round < 5000; ++round)
    {
        const auto draw = [&]()
        {
            // Whole rows and slots, as every scene takes.
            return make_room(uint64_t(random()) / 16 * (random() % 4), uint64_t(random()) / 48 * (random() % 4));
        };
        const triangle_budget budget{mib + uint64_t(random()), 2 * mib + uint64_t(random()) * 2};
        const triangle_bytes full = draw();
        const triangle_bytes made = get_pool_size(full, budget, get_pool_size(draw(), budget, {}));
        past_budget += budget.holds(made) ? 0u : 1u;
        const uint64_t allowed = budget.total_bytes - budget.total_bytes / 8;
        const bool is_possible = full.trees <= budget.buffer_bytes && full.vertices <= budget.buffer_bytes && full.get_total() <= allowed;
        cut_short += is_possible && !made.holds(full) ? 1u : 0u;
        flips += needs_other_pool(made, full, budget) && made.get_total() / 4 <= get_pool_size(full, budget, made).get_total() ? 1u : 0u;
    }
    check_eq(past_budget, 0, "no pool is past its budget");
    check_eq(cut_short, 0, "every scene that can be held whole is");
    check_eq(flips, 0, "a pool of the size a scene gets never asks for another one at once");

    triangle_bytes pool;
    uint32_t pools = 0;
    for(uint64_t wave = 0; wave <= 50; ++wave)
    {
        const triangle_bytes arrived{sponza.trees * wave / 50, sponza.vertices * wave / 50};
        if(needs_other_pool(pool, arrived, device))
        {
            pool = get_pool_size(arrived, device, pool);
            ++pools;
        }
    }
    std::printf("  a scene of 492 MiB that comes in 50 waves gets %u pools, the last one of %llu MiB\n",
                pools,
                (unsigned long long)(pool.get_total() / mib));
    check(pool.holds(sponza) && pools <= 8, "a scene that comes bit by bit gets few pools on the way");
}

/// A mesh of @p submesh_count submeshes with up to four LODs each, sizes drawn from @p random; the last submesh has none.
auto make_streamed_mesh(std::mt19937& random, uint32_t submesh_count) -> std::shared_ptr<const traced_mesh>
{
    auto made = std::make_shared<traced_mesh>();
    for(uint32_t index = 0; index < submesh_count; ++index)
    {
        traced_submesh& submesh = made->submeshes.emplace_back();
        uint32_t size = 40 + random() % 400;
        const uint32_t lod_count = index + 1 == submesh_count ? 0 : 1 + random() % 4;
        for(uint32_t lod = 0; lod < lod_count; ++lod)
        {
            traced_lod& added = submesh.lods.emplace_back();
            added.extent.tree_rows = size + random() % 8;
            added.extent.vertex_slots = size / 2 + 1;
            size /= 2;
        }
    }
    return made;
}

/// Rows for @p request whose bytes tell them from those of every other LOD.
auto make_marked_rows(const lod_request& request) -> triangle_rows_backing
{
    const triangle_bytes bytes = request.get_extent().get_bytes();
    const auto mark = uint8_t(std::hash<const void*>()(request.mesh.get()) / 64 * 31 + request.submesh * 7 + request.lod + 1);
    return {std::make_shared<std::vector<uint8_t>>(size_t(bytes.trees), mark),
            std::make_shared<std::vector<uint8_t>>(size_t(bytes.vertices), uint8_t(mark ^ 0x5a))};
}

/// A pool in plain memory behind a triangle_residency, whose reads take as long as the test likes. As on the GPU, all uploads
/// of a frame land before its moves.
struct streamed_scene
{
    static constexpr uint64_t row_bytes = sizeof(triangle_row);
    static constexpr uint64_t slot_bytes = triangle_rows::vertex * row_bytes;
    static constexpr uint64_t max_ahead = 60000;
    static constexpr uint64_t max_upload = 20000;
    static constexpr uint64_t max_move = 30000;

    triangle_residency residency;
    std::vector<uint8_t> trees;
    std::vector<uint8_t> vertices;
    std::vector<std::shared_ptr<resident_mesh>> meshes;
    std::vector<lod_request> reading;
    uint32_t requests = 0;
    /// The LODs that came to be wanted.
    uint32_t wishes = 0;
    uint32_t moves = 0;
    uint64_t moved_bytes = 0;
    uint32_t over_ahead = 0;
    uint32_t over_upload = 0;
    uint32_t over_move = 0;
    uint32_t upward_moves = 0;
    /// How often a submesh that was traced was not any more, though it is still wanted: over a frame, or a change of what is.
    uint32_t vanished = 0;

    explicit streamed_scene(const triangle_bytes& capacity)
        : trees(size_t(capacity.trees))
        , vertices(size_t(capacity.vertices))
    {
        residency.reset(capacity);
    }

    /// One frame, in which each read ends with a chance of one in @p slowness; one in @p damage of those gives no rows.
    void run_frame(std::mt19937& random, uint32_t slowness, uint32_t damage)
    {
        const uint32_t untraced = count_untraced();
        read_some(random, slowness, damage);
        uint64_t uploaded = 0;
        uint32_t uploads = 0;
        residency.place_rows(max_upload,
                             [&](const triangle_place& place, const triangle_rows_backing& rows)
                             {
                                 std::copy(rows.trees->begin(), rows.trees->end(), trees.begin() + ptrdiff_t(place.tree_row * row_bytes));
                                 std::copy(rows.vertices->begin(), rows.vertices->end(), vertices.begin() + ptrdiff_t(place.vertex_slot * slot_bytes));
                                 uploaded += rows.trees->size() + rows.vertices->size();
                                 ++uploads;
                             });
        over_upload += uploads > 1 && uploaded > max_upload ? 1u : 0u;
        make_moves();
        vanished += count_untraced() > untraced ? 1u : 0u;
    }

    void read_some(std::mt19937& random, uint32_t slowness, uint32_t damage)
    {
        for(lod_request& request : residency.take_requests(max_ahead))
        {
            reading.push_back(std::move(request));
            ++requests;
        }
        uint64_t ahead = 0;
        for(const lod_request& request : reading)
        {
            ahead += request.get_extent().get_bytes().get_total();
        }
        over_ahead += ahead > max_ahead && reading.size() > 1 ? 1u : 0u;
        for(size_t index = 0; index < reading.size();)
        {
            if(random() % slowness != 0)
            {
                ++index;
                continue;
            }
            const bool is_damaged = damage > 0 && random() % damage == 0;
            residency.add_rows({reading[index], is_damaged ? triangle_rows_backing{} : make_marked_rows(reading[index])});
            reading.erase(reading.begin() + ptrdiff_t(index));
        }
    }

    void make_moves()
    {
        uint64_t bytes = 0;
        const std::vector<triangle_move> made = residency.close_gaps(max_move);
        for(const triangle_move& move : made)
        {
            uint8_t* rows = move.buffer == triangle_move::buffer_kind::trees ? trees.data() : vertices.data();
            std::memmove(rows + move.to_row * row_bytes, rows + move.from_row * row_bytes, size_t(move.get_bytes()));
            upward_moves += move.to_row >= move.from_row ? 1u : 0u;
            bytes += move.get_bytes();
        }
        over_move += made.size() > 2 && bytes > 2 * max_move ? 1u : 0u;
        moves += uint32_t(made.size());
        moved_bytes += bytes;
    }

    /// The submeshes that are wanted and not traced.
    auto count_untraced() const -> uint32_t
    {
        uint32_t untraced = 0;
        for(const auto& mesh : meshes)
        {
            for(const resident_submesh& submesh : mesh->submeshes)
            {
                untraced += submesh.is_missing() ? 1u : 0u;
            }
        }
        return untraced;
    }

    /// The LODs whose rows in the pool are not theirs.
    auto count_wrong_rows() const -> uint32_t
    {
        uint32_t wrong = 0;
        for(const auto& mesh : meshes)
        {
            for(uint32_t index = 0; index < uint32_t(mesh->submeshes.size()); ++index)
            {
                for(const resident_lod* slot : {&mesh->submeshes[index].coarsest, &mesh->submeshes[index].finer})
                {
                    wrong += slot->held == triangle_lod_left_out || has_rows({mesh, index, slot->held}, slot->place) ? 0u : 1u;
                }
            }
        }
        return wrong;
    }

    /// Whether the rows at @p place are those of @p request.
    auto has_rows(const lod_request& request, const triangle_place& place) const -> bool
    {
        const triangle_rows_backing rows = make_marked_rows(request);
        return std::equal(rows.trees->begin(), rows.trees->end(), trees.begin() + ptrdiff_t(place.tree_row * row_bytes)) &&
               std::equal(rows.vertices->begin(), rows.vertices->end(), vertices.begin() + ptrdiff_t(place.vertex_slot * slot_bytes));
    }

    auto count_not_held() const -> uint32_t
    {
        uint32_t missing = 0;
        for(const auto& mesh : meshes)
        {
            for(const resident_submesh& submesh : mesh->submeshes)
            {
                missing += submesh.coarsest.held == submesh.coarsest.wanted ? 0u : 1u;
                missing += submesh.finer.held == submesh.finer.wanted ? 0u : 1u;
            }
        }
        return missing;
    }

    /// Wants a random LOD of every submesh with a chance of one in @p chance, as far as all that is wanted takes no more than
    /// @p room.
    void want_some(std::mt19937& random, uint32_t chance, const triangle_bytes& room)
    {
        triangle_bytes wanted;
        for(const auto& mesh : meshes)
        {
            for(uint32_t index = 0; index < uint32_t(mesh->submeshes.size()); ++index)
            {
                const auto& lods = mesh->traced->submeshes[index].lods;
                const resident_submesh before = mesh->submeshes[index];
                uint32_t lod = before.get_wanted_lod();
                if(!lods.empty() && random() % chance == 0)
                {
                    lod = random() % 6 == 0 ? triangle_lod_left_out : random() % uint32_t(lods.size());
                }
                triangle_bytes sum = wanted;
                sum += get_resident_bytes(mesh->traced->submeshes[index], lod);
                lod = room.holds(sum) ? lod : triangle_lod_left_out;
                wanted = room.holds(sum) ? sum : wanted;
                residency.want(*mesh, index, lod);
                const resident_submesh& after = mesh->submeshes[index];
                const auto is_new = [](const resident_lod& was, const resident_lod& is)
                {
                    return is.wanted != was.wanted && is.wanted != triangle_lod_left_out;
                };
                wishes += is_new(before.coarsest, after.coarsest) ? 1u : 0u;
                wishes += is_new(before.finer, after.finer) ? 1u : 0u;
                vanished += after.is_missing() && before.get_traced_lod() != triangle_lod_left_out ? 1u : 0u;
            }
        }
    }
};

void test_wanted_lods_come_into_the_pool()
{
    std::printf("test_wanted_lods_come_into_the_pool\n");
    std::mt19937 random(77u);
    const triangle_bytes capacity = make_room(3000, 1700);
    streamed_scene scene(capacity);
    triangle_bytes room = capacity;
    room.trees -= room.trees / 8;
    room.vertices -= room.vertices / 8;
    uint32_t wrong_rows = 0;
    uint32_t not_settled = 0;
    uint32_t not_held = 0;
    uint32_t needless_requests = 0;
    for(uint32_t round = 0; round < 300; ++round)
    {
        if(scene.meshes.size() < 3 || (random() % 4 == 0 && scene.meshes.size() < 9))
        {
            scene.meshes.push_back(scene.residency.add_mesh(make_streamed_mesh(random, 2 + random() % 5)));
        }
        else if(random() % 5 == 0)
        {
            const size_t gone = random() % scene.meshes.size();
            scene.residency.remove_mesh(*scene.meshes[gone]);
            scene.meshes.erase(scene.meshes.begin() + ptrdiff_t(gone));
        }
        if(random() % 25 == 0)
        {
            scene.residency.reset(capacity);
        }
        scene.want_some(random, 1 + random() % 4, room);
        const uint32_t slowness = 1 + random() % 6;
        const uint32_t frames = random() % 3 == 0 ? 200 : random() % 12;
        for(uint32_t frame = 0; frame < frames; ++frame)
        {
            scene.run_frame(random, slowness, round % 3 == 0 ? 10u : 0u);
            wrong_rows += scene.count_wrong_rows();
        }
        if(frames == 200)
        {
            not_settled += scene.residency.is_settled() ? 0u : 1u;
            not_held += scene.count_not_held();
            const uint32_t before = scene.requests;
            scene.run_frame(random, 1, 0);
            needless_requests += scene.requests - before;
        }
    }
    std::printf("  300 rounds, %u reads, %u moves\n", scene.requests, scene.moves);
    check(scene.requests > 500, "the scene meaningfully changes");
    check_eq(wrong_rows, 0, "at any time the pool holds the rows of the LODs it says, whatever moved in between");
    check_eq(not_settled, 0, "given time it settles");
    check_eq(not_held, 0, "and then holds every LOD that is wanted");
    check_eq(needless_requests, 0, "and reads nothing more");
    check_eq(scene.vanished, 0, "a submesh that is traced stays so while it is wanted");
    check_eq(scene.over_ahead, 0, "no more is read ahead than allowed");
    check_eq(scene.over_upload, 0, "no more is uploaded a frame than allowed");
    check_eq(scene.over_move, 0, "no more is moved a frame than allowed");
    check_eq(scene.upward_moves, 0, "everything moves down");
}

void test_full_pools_read_nothing_twice()
{
    std::printf("test_full_pools_read_nothing_twice\n");
    std::mt19937 random(123u);
    const triangle_bytes capacity = make_room(6000, 3400);
    streamed_scene scene(capacity);
    for(uint32_t index = 0; index < 8; ++index)
    {
        scene.meshes.push_back(scene.residency.add_mesh(make_streamed_mesh(random, 5)));
    }
    uint32_t wrong_rows = 0;
    uint32_t not_held = 0;
    for(uint32_t round = 0; round < 400; ++round)
    {
        scene.want_some(random, 1 + random() % 3, capacity);
        for(uint32_t frame = 0; frame < 150; ++frame)
        {
            scene.run_frame(random, 2, 0);
            wrong_rows += scene.count_wrong_rows();
        }
        not_held += scene.count_not_held() + (scene.residency.is_settled() ? 0u : 1u);
    }
    std::printf("  %u LODs wanted, %u read, %u moves of %llu KiB\n",
                scene.wishes,
                scene.requests,
                scene.moves,
                (unsigned long long)(scene.moved_bytes / 1024));
    check(scene.moves > 200, "the gaps are meaningfully too small");
    check_eq(wrong_rows, 0, "the pool holds the rows of the LODs it says");
    check_eq(not_held, 0, "and all that is wanted, also when that is all of it");
    check(scene.requests <= scene.wishes, "each LOD that comes to be wanted is read once at most");
    check_eq(scene.vanished, 0, "and nothing that is traced goes meanwhile");
}

void test_missing_submeshes_are_read_first()
{
    std::printf("test_missing_submeshes_are_read_first\n");
    traced_mesh sizes;
    sizes.submeshes = {make_submesh(400, 3), make_submesh(400, 3), make_submesh(80, 1)};
    triangle_residency residency;
    residency.reset(make_room(4000, 4000));
    const auto mesh = residency.add_mesh(std::make_shared<const traced_mesh>(sizes));
    const auto place_all = [&](const std::vector<lod_request>& requests)
    {
        for(const lod_request& request : requests)
        {
            residency.add_rows({request, make_marked_rows(request)});
        }
        residency.place_rows(1u << 30, [](const triangle_place&, const triangle_rows_backing&) {});
    };
    const auto has_traced = [&](const std::vector<uint32_t>& lods)
    {
        return std::equal(lods.begin(),
                          lods.end(),
                          mesh->submeshes.begin(),
                          mesh->submeshes.end(),
                          [](uint32_t lod, const resident_submesh& submesh)
                          {
                              return submesh.get_traced_lod() == lod;
                          });
    };
    constexpr uint32_t out = triangle_lod_left_out;
    residency.want(*mesh, 0, 2);
    residency.want(*mesh, 1, 0);
    const auto first = residency.take_requests(1u << 30);
    require(first.size() == 3, "a coarsest LOD is read beside a finer one");
    check(first[0].lod == 2 && first[1].lod == 2 && first[2].submesh == 1 && first[2].lod == 0, "and before it");
    place_all({first[0], first[1]});
    check(has_traced({2, 2, out}) && !residency.is_settled(), "until that one is there the coarsest is traced");
    place_all({first[2]});
    check(has_traced({2, 0, out}) && residency.is_settled(), "then the finer one is");
    residency.want(*mesh, 0, 0);
    residency.want(*mesh, 1, 1);
    residency.want(*mesh, 2, 0);
    const auto requests = residency.take_requests(1u << 30);
    require(requests.size() == 3, "all three changes are read");
    check(requests[0].submesh == 2 && requests[1].submesh == 1 && requests[2].submesh == 0,
          "the one the pool holds nothing of first, then the one that gives room back, then the one that takes more");
    residency.want(*mesh, 0, 1);
    const auto again = residency.take_requests(1u << 30);
    check(again.size() == 1 && again[0].submesh == 0 && again[0].lod == 1, "another choice reads only what it changes");
    place_all(requests);
    check(has_traced({2, 1, 0}), "what was read for the choice before is not taken where it changed");
    place_all(again);
    check(has_traced({1, 1, 0}) && residency.is_settled(), "and what was read for the new one is");
    residency.want(*mesh, 0, 2);
    check(has_traced({2, 1, 0}) && residency.take_requests(1u << 30).empty(), "back to the coarsest LOD nothing is read");
    residency.reset(make_room(4000, 4000));
    residency.want(*mesh, 0, 1);
    std::vector<lod_request> anew = residency.take_requests(1u << 30);
    // The finer LOD of the first submesh goes last.
    std::partition(anew.begin(), anew.end(), [](const lod_request& request) { return request.submesh != 0 || request.lod != 1; });
    require(anew.size() == 5 && anew.back().submesh == 0 && anew.back().lod == 1, "an empty pool reads everything again");
    place_all({anew.back()});
    anew.pop_back();
    residency.want(*mesh, 0, 2);
    check(has_traced({1, out, out}), "a finer LOD that came first stays until the coarsest is there, also when that is wanted alone");
    place_all(anew);
    check(has_traced({2, 1, 0}) && residency.take_requests(1u << 30).empty() && residency.is_settled(), "and goes then");
    check_eq(residency.get_used().get_total(),
             (get_resident_bytes(sizes.submeshes[0], 2).get_total() + get_resident_bytes(sizes.submeshes[1], 1).get_total() +
              get_resident_bytes(sizes.submeshes[2], 0).get_total()),
             "the pool holds no more than what is wanted");
    residency.remove_mesh(*mesh);
    check_eq(residency.get_used().get_total(), 0, "a mesh that is taken out leaves nothing in the pool");
}

void run_world_triangles_suite(rtti::context& ctx)
{
    (void)ctx;
    RUN_CASE(test_packed_rows_find_the_placed_triangles());
    RUN_CASE(test_empty_scene_rows());
    RUN_CASE(test_packed_nodes_hold_their_children());
    RUN_CASE(test_deep_trees_fit_the_stack());
    RUN_CASE(test_shader_layout_matches());
    RUN_CASE(test_mesh_lods_are_packed());
    RUN_CASE(test_skinned_mesh_packs_nothing());
    RUN_CASE(test_mesh_files());
    RUN_CASE(test_ranges_never_overlap());
    RUN_CASE(test_fewest_units_move_for_a_gap());
    RUN_CASE(test_pool_size_follows_the_scene());
    RUN_CASE(test_wanted_lods_come_into_the_pool());
    RUN_CASE(test_full_pools_read_nothing_twice());
    RUN_CASE(test_missing_submeshes_are_read_first());
    RUN_CASE(test_errors_show_by_distance_and_scale());
    RUN_CASE(test_detail_is_chosen_where_it_shows());
    RUN_CASE(test_choices_stay_within_their_room());
}

} // namespace

REGISTER_TEST_SUITE("world triangles", run_world_triangles_suite)
