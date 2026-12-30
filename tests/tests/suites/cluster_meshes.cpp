/*
 * Validation suite for the clusters of meshes (engine/engine/rendering/clusters): their levels of detail, what a view draws
 * of them and the file kept beside a mesh.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "cluster meshes"
 *
 *   - at full detail the clusters hold the submesh's triangles, each once, and every cluster lies within its bounds;
 *   - from any point and for any allowed error, what is drawn of a closed mesh is closed: no crack, no triangle twice, with
 *     several levels in one image, over the seam of the texture coordinates too;
 *   - fewer triangles are drawn from farther away, and few from far enough;
 *   - a chunk is left out only when no cluster of it is drawn, for skewed and scaled placements too;
 *   - a skinned submesh has no clusters, and the submeshes of a mesh keep theirs apart;
 *   - a mesh's file gives back what was written, and nothing for another mesh's, a damaged or a missing file;
 *   - the counts and sizes in clusters/clusters.sh are those of cluster_mesh.h.
 */

#include "../tests.h"
#include "shader_constants.h"

#include <engine/rendering/clusters/cluster_mesh.h>
#include <engine/rendering/clusters/cluster_scene.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/mesh_triangles.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace unravel;
using namespace unravel::test;

namespace
{

using cluster_corners = std::array<math::vec3, 3>;

/// Orders positions by their coordinates: two vertices at one place are one point.
struct position_less
{
    auto operator()(const math::vec3& a, const math::vec3& b) const -> bool
    {
        return std::array<float, 3>{a.x, a.y, a.z} < std::array<float, 3>{b.x, b.y, b.z};
    }
};

/// A closed, bumpy ball of about unit radius in rings of @p segments quads. The first and the last vertex of a ring lie at one
/// place with different texture coordinates, and so do all the vertices of each pole.
auto make_rock_data(uint32_t rings, uint32_t segments) -> mesh::load_data
{
    mesh::load_data data;
    data.vertex_format.begin(bgfx::RendererType::Noop)
        .add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float)
        .add(bgfx::Attrib::Normal, 3, bgfx::AttribType::Float)
        .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
        .end();
    data.vertex_count = (rings + 1) * (segments + 1);
    data.vertex_data.assign(size_t(data.vertex_count) * data.vertex_format.getStride(), 0u);
    data.bbox.reset();
    for(uint32_t ring = 0; ring <= rings; ++ring)
    {
        for(uint32_t segment = 0; segment <= segments; ++segment)
        {
            const bool is_pole = ring == 0 || ring == rings;
            const float down = math::pi<float>() * float(ring) / float(rings);
            const float around = is_pole ? 0.0f : 2.0f * math::pi<float>() * float(segment % segments) / float(segments);
            const float across = is_pole ? 0.0f : std::sin(down);
            const math::vec3 direction(across * std::cos(around), std::cos(down), across * std::sin(around));
            const float height = 1.0f + 0.05f * std::sin(9.0f * direction.x) * std::cos(11.0f * direction.y + 7.0f * direction.z);
            const float position[4] = {direction.x * height, direction.y * height, direction.z * height, 0.0f};
            const float normal[4] = {direction.x, direction.y, direction.z, 0.0f};
            const float uv[4] = {float(segment) / float(segments), float(ring) / float(rings), 0.0f, 0.0f};
            const uint32_t index = ring * (segments + 1) + segment;
            bgfx::vertexPack(position, false, bgfx::Attrib::Position, data.vertex_format, data.vertex_data.data(), index);
            bgfx::vertexPack(normal, false, bgfx::Attrib::Normal, data.vertex_format, data.vertex_data.data(), index);
            bgfx::vertexPack(uv, false, bgfx::Attrib::TexCoord0, data.vertex_format, data.vertex_data.data(), index);
            data.bbox.add_point(math::vec3(position[0], position[1], position[2]));
        }
    }
    for(uint32_t ring = 0; ring < rings; ++ring)
    {
        for(uint32_t segment = 0; segment < segments; ++segment)
        {
            const uint32_t a = ring * (segments + 1) + segment;
            const uint32_t b = a + segments + 1;
            if(ring > 0)
            {
                data.triangle_data.emplace_back().indices = {a, b, a + 1};
            }
            if(ring + 1 < rings)
            {
                data.triangle_data.emplace_back().indices = {a + 1, b, b + 1};
            }
        }
    }
    data.triangle_count = uint32_t(data.triangle_data.size());
    data.material_count = 1;
    return data;
}

