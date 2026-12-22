/*
 * Validation suite for the triangles rays are traced through (engine/engine/rendering/tracing): the trees kept beside a
 * mesh, the buffers the shaders read and the choice of LODs when a scene does not fit.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "world triangles"
 *
 *   - a walk of the packed rows alone, as tracing/rt_world_triangles.sh reads them, finds the hits a brute-force search
 *     of the placed triangles finds, on the same instance and triangle, with mirrored and scaled placements;
 *   - the row counts, bits and values in the shader are those of world_triangle_rows.h and material_graph.h;
 *   - a mesh's LOD packs the triangles of that LOD and only the vertices it uses;
 *   - a trees file gives back what was written, and nothing for another mesh's, a damaged or a missing file;
 *   - the chosen LODs never pass the budget, keep every mesh whole while all fit, and take detail from the meshes that
 *     show smallest first.
 */

#include "../tests.h"

#include <engine/rendering/mesh.h>
#include <engine/rendering/tracing/triangle_lod_choice.h>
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
#include <random>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

using namespace unravel;
using namespace unravel::test;

namespace
{

/// A traced mesh of @p submesh_count submeshes, each a soup of @p triangle_count small triangles.
auto make_soup_mesh(std::mt19937& random, uint32_t submesh_count, uint32_t triangle_count) -> traced_mesh
{
    std::uniform_real_distribution<float> place(-2.0f, 2.0f);
    std::uniform_real_distribution<float> offset(-0.5f, 0.5f);
    traced_mesh made;
    std::vector<math::vec3> positions;
    for(uint32_t triangle = 0; triangle < submesh_count * triangle_count; ++triangle)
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
    for(uint32_t submesh = 0; submesh < submesh_count; ++submesh)
    {
        traced_submesh& target = made.submeshes.emplace_back();
        target.first_triangle = submesh * triangle_count;
        const auto first = made.indices.begin() + ptrdiff_t(target.first_triangle) * 3;
        const std::vector<uint32_t> indices(first, first + ptrdiff_t(triangle_count) * 3);
        raytracing::triangle_scene scene;
        require(scene.build(positions, indices, raytracing::backend::native) && scene.export_gpu_tree(target.tree),
                "a soup's tree builds");
    }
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

/// Whether @p ray enters the box of lane @p lane of the node whose rows start at @p node before @p t_far.
auto enters_lane(const triangle_row* node, uint32_t lane, const test_ray& ray, double t_far) -> bool
{
    double t_near = 0.0;
    for(int axis = 0; axis < 3; ++axis)
    {
        float low = 0.0f;
        float high = 0.0f;
        std::memcpy(&low, &node[axis * 2].words[lane], sizeof(float));
        std::memcpy(&high, &node[axis * 2 + 1].words[lane], sizeof(float));
        if(low > high)
        {
            return false;
        }
        const double inverse = 1.0 / (std::abs(ray.direction[axis]) > 1e-12 ? ray.direction[axis] : 1e-12);
        const double first = (double(low) - ray.origin[axis]) * inverse;
        const double second = (double(high) - ray.origin[axis]) * inverse;
        t_near = std::max(t_near, std::min(first, second));
        t_far = std::min(t_far, std::max(first, second));
    }
    return t_near <= t_far * (1.0 + 1e-6) + 1e-6;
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
            const uint32_t child = node[raytracing::gpu_tree::bounds_rows].words[lane];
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
                const triangle_row* inner = scene.trees.data() + (submesh.words[0] + stack.back()) * triangle_rows::node;
                stack.pop_back();
                for(uint32_t inner_lane = 0; inner_lane < raytracing::gpu_tree::lanes; ++inner_lane)
                {
                    const uint32_t inner_child = inner[raytracing::gpu_tree::bounds_rows].words[inner_lane];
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
                                sections.words[2] + submesh.words[1] * triangle_rows::block,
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
/// @p first_vertex and the buffer's vertices at row @p vertices_row.
auto load_corners(const packed_scene& scene, uint32_t primitive, uint32_t first_vertex, uint32_t vertices_row)
    -> std::array<math::dvec3, 3>
{
    std::array<math::dvec3, 3> corners;
    for(uint32_t corner = 0; corner < 3; ++corner)
    {
        const uint32_t word = primitive * 3 + corner;
        const uint32_t vertex = scene.vertices[word / 4].words[word % 4] + first_vertex;
        const triangle_row& row = scene.vertices[vertices_row + vertex * triangle_rows::vertex];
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
    // An odd triangle count leaves a mesh's indices ending within a row, where the next mesh's start.
    const std::vector<traced_mesh> meshes = {make_soup_mesh(random, 2, 61), make_soup_mesh(random, 1, 3), make_soup_mesh(random, 3, 40)};
    std::vector<const traced_mesh*> traced;
    for(const traced_mesh& mesh : meshes)
    {
        traced.push_back(&mesh);
    }
    const triangle_layout layout = place_triangles(traced);
    packed_scene scene;
    scene.trees.resize(layout.tree_rows);
    scene.vertices.resize(layout.vertex_rows);
    write_triangle_trees(layout, traced, scene.trees);
    write_triangle_vertices(layout, traced, scene.vertices);

    struct placed
    {
        uint32_t mesh = 0;
        uint32_t submesh = 0;
    };
    std::vector<placed> placements;
    std::vector<triangle_instance> instances;
    for(uint32_t index = 0; index < 24; ++index)
    {
        const uint32_t mesh = index % uint32_t(meshes.size());
        const math::mat4 world = make_placement(random, index % 2 == 1);
        for(uint32_t submesh = 0; submesh < uint32_t(meshes[mesh].submeshes.size()); ++submesh)
        {
            triangle_instance& instance = instances.emplace_back();
            instance.submesh = layout.submeshes[mesh][submesh];
            instance.world = world;
            instance.bounds = math::bbox::mul(math::bbox(math::vec3(-3.0f), math::vec3(3.0f)), world);
            placements.push_back({mesh, submesh});
        }
    }
    scene.instances = make_triangle_instance_rows(layout, instances);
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
            const traced_mesh& mesh = meshes[placements[instance].mesh];
            const traced_submesh& submesh = mesh.submeshes[placements[instance].submesh];
            const math::dmat4 inverse = glm::inverse(math::dmat4(instances[instance].world));
            const test_ray local{math::dvec3(inverse * math::dvec4(ray.origin, 1.0)),
                                 math::dvec3(inverse * math::dvec4(ray.direction, 0.0))};
            const uint32_t triangle_count = uint32_t(mesh.indices.size() / 3 / mesh.submeshes.size());
            for(uint32_t triangle = 0; triangle < triangle_count; ++triangle)
            {
                const auto corners = load_corners(scene,
                                                  layout.submeshes[placements[instance].mesh][placements[instance].submesh].first_triangle + triangle,
                                                  instances[instance].submesh.first_vertex,
                                                  uint32_t(layout.vertices));
                for(uint32_t corner = 0; corner < 3; ++corner)
                {
                    float expected[3] = {};
                    const uint32_t vertex = mesh.indices[(submesh.first_triangle + triangle) * 3 + corner];
                    std::memcpy(expected, mesh.vertices.data() + size_t(vertex) * traced_vertex_words, sizeof(expected));
                    wrong_corners += corners[corner] == math::dvec3(expected[0], expected[1], expected[2]) ? 0u : 1u;
                }
                const double t = intersect_triangle(local, corners[0], corners[1], corners[2]);
                if(t < reference.t)
                {
                    reference = {true, t, instance, instances[instance].submesh.first_triangle + triangle};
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
    const triangle_layout layout = place_triangles({});
    check(layout.tree_rows == 0 && layout.vertex_rows == 0, "no meshes take no rows");
    const auto rows = make_triangle_instance_rows(layout, {});
    check(rows.size() > 1 && rows[0].words[1] == 0, "an empty scene has a root and says it holds no instance");
    // A mesh whose submesh has no tree (a skinned one) keeps its place.
    traced_mesh skinned;
    skinned.submeshes.resize(2);
    const std::vector<const traced_mesh*> traced = {&skinned};
    check_eq(place_triangles(traced).submeshes[0].size(), 2, "submeshes without a tree are counted");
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

void test_shader_layout_matches()
{
    std::printf("test_shader_layout_matches\n");
#if defined(ENGINE_DATA_DIR)
    const std::string triangles = read_tracing_shader("rt_world_triangles.sh");
    check_eq(get_define(triangles, "RT_NODE_ROWS"), triangle_rows::node, "RT_NODE_ROWS");
    check_eq(get_define(triangles, "RT_NODE_CHILDREN_ROW"), raytracing::gpu_tree::bounds_rows, "RT_NODE_CHILDREN_ROW");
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
    const auto rows = make_triangle_instance_rows({}, instances);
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

/// A grid of @p size x @p size squares in one submesh, a hill so that its LODs keep more than two triangles.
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
    auto& submesh = data.submeshes.emplace_back();
    submesh.data_group_id = 0;
    submesh.vertex_start = 0;
    submesh.vertex_count = data.vertex_count;
    submesh.face_start = 0;
    submesh.face_count = data.triangle_count;
    submesh.bbox = data.bbox;
    return data;
}

auto get_position(const mesh& source, const uint8_t* vertices, uint32_t vertex) -> math::vec3
{
    float unpacked[4] = {};
    bgfx::vertexUnpack(unpacked, bgfx::Attrib::Position, source.get_vertex_format(), vertices, vertex);
    return {unpacked[0], unpacked[1], unpacked[2]};
}

void test_mesh_lods_are_packed()
{
    std::printf("test_mesh_lods_are_packed\n");
    mesh::load_data data = make_hill_data(48);
    mesh::generate_lods_for_load_data(data, mesh::generate_default_lod_configs(data, 0.01f));
    require(!data.lods.empty(), "the hill has LODs");
    mesh source;
    require(source.load_mesh(std::move(data), false), "the hill loads");
    uint64_t previous_bytes = std::numeric_limits<uint64_t>::max();
    for(uint32_t lod = 0; lod < source.get_lod_count(); ++lod)
    {
        const std::string name = "LOD " + std::to_string(lod);
        const traced_mesh traced = build_traced_mesh(source, lod);
        const uint32_t vertex_count = uint32_t(traced.vertices.size() / traced_vertex_words);
        check_eq(traced.indices.size(), size_t(source.get_lod_face_count(lod)) * 3, name + ": its triangles are the LOD's");
        std::vector<bool> is_vertex_used(vertex_count, false);
        uint32_t wrong_positions = 0;
        for(size_t corner = 0; corner < traced.indices.size(); ++corner)
        {
            const uint32_t vertex = traced.indices[corner];
            require(vertex < vertex_count, name + ": its indices are within its vertices");
            is_vertex_used[vertex] = true;
            math::vec3 packed(0.0f);
            std::memcpy(&packed, traced.vertices.data() + size_t(vertex) * traced_vertex_words, sizeof(float) * 3);
            wrong_positions += packed == get_position(source, source.get_system_vb(), source.get_system_ib(lod)[corner]) ? 0u : 1u;
        }
        check_eq(wrong_positions, 0, name + ": every corner is where the mesh has it");
        const auto unused = std::count(is_vertex_used.begin(), is_vertex_used.end(), false);
        check_eq(size_t(unused), 0, name + ": it packs only the vertices it uses");
        check(traced.submeshes.size() == 1 && !traced.submeshes[0].tree.node_children.empty(), name + ": its submesh has a tree");
        const uint64_t bytes = get_triangle_bytes(traced).get_total();
        std::printf("  %s: %zu triangles, %u vertices, %llu bytes\n",
                    name.c_str(),
                    traced.indices.size() / 3,
                    vertex_count,
                    (unsigned long long)bytes);
        check(bytes < previous_bytes, name + ": it takes less than the LOD before it");
        previous_bytes = bytes;
        const std::vector<const traced_mesh*> alone = {&traced};
        const triangle_layout layout = place_triangles(alone);
        check_eq(bytes, (layout.tree_rows + layout.vertex_rows) * sizeof(triangle_row), name + ": its bytes are those it takes placed");
    }
}

void test_skinned_mesh_packs_nothing()
{
    std::printf("test_skinned_mesh_packs_nothing\n");
    mesh::load_data data = make_hill_data(4);
    data.submeshes.front().skinned = true;
    mesh source;
    require(source.load_mesh(std::move(data), false), "the skinned hill loads");
    const traced_mesh traced = build_traced_mesh(source, 0);
    check(traced.submeshes.size() == 1 && traced.submeshes[0].tree.node_children.empty(), "a skinned submesh keeps its place without a tree");
    check_eq(get_triangle_bytes(traced).get_total(), 0, "and takes no room");
}

void test_tree_files()
{
    std::printf("test_tree_files\n");
    std::mt19937 random(3u);
    const traced_mesh written = make_soup_mesh(random, 2, 50);
    const fs::path folder = temp_path("world_triangles");
    fs::error_code ec;
    fs::create_directories(folder, ec);
    const fs::path file = folder / "rock.fbx.asset.path_trace";
    check(!read_traced_mesh_file(file, "a"), "a missing file gives nothing");
    write_traced_mesh_file(file, "a", written);
    const auto read = read_traced_mesh_file(file, "a");
    require(read.has_value(), "a written file reads back");
    check(read->vertices == written.vertices && read->indices == written.indices, "its vertices and triangles are those written");
    bool are_trees_same = read->submeshes.size() == written.submeshes.size();
    for(size_t index = 0; are_trees_same && index < written.submeshes.size(); ++index)
    {
        const auto& a = read->submeshes[index];
        const auto& b = written.submeshes[index];
        are_trees_same = a.first_triangle == b.first_triangle && a.tree.node_bounds == b.tree.node_bounds &&
                         a.tree.node_children == b.tree.node_children && a.tree.block_corners == b.tree.block_corners &&
                         a.tree.block_triangles == b.tree.block_triangles;
    }
    check(are_trees_same, "its trees are those written");
    check(!read_traced_mesh_file(file, "b"), "the trees of another mesh give nothing");
    fs::resize_file(file, fs::file_size(file) / 2, ec);
    check(!ec && !read_traced_mesh_file(file, "a"), "a damaged file gives nothing");
    check(get_traced_mesh_file("a.asset", 0) == "a.asset.path_trace" && get_traced_mesh_file("a.asset", 2) == "a.asset.lod2.path_trace",
          "each LOD has a file of its own");
}

/// A mesh of @p bytes at full detail, a quarter of that in each further one of @p lod_count LODs.
auto make_demand(uint64_t bytes, uint32_t lod_count, int importance) -> triangle_demand
{
    triangle_demand demand;
    demand.importance = importance;
    for(uint32_t lod = 0; lod < lod_count; ++lod)
    {
        demand.lods.push_back({bytes / 2, bytes - bytes / 2});
        bytes /= 4;
    }
    return demand;
}

auto get_chosen_bytes(const std::vector<triangle_demand>& demands, const std::vector<uint32_t>& lods) -> triangle_bytes
{
    triangle_bytes sum;
    for(size_t index = 0; index < demands.size(); ++index)
    {
        sum += lods[index] != triangle_lod_left_out ? demands[index].lods[lods[index]] : triangle_bytes{};
    }
    return sum;
}

void test_lods_are_chosen_within_the_budget()
{
    std::printf("test_lods_are_chosen_within_the_budget\n");
    using lods = std::vector<uint32_t>;
    constexpr uint32_t out = triangle_lod_left_out;
    const triangle_budget thousand{1000, 1000};
    const std::vector<triangle_demand> fitting = {make_demand(400, 3, 0), make_demand(600, 3, 5)};
    check(choose_triangle_lods(fitting, thousand) == lods{0, 0}, "meshes that all fit keep their full detail");
    check(choose_triangle_lods({}, thousand).empty(), "no meshes need no choice");
    const std::vector<triangle_demand> tight = {make_demand(800, 3, 0), make_demand(800, 3, 5)};
    check(choose_triangle_lods(tight, thousand) == lods{1, 0}, "the mesh that shows smaller gives up detail");
    const std::vector<triangle_demand> even = {make_demand(800, 3, 2), make_demand(800, 3, 2)};
    check(choose_triangle_lods(even, thousand) == lods{0, 1}, "of two that show alike the one that came first keeps its detail");
    const std::vector<triangle_demand> plain = {make_demand(800, 1, 0), make_demand(800, 1, 5)};
    check(choose_triangle_lods(plain, thousand) == lods{out, 0}, "without LODs the mesh that shows smaller is left out");
    const std::vector<triangle_demand> giant = {make_demand(5000, 1, 9), make_demand(300, 1, 1), make_demand(300, 1, 0)};
    check(choose_triangle_lods(giant, thousand) == lods{out, 0, 0}, "a mesh that never fits leaves the room to the others");
    const std::vector<triangle_demand> trees = {{{{900, 100}, {200, 20}}, 1}, {{{900, 100}, {200, 20}}, 0}};
    check(choose_triangle_lods(trees, {1200, 4000}) == lods{0, 1}, "one full buffer limits what the total still has room for");
    check(choose_triangle_lods(fitting, {0, 0}) == lods{out, out}, "a device without storage buffers holds nothing");

    std::mt19937 random(11u);
    uint32_t over_budget = 0;
    uint32_t wasted = 0;
    uint32_t simplified = 0;
    uint32_t left_out = 0;
    for(uint32_t round = 0; round < 2000; ++round)
    {
        std::vector<triangle_demand> demands(1 + random() % 12);
        for(triangle_demand& demand : demands)
        {
            demand = make_demand(1 + random() % 10000, 1 + random() % 5, int(random() % 4));
        }
        const triangle_budget budget{1 + random() % 20000, 1 + random() % 40000};
        const auto chosen = choose_triangle_lods(demands, budget);
        const triangle_bytes used = get_chosen_bytes(demands, chosen);
        over_budget += budget.holds(used) ? 0u : 1u;
        for(size_t index = 0; index < demands.size(); ++index)
        {
            simplified += chosen[index] != out && chosen[index] > 0 ? 1u : 0u;
            left_out += chosen[index] == out ? 1u : 0u;
            if(chosen[index] == 0)
            {
                continue;
            }
            // Its next finer LOD, or the coarsest one of a mesh left out, does not fit in the room that is left.
            const auto& sizes = demands[index].lods;
            triangle_bytes more = used;
            more -= chosen[index] == out ? triangle_bytes{} : sizes[chosen[index]];
            more += chosen[index] == out ? sizes.back() : sizes[chosen[index] - 1];
            wasted += budget.holds(more) ? 1u : 0u;
        }
    }
    std::printf("  2000 scenes: %u meshes simplified, %u left out\n", simplified, left_out);
    check(simplified > 500 && left_out > 500, "the scenes meaningfully pass their budgets");
    check_eq(over_budget, 0, "no choice passes its budget");
    check_eq(wasted, 0, "no mesh that gave something up had the room for it");
}

void run_world_triangles_suite(rtti::context& ctx)
{
    (void)ctx;
    RUN_CASE(test_packed_rows_find_the_placed_triangles());
    RUN_CASE(test_empty_scene_rows());
    RUN_CASE(test_shader_layout_matches());
    RUN_CASE(test_mesh_lods_are_packed());
    RUN_CASE(test_skinned_mesh_packs_nothing());
    RUN_CASE(test_tree_files());
    RUN_CASE(test_lods_are_chosen_within_the_budget());
}

} // namespace

REGISTER_TEST_SUITE("world triangles", run_world_triangles_suite)