/// Gives @p data submeshes of @p face_counts triangles, one after another.
void add_submeshes(mesh::load_data& data, const std::vector<uint32_t>& face_counts)
{
    uint32_t face_start = 0;
    for(const uint32_t face_count : face_counts)
    {
        auto& submesh = data.submeshes.emplace_back();
        submesh.data_group_id = 0;
        submesh.vertex_start = 0;
        submesh.vertex_count = data.vertex_count;
        submesh.face_start = int32_t(face_start);
        submesh.face_count = face_count;
        submesh.bbox = data.bbox;
        face_start += face_count;
    }
}

/// A rock of one submesh.
void load_rock(uint32_t rings, uint32_t segments, mesh& out)
{
    mesh::load_data data = make_rock_data(rings, segments);
    add_submeshes(data, {data.triangle_count});
    require(out.load_mesh(std::move(data), false), "the rock loads");
}

auto get_position(mesh& source, uint32_t vertex) -> math::vec3
{
    const mesh_attribute_reader reader{source.get_vertex_format(), source.get_system_vb()};
    return math::vec3(reader.read(bgfx::Attrib::Position, vertex, math::vec4(0.0f)));
}

/// The triangles of @p cluster, read out of the rows as clusters/vs_cluster.eshader does.
auto get_triangles(const cluster_mesh& clusters, const cluster_record& cluster) -> std::vector<cluster_corners>
{
    std::vector<cluster_corners> triangles;
    for(uint32_t triangle = 0; triangle < cluster.get_triangle_count(); ++triangle)
    {
        const cluster_row& words = clusters.rows[cluster.first_row + cluster.get_vertex_count() + triangle / 4u];
        cluster_corners& corners = triangles.emplace_back();
        for(uint32_t corner = 0; corner < 3; ++corner)
        {
            const uint32_t vertex = (words[triangle % 4u] >> (corner * 8u)) & 0xFFu;
            require(vertex < cluster.get_vertex_count(), "a corner is one of the cluster's vertices");
            const cluster_row& row = clusters.rows[cluster.first_row + vertex];
            corners[corner] = {math::uintBitsToFloat(row[0]), math::uintBitsToFloat(row[1]), math::uintBitsToFloat(row[2])};
        }
    }
    return triangles;
}

/// A view from @p eye that sees everything.
auto make_open_view(const math::vec3& eye, float error_scale) -> cluster_view
{
    cluster_view view;
    view.planes.fill(math::vec4(0.0f, 0.0f, 0.0f, -1.0e30f));
    view.eye = eye;
    view.error_scale = error_scale;
    view.near_distance = 0.01f;
    return view;
}

/// What a view draws of a mesh.
struct drawn_clusters
{
    std::vector<cluster_corners> triangles;
    std::set<uint32_t> levels;
};

auto draw_clusters(const cluster_mesh& clusters, const cluster_view& view) -> drawn_clusters
{
    drawn_clusters drawn;
    for(const cluster_record& cluster : clusters.clusters)
    {
        if(is_cluster_drawn(view, {}, cluster))
        {
            const auto triangles = get_triangles(clusters, cluster);
            drawn.triangles.insert(drawn.triangles.end(), triangles.begin(), triangles.end());
            drawn.levels.insert(cluster.get_level());
        }
    }
    return drawn;
}

/// How many edges of @p triangles are not met by as many the other way round: 0 for a closed surface.
auto count_open_edges(const std::vector<cluster_corners>& triangles) -> uint32_t
{
    std::map<math::vec3, uint32_t, position_less> points;
    std::map<std::pair<uint32_t, uint32_t>, int> edges;
    const auto get_point = [&](const math::vec3& position)
    {
        return points.try_emplace(position, uint32_t(points.size())).first->second;
    };
    for(const cluster_corners& corners : triangles)
    {
        for(size_t corner = 0; corner < 3; ++corner)
        {
            const uint32_t a = get_point(corners[corner]);
            const uint32_t b = get_point(corners[(corner + 1) % 3]);
            if(a != b)
            {
                edges[{std::min(a, b), std::max(a, b)}] += a < b ? 1 : -1;
            }
        }
    }
    return uint32_t(std::count_if(edges.begin(), edges.end(), [](const auto& edge) { return edge.second != 0; }));
}

/// The triangles @p triangles, each from its first corner by position, in one order.
auto sort_triangles(std::vector<cluster_corners> triangles) -> std::vector<cluster_corners>
{
    const position_less is_less;
    for(cluster_corners& corners : triangles)
    {
        std::rotate(corners.begin(), std::min_element(corners.begin(), corners.end(), is_less), corners.end());
    }
    std::sort(triangles.begin(),
              triangles.end(),
              [&](const cluster_corners& a, const cluster_corners& b)
              {
                  return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(), is_less);
              });
    return triangles;
}

auto are_same_triangles(std::vector<cluster_corners> a, std::vector<cluster_corners> b) -> bool
{
    a = sort_triangles(std::move(a));
    b = sort_triangles(std::move(b));
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin());
}

void test_clusters_hold_the_mesh()
{
    std::printf("test_clusters_hold_the_mesh\n");
    mesh source;
    load_rock(60, 90, source);
    const cluster_mesh clusters = build_cluster_mesh(source);
    std::vector<cluster_corners> expected;
    for(uint32_t face = 0; face < source.get_lod_face_count(0); ++face)
    {
        const uint32_t* corners = source.get_system_ib(0) + size_t(face) * 3;
        expected.push_back({get_position(source, corners[0]), get_position(source, corners[1]), get_position(source, corners[2])});
    }
    std::vector<cluster_corners> finest;
    uint32_t outside = 0;
    uint32_t shrinking = 0;
    for(const cluster_record& cluster : clusters.clusters)
    {
        const auto triangles = get_triangles(clusters, cluster);
        const math::vec3 center(cluster.bounds.center[0], cluster.bounds.center[1], cluster.bounds.center[2]);
        for(const cluster_corners& corners : triangles)
        {
            outside += uint32_t(std::count_if(corners.begin(),
                                              corners.end(),
                                              [&](const math::vec3& corner)
                                              {
                                                  return math::distance(corner, center) > cluster.bounds.radius * 1.001f;
                                              }));
        }
        shrinking += cluster.coarser_error < cluster.own_error ? 1u : 0u;
        if(cluster.get_level() == 0)
        {
            finest.insert(finest.end(), triangles.begin(), triangles.end());
        }
    }
    check(are_same_triangles(finest, expected), "the first level holds every triangle of the mesh once");
    check_eq(outside, 0u, "a cluster's vertices lie outside of its bounds");
    check_eq(shrinking, 0u, "a cluster is replaced by one of a smaller error");
}

void test_what_is_drawn_is_closed()
{
    std::printf("test_what_is_drawn_is_closed\n");
    mesh source;
    load_rock(120, 200, source);
    const cluster_mesh clusters = build_cluster_mesh(source);
    std::mt19937 random(7u);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    size_t most_levels = 0;
    uint32_t open_views = 0;
    for(uint32_t i = 0; i < 60; ++i)
    {
        const math::vec3 direction = math::normalize(math::vec3(unit(random), unit(random), unit(random) + 0.01f));
        const float distance = 1.06f + 6.0f * std::pow(std::abs(unit(random)), 3.0f);
        const drawn_clusters drawn = draw_clusters(clusters, make_open_view(direction * distance, 30.0f + 900.0f * std::abs(unit(random))));
        most_levels = std::max(most_levels, drawn.levels.size());
        open_views += drawn.triangles.empty() || count_open_edges(drawn.triangles) != 0 ? 1u : 0u;
    }
    std::printf("  up to %zu levels in one view\n", most_levels);
    check_eq(open_views, 0u, "views with a crack or a triangle twice");
    check(most_levels >= 3, "views draw several levels at once");
}

void test_far_views_draw_less()
{
    std::printf("test_far_views_draw_less\n");
    mesh source;
    load_rock(150, 220, source);
    const cluster_mesh clusters = build_cluster_mesh(source);
    const size_t full = source.get_lod_face_count(0);
    // A thousand pixels a unit at a distance of one, and one pixel allowed.
    size_t nearer = full;
    bool is_falling = true;
    for(const float distance : {1.2f, 3.0f, 8.0f, 20.0f, 60.0f, 200.0f, 1000.0f})
    {
        const size_t drawn = draw_clusters(clusters, make_open_view({0.0f, 0.0f, distance}, 1000.0f)).triangles.size();
        std::printf("  %6.1f: %zu of %zu triangles\n", double(distance), drawn, full);
        is_falling = is_falling && drawn <= nearer;
        nearer = drawn;
    }
    check(is_falling, "no more triangles are drawn from farther away");
    check(nearer * 50 < full, "few are from far away");
}

void test_chunks_leave_out_nothing_drawn()
{
    std::printf("test_chunks_leave_out_nothing_drawn\n");
    mesh source;
    load_rock(120, 200, source);
    const cluster_mesh clusters = build_cluster_mesh(source);
    std::mt19937 random(11u);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    const auto random_vector = [&]() { return math::vec3(unit(random), unit(random), unit(random)); };
    uint32_t lost = 0;
    uint32_t left_out = 0;
    uint32_t outside_scale = 0;
    for(uint32_t i = 0; i < 200; ++i)
    {
        math::mat4 world(1.0f);
        for(int axis = 0; axis < 3; ++axis)
        {
            world[axis] = math::vec4(random_vector() * std::pow(10.0f, unit(random)), 0.0f);
        }
        world[3] = math::vec4(random_vector() * 5.0f, 1.0f);
        const math::vec3 origin = random_vector() * 100.0f;
        world[3] += math::vec4(origin, 0.0f);
        const cluster_placement placement = cluster_placement::make(world, origin);
        const math::vec3 direction = math::normalize(random_vector() + math::vec3(0.0f, 0.0f, 0.001f));
        outside_scale += math::length(math::vec3(world * math::vec4(direction, 0.0f))) > placement.scale * 1.0001f ? 1u : 0u;

        cluster_view view = make_open_view(random_vector() * 20.0f, 1000.0f * std::abs(unit(random)));
        for(size_t plane = 0; plane < 2; ++plane)
        {
            view.planes[plane] = math::vec4(math::normalize(random_vector() + math::vec3(0.001f)), 5.0f * unit(random));
        }
        for(const cluster_chunk& chunk : clusters.chunks)
        {
            const bool is_drawn = std::any_of(clusters.clusters.begin() + chunk.first_cluster,
                                              clusters.clusters.begin() + chunk.first_cluster + chunk.cluster_count,
                                              [&](const cluster_record& cluster) { return is_cluster_drawn(view, placement, cluster); });
            const bool is_kept = may_draw_chunk(view, placement, chunk);
            lost += is_drawn && !is_kept ? 1u : 0u;
            left_out += is_kept ? 0u : 1u;
        }
    }
    check_eq(lost, 0u, "chunks with a drawn cluster are left out");
    check(left_out > 0, "some chunks are left out");
    check_eq(outside_scale, 0u, "a placement stretches a direction by more than its scale");
}

void test_submeshes_stay_apart()
{
    std::printf("test_submeshes_stay_apart\n");
    mesh::load_data data = make_rock_data(60, 90);
    const uint32_t part = data.triangle_count / 3;
    const uint32_t rest = data.triangle_count - 2 * part;
    add_submeshes(data, {part, part, rest});
    data.submeshes[1].skinned = true;
    mesh source;
    require(source.load_mesh(std::move(data), false), "the rock of three submeshes loads");
    const cluster_mesh clusters = build_cluster_mesh(source);
    require(clusters.submeshes.size() == 3, "every submesh keeps its place");
    check(clusters.get_chunks(1).empty(), "a skinned submesh has no clusters");
    uint32_t next_cluster = 0;
    bool are_in_order = true;
    for(const auto& [submesh, triangles] : {std::pair<uint32_t, uint32_t>{0u, part}, std::pair<uint32_t, uint32_t>{2u, rest}})
    {
        uint32_t finest = 0;
        for(const cluster_chunk& chunk : clusters.get_chunks(submesh))
        {
            are_in_order = are_in_order && chunk.first_cluster == next_cluster && chunk.cluster_count <= cluster_chunk_size;
            next_cluster += chunk.cluster_count;
            for(uint32_t i = 0; i < chunk.cluster_count; ++i)
            {
                const cluster_record& cluster = clusters.clusters[chunk.first_cluster + i];
                finest += cluster.get_level() == 0 ? cluster.get_triangle_count() : 0u;
            }
        }
        check_eq(finest, triangles, "a submesh's first level holds its triangles");
    }
    check(are_in_order && next_cluster == clusters.clusters.size(), "each cluster lies in one chunk");
}

template<typename T>
auto are_same_bytes(const std::vector<T>& a, const std::vector<T>& b) -> bool
{
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0;
}

auto are_same_clusters(const cluster_mesh& a, const cluster_mesh& b) -> bool
{
    return are_same_bytes(a.submeshes, b.submeshes) && are_same_bytes(a.chunks, b.chunks) &&
           are_same_bytes(a.clusters, b.clusters) && are_same_bytes(a.rows, b.rows);
}

void test_cluster_files()
{
    std::printf("test_cluster_files\n");
    mesh source;
    load_rock(40, 60, source);
    const cluster_mesh built = build_cluster_mesh(source);
    const fs::path folder = temp_path("cluster_meshes");
    fs::error_code ec;
    fs::create_directories(folder, ec);
    const fs::path file = folder / get_cluster_mesh_file("rock.fbx.asset");
    fs::remove(file, ec);
    check(file.filename() == "rock.fbx.asset.clusters", "a mesh's file lies beside its compiled one");
    check(!read_cluster_mesh_file(file, "a"), "a missing file gives nothing");
    check(write_cluster_mesh_file(file, "a", built), "a mesh is written");
    const auto read = read_cluster_mesh_file(file, "a");
    check(read && are_same_clusters(*read, built), "a file gives back what was written");
    check(!read_cluster_mesh_file(file, "b"), "the file of another mesh gives nothing");

    const uintmax_t size = fs::file_size(file, ec);
    {
        std::fstream stream(file, std::ios::binary | std::ios::in | std::ios::out);
        stream.seekp(std::streamoff(size / 2));
        stream.put(char(0x5A));
        stream.put(char(0xA5));
    }
    check(!read_cluster_mesh_file(file, "a"), "a file with other bytes in it gives nothing");
    check(write_cluster_mesh_file(file, "a", built), "a damaged file is written anew");
    fs::resize_file(file, size - 1, ec);
    check(!ec && !read_cluster_mesh_file(file, "a"), "a file cut short gives nothing");
    fs::resize_file(file, 10, ec);
    check(!ec && !read_cluster_mesh_file(file, "a"), "nor does one cut within its start");

    check(are_same_clusters(load_or_build_cluster_mesh(source, file), built), "a mesh without a good file is built");
    const auto written_time = fs::last_write_time(file, ec);
    check(are_same_clusters(load_or_build_cluster_mesh(source, file), built), "and read the next time");
    check(fs::last_write_time(file, ec) == written_time, "a file that holds the mesh is not written again");
}

void test_shader_constants_match()
{
    std::printf("test_shader_constants_match\n");
    check_shader_constants(std::string(GI_TESTS_SHADER_DIR) + "/clusters/clusters.sh",
                           "CLUSTER_",
                           {{"CLUSTER_MAX_TRIANGLES", cluster_max_triangles},
                            {"CLUSTER_CHUNK_SIZE", cluster_chunk_size},
                            {"CLUSTER_RECORD_ROWS", cluster_record_rows},
                            {"CLUSTER_INSTANCE_ROWS", cluster_instance_rows},
                            {"CLUSTER_MAX_DRAWN", cluster_max_drawn},
                            {"CLUSTER_COUNTER_CLUSTERS", 0u},
                            {"CLUSTER_COUNTER_TRIANGLES", 1u}});
}

void run_cluster_meshes_suite(rtti::context& ctx)
{
    (void)ctx;
    RUN_CASE(test_clusters_hold_the_mesh());
    RUN_CASE(test_what_is_drawn_is_closed());
    RUN_CASE(test_far_views_draw_less());
    RUN_CASE(test_chunks_leave_out_nothing_drawn());
    RUN_CASE(test_submeshes_stay_apart());
    RUN_CASE(test_cluster_files());
    RUN_CASE(test_shader_constants_match());
}

} // namespace

REGISTER_TEST_SUITE("cluster meshes", run_cluster_meshes_suite)
