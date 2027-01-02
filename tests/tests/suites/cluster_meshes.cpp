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
 *   - a chunk is left out only when no cluster of it is drawn, for skewed and scaled placements too, and a view lists the
 *     others of each draw, and nothing for a batch whose mesh the store does not hold;
 *   - a cluster counts as facing away only when no triangle of it shows the side that is drawn, for skewed, mirrored and scaled
 *     placements, with and without perspective, and never when both sides are drawn;
 *   - the positions kept with a cluster are as near to those of the mesh as they say, and small;
 *   - a triangle is left out only when no pixel shows it, wherever its mesh stands and whatever side is culled, though the
 *     positions are rounded and the rasterizer moves its corners to a grid;
 *   - a skinned submesh has no clusters, any other has them, and the submeshes of a mesh keep theirs apart;
 *   - the clusters of a mesh with hard edges hold more vertices than triangles, so they are not left half empty;
 *   - a mesh's file gives back what was written, and nothing for another mesh's, a damaged or a missing file;
 *   - a deploy builds the files of the models that draw from clusters, once, however many there are, and a pack gives them back;
 *   - meshes that come into the pool and leave it never share an entry, one takes room in every array or in none, and what they
 *     leave is taken again;
 *   - a frame ends after the project closed, when what was drawn from clusters is still there and the settings are not;
 *   - the counts and sizes in clusters/clusters.sh are those of cluster_mesh.h and cluster_draw_list.h.
 */

#include "../tests.h"
#include "scene_asset_fixture.h"
#include "shader_constants.h"

#include <deploy/mesh_clusters.h>
#include <engine/assets/asset_manager.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/meta/rendering/mesh.hpp>
#include <engine/rendering/camera.h>
#include <engine/rendering/clusters/cluster_draw_buffers.h>
#include <engine/rendering/clusters/cluster_draw_list.h>
#include <engine/rendering/clusters/cluster_mesh.h>
#include <engine/rendering/clusters/cluster_pool.h>
#include <engine/rendering/ecs/systems/rendering_system.h>
#include <engine/rendering/material.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/mesh_triangles.h>
#include <engine/rendering/pipeline/passes/gpu_frame_counts.h>
#include <engine/rendering/pipeline/passes/pass_helpers.h>
#include <engine/settings/settings.h>

#include <filesystem/pack.h>
#include <math/matrix_scale.hpp>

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
#include <thread>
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

/// Data of @p vertex_count vertices with a position, a normal and texture coordinates.
auto make_mesh_data(uint32_t vertex_count) -> mesh::load_data
{
    mesh::load_data data;
    data.vertex_format.begin(bgfx::RendererType::Noop)
        .add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float)
        .add(bgfx::Attrib::Normal, 3, bgfx::AttribType::Float)
        .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
        .end();
    data.vertex_count = vertex_count;
    data.vertex_data.assign(size_t(data.vertex_count) * data.vertex_format.getStride(), 0u);
    data.bbox.reset();
    data.material_count = 1;
    return data;
}

void set_vertex(mesh::load_data& data, uint32_t index, const math::vec3& position, const math::vec3& normal, const math::vec2& uv)
{
    const auto pack = [&](bgfx::Attrib::Enum attribute, const math::vec4& value)
    {
        bgfx::vertexPack(&value.x, false, attribute, data.vertex_format, data.vertex_data.data(), index);
    };
    pack(bgfx::Attrib::Position, math::vec4(position, 0.0f));
    pack(bgfx::Attrib::Normal, math::vec4(normal, 0.0f));
    pack(bgfx::Attrib::TexCoord0, math::vec4(uv, 0.0f, 0.0f));
    data.bbox.add_point(position);
}

/// A closed, bumpy ball of about unit radius in rings of @p segments quads. The first and the last vertex of a ring lie at one
/// place with different texture coordinates, and so do all the vertices of each pole.
auto make_rock_data(uint32_t rings, uint32_t segments) -> mesh::load_data
{
    mesh::load_data data = make_mesh_data((rings + 1) * (segments + 1));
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
            set_vertex(data,
                       ring * (segments + 1) + segment,
                       direction * height,
                       direction,
                       {float(segment) / float(segments), float(ring) / float(rings)});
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

/// The leaves of a crown of about unit radius: loose cards of two triangles.
auto make_crown_data(uint32_t leaf_count, float leaf_size) -> mesh::load_data
{
    mesh::load_data data = make_mesh_data(leaf_count * 4);
    std::mt19937 random(5u);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    for(uint32_t leaf = 0; leaf < leaf_count; ++leaf)
    {
        const math::vec3 center(unit(random), unit(random), unit(random));
        const math::vec3 along = math::normalize(math::vec3(unit(random), unit(random), unit(random) + 0.01f));
        const math::vec3 across = math::normalize(math::cross(along, math::vec3(unit(random), unit(random) + 1.5f, unit(random))));
        const math::vec3 facing = math::cross(along, across);
        const uint32_t first = leaf * 4;
        for(uint32_t corner = 0; corner < 4; ++corner)
        {
            const bool is_along = (corner & 1u) != 0;
            const bool is_across = (corner & 2u) != 0;
            const math::vec3 place = center + (along * (is_along ? 0.5f : -0.5f) + across * (is_across ? 0.5f : -0.5f)) * leaf_size;
            set_vertex(data, first + corner, place, facing, {is_along ? 1.0f : 0.0f, is_across ? 1.0f : 0.0f});
        }
        data.triangle_data.emplace_back().indices = {first, first + 1, first + 2};
        data.triangle_data.emplace_back().indices = {first + 2, first + 1, first + 3};
    }
    data.triangle_count = uint32_t(data.triangle_data.size());
    return data;
}

/// A rock of one submesh.
void load_rock(uint32_t rings, uint32_t segments, mesh& out)
{
    mesh::load_data data = make_rock_data(rings, segments);
    add_submeshes(data, {data.triangle_count});
    require(out.load_mesh(std::move(data), false), "the rock loads");
}

/// A crown of @p leaf_count leaves.
void load_crown(uint32_t leaf_count, float leaf_size, mesh& out)
{
    mesh::load_data data = make_crown_data(leaf_count, leaf_size);
    add_submeshes(data, {data.triangle_count});
    require(out.load_mesh(std::move(data), false), "the crown loads");
}

auto get_position(mesh& source, uint32_t vertex) -> math::vec3
{
    const mesh_attribute_reader reader{source.get_vertex_format(), source.get_system_vb()};
    return math::vec3(reader.read(bgfx::Attrib::Position, vertex, math::vec4(0.0f)));
}

/// The triangles of @p cluster, one of @p source.
auto get_triangles(mesh& source, const cluster_mesh& clusters, const cluster_record& cluster) -> std::vector<cluster_corners>
{
    std::vector<cluster_corners> triangles;
    const packed_cluster words(cluster, {clusters.words.data(), clusters.words.size()});
    for(uint32_t triangle = 0; triangle < cluster.get_triangle_count(); ++triangle)
    {
        cluster_corners& corners = triangles.emplace_back();
        const cluster_triangle places = words.get_triangle(triangle);
        for(uint32_t corner = 0; corner < 3; ++corner)
        {
            require(places[corner] < cluster.get_vertex_count(), "a corner is one of the cluster's vertices");
            corners[corner] = get_position(source, words.get_vertex(places[corner]));
        }
    }
    return triangles;
}

/// A view from @p eye that sees everything.
auto make_open_view(const math::vec3& eye, float error_scale) -> cluster_view
{
    cluster_view view;
    view.planes.fill(math::vec4(0.0f, 0.0f, 0.0f, -1.0e30f));
    view.viewpoint = math::vec4(eye, 1.0f);
    view.error_scale = error_scale;
    view.near_distance = 0.01f;
    return view;
}

/// What a view draws of a mesh.
struct drawn_clusters
{
    std::vector<cluster_corners> triangles;
    std::set<uint32_t> levels;
    float largest_error = 0.0f;
};

auto draw_clusters(mesh& source, const cluster_mesh& clusters, const cluster_view& view) -> drawn_clusters
{
    drawn_clusters drawn;
    for(const cluster_record& cluster : clusters.clusters)
    {
        if(is_cluster_drawn(view, {}, clusters, cluster))
        {
            const auto triangles = get_triangles(source, clusters, cluster);
            drawn.triangles.insert(drawn.triangles.end(), triangles.begin(), triangles.end());
            drawn.levels.insert(cluster.get_level());
            drawn.largest_error = std::max(drawn.largest_error, clusters.groups[cluster.own_group].error);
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
        const auto triangles = get_triangles(source, clusters, cluster);
        const math::bbox bounds = cluster.bounds.get_bounds();
        for(const cluster_corners& corners : triangles)
        {
            outside += uint32_t(std::count_if(corners.begin(),
                                              corners.end(),
                                              [&](const math::vec3& corner)
                                              {
                                                  return !math::all(math::lessThan(bounds.min, corner)) || !math::all(math::lessThan(corner, bounds.max));
                                              }));
        }
        shrinking += clusters.groups[cluster.coarser_group].error < clusters.groups[cluster.own_group].error ? 1u : 0u;
        if(cluster.get_level() == 0)
        {
            finest.insert(finest.end(), triangles.begin(), triangles.end());
        }
    }
    check(are_same_triangles(finest, expected), "the first level holds every triangle of the mesh once");
    check_eq(outside, 0u, "a cluster's vertices lie outside of its bounds or on their sides");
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
        const drawn_clusters drawn = draw_clusters(source, clusters, make_open_view(direction * distance, 30.0f + 900.0f * std::abs(unit(random))));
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
        const size_t drawn = draw_clusters(source, clusters, make_open_view({0.0f, 0.0f, distance}, 1000.0f)).triangles.size();
        std::printf("  %6.1f: %zu of %zu triangles\n", double(distance), drawn, full);
        is_falling = is_falling && drawn <= nearer;
        nearer = drawn;
    }
    check(is_falling, "no more triangles are drawn from farther away");
    check(nearer * 50 < full, "few are from far away");
}

auto get_area(const std::vector<cluster_corners>& triangles) -> float
{
    float area = 0.0f;
    for(const cluster_corners& corners : triangles)
    {
        area += get_triangle_area(corners[0], corners[1], corners[2]);
    }
    return area;
}

void test_a_crown_keeps_its_leaves()
{
    std::printf("test_a_crown_keeps_its_leaves\n");
    constexpr float leaf_size = 0.02f;
    mesh source;
    load_crown(20000, leaf_size, source);
    const cluster_mesh clusters = build_cluster_mesh(source);
    const drawn_clusters full = draw_clusters(source, clusters, make_open_view({0.0f, 0.0f, 10.0f}, 1.0e9f));
    // An error as large as a leaf is allowed, and the crown is still a hundred times that wide.
    const drawn_clusters leaves = draw_clusters(source, clusters, make_open_view({0.0f, 0.0f, 10.0f}, 10.0f / leaf_size));
    const drawn_clusters far_away = draw_clusters(source, clusters, make_open_view({0.0f, 0.0f, 10.0f}, 1.0f));
    const float kept = get_area(leaves.triangles) / get_area(full.triangles);
    std::printf("  %zu of %zu triangles hold %.0f %% of the area, %zu from far away\n",
                leaves.triangles.size(),
                full.triangles.size(),
                double(kept) * 100.0,
                far_away.triangles.size());
    check_eq(full.triangles.size(), size_t(source.get_lod_face_count(0)), "a close view draws every leaf");
    check(kept >= 0.69f, "leaves that would not be missed one by one stay while the crown is wide");
    check(far_away.triangles.size() * 20 < full.triangles.size(), "a crown of a few pixels loses most");
}

auto make_random_vector(std::mt19937& random) -> math::vec3
{
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    const float x = unit(random);
    const float y = unit(random);
    return {x, y, unit(random)};
}

/// A skewed placement near the origin, mirrored about every other time, whose axes are scaled by up to
/// 10 ^ @p most_scale_power, or down by as much.
auto make_random_placement(std::mt19937& random, float most_scale_power) -> math::mat4
{
    std::uniform_real_distribution<float> power(-most_scale_power, most_scale_power);
    math::mat4 world(1.0f);
    for(int axis = 0; axis < 3; ++axis)
    {
        world[axis] = math::vec4(make_random_vector(random) * std::pow(10.0f, power(random)), 0.0f);
    }
    world[3] = math::vec4(make_random_vector(random) * 5.0f, 1.0f);
    return world;
}

/// Boxes of all sizes, flat ones and single points among them.
void test_boxes_hold_what_they_are_of()
{
    std::printf("test_boxes_hold_what_they_are_of\n");
    std::mt19937 random(31u);
    std::uniform_real_distribution<float> power(-30.0f, 30.0f);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    uint32_t cut = 0;
    uint32_t tight = 0;
    uint32_t loose = 0;
    for(uint32_t i = 0; i < 4000; ++i)
    {
        math::vec3 size = math::abs(make_random_vector(random)) * std::pow(10.0f, power(random));
        for(int axis = 0; axis < 3; ++axis)
        {
            size[axis] *= unit(random) < 0.3f ? 0.0f : 1.0f;
        }
        const float largest = std::max({size.x, size.y, size.z});
        const math::vec3 low = make_random_vector(random) * largest * 3.0f;
        const math::bbox held(low, low + size);
        const cluster_box box = cluster_box::make(held);
        const math::bbox bounds = box.get_bounds();
        cut += bounds.contains_point(held.min) && bounds.contains_point(held.max) ? 0u : 1u;
        // A step is between a 254th and a 127th of the largest half size.
        const math::vec3 added = box.get_half_sizes() - size * 0.5f;
        tight += std::min({added.x, added.y, added.z}) < largest * 0.5f / 255.0f ? 1u : 0u;
        loose += largest > 0.0f && std::max({added.x, added.y, added.z}) > largest * 0.5f * 2.0f / 126.0f ? 1u : 0u;
    }
    check_eq(cut, 0u, "a box leaves out a part of what it is of");
    check_eq(tight, 0u, "a box has less than a step of room around what it is of");
    check_eq(loose, 0u, "a box has more than two steps of room around what it is of");
}

/// A placed box is tested as its corners are, however it is turned and skewed.
void test_a_view_sees_boxes()
{
    std::printf("test_a_view_sees_boxes\n");
    std::mt19937 random(37u);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    uint32_t wrong = 0;
    uint32_t seen = 0;
    constexpr uint32_t samples = 4000;
    for(uint32_t i = 0; i < samples; ++i)
    {
        const math::vec3 low = make_random_vector(random);
        const cluster_box box = cluster_box::make({low, low + math::abs(make_random_vector(random))});
        const cluster_placement placement = cluster_placement::make(make_random_placement(random, 0.5f), math::vec3(0.0f));
        cluster_view view = make_open_view(math::vec3(0.0f), 1.0f);
        view.planes[0] = math::vec4(math::normalize(make_random_vector(random) + math::vec3(0.001f)), 8.0f * unit(random));
        float nearest = std::numeric_limits<float>::max();
        float size = 0.0f;
        for(const math::vec3& corner : box.get_bounds().get_corners())
        {
            const math::vec3 placed(placement.world * math::vec4(corner, 1.0f));
            nearest = std::min(nearest, math::dot(math::vec3(view.planes[0]), placed) + view.planes[0].w);
            size = std::max(size, math::length(placed));
        }
        const bool is_seen = view.sees(placement.place(box));
        seen += is_seen ? 1u : 0u;
        // Nothing is asked of one that touches the plane.
        wrong += std::abs(nearest) > size * 1.0e-5f && is_seen != (nearest < 0.0f) ? 1u : 0u;
    }
    check_eq(wrong, 0u, "boxes are seen that lie outside of a plane, or the other way round");
    check(seen > samples / 5 && seen < samples * 4 / 5, "some are seen and some are not");
}

void test_extents_leave_out_nothing_drawn()
{
    std::printf("test_extents_leave_out_nothing_drawn\n");
    mesh source;
    load_rock(120, 200, source);
    const cluster_mesh clusters = build_cluster_mesh(source);
    std::mt19937 random(11u);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    uint32_t lost = 0;
    uint32_t left_out = 0;
    uint32_t outside_scale = 0;
    for(uint32_t i = 0; i < 200; ++i)
    {
        math::mat4 world = make_random_placement(random, 1.0f);
        const math::vec3 origin = make_random_vector(random) * 100.0f;
        world[3] += math::vec4(origin, 0.0f);
        const cluster_placement placement = cluster_placement::make(world, origin);
        const math::vec3 direction = math::normalize(make_random_vector(random) + math::vec3(0.0f, 0.0f, 0.001f));
        outside_scale += math::length(math::vec3(world * math::vec4(direction, 0.0f))) > placement.scale * 1.0001f ? 1u : 0u;

        cluster_view view = make_open_view(make_random_vector(random) * 20.0f, 1000.0f * std::abs(unit(random)));
        for(size_t plane = 0; plane < 2; ++plane)
        {
            view.planes[plane] = math::vec4(math::normalize(make_random_vector(random) + math::vec3(0.001f)), 5.0f * unit(random));
        }
        // What a larger allowance draws is kept by a view that may take one.
        cluster_view raised = view;
        raised.error_scale /= std::pow(cluster_most_coarsening, float(i % 10) / 9.0f);
        std::vector<bool> are_drawn;
        std::vector<bool> are_drawn_raised;
        for(const cluster_record& cluster : clusters.clusters)
        {
            are_drawn.push_back(is_cluster_drawn(view, placement, clusters, cluster));
            are_drawn_raised.push_back(is_cluster_drawn(raised, placement, clusters, cluster));
        }
        const auto test_extent = [&](const cluster_extent& extent, uint32_t first_cluster, uint32_t cluster_count)
        {
            const auto has_any = [&](const std::vector<bool>& drawn)
            {
                return std::find(drawn.begin() + first_cluster, drawn.begin() + first_cluster + cluster_count, true) !=
                       drawn.begin() + first_cluster + cluster_count;
            };
            const float least_coarsening = get_least_coarsening(view, placement, extent);
            const bool is_seen = view.sees(placement.place(extent.bounds));
            const bool is_kept = is_seen && least_coarsening <= 1.0f;
            lost += has_any(are_drawn) && !is_kept ? 1u : 0u;
            lost += has_any(are_drawn_raised) && !(is_seen && least_coarsening <= cluster_most_coarsening) ? 1u : 0u;
            left_out += is_kept ? 0u : 1u;
        };
        for(const cluster_chunk& chunk : clusters.chunks)
        {
            test_extent(chunk.extent, chunk.first_cluster, chunk.cluster_count);
        }
        for(const cluster_range& range : clusters.ranges)
        {
            test_extent(range.extent, clusters.chunks[range.first_chunk].first_cluster, range.cluster_count);
        }
    }
    check_eq(lost, 0u, "chunks or ranges with a drawn cluster are left out");
    check(left_out > 0, "some are left out");
    check_eq(outside_scale, 0u, "a placement stretches a direction by more than its scale");
}

/// The view of a map without perspective, as a cascade of the sun is.
void test_a_flat_map_keeps_one_detail()
{
    std::printf("test_a_flat_map_keeps_one_detail\n");
    mesh source;
    load_rock(120, 200, source);
    const cluster_mesh clusters = build_cluster_mesh(source);
    const math::vec3 origin(50.0f, 0.0f, 0.0f);
    const math::frustum around(math::bbox(-10.0f, -10.0f, -10.0f, 10.0f, 10.0f, 10.0f));
    const auto make_map_view = [&](const math::vec3& from, float texel)
    {
        return cluster_view::make(around, from, {0.0f, 1.0f, 0.0f, 0.0f}, 1.0f / texel, 0.0f, {});
    };
    const cluster_view fine = make_map_view(origin, 0.001f);
    const auto make_cube_at = [](const math::vec3& center) -> cluster_placed_box
    {
        return {center, {math::vec3(1.0f, 0.0f, 0.0f), math::vec3(0.0f, 1.0f, 0.0f), math::vec3(0.0f, 0.0f, 1.0f)}};
    };
    cluster_view in_part = make_map_view(origin, 0.001f);
    math::mat4 to_clip = math::scale(math::mat4(1.0f), math::vec3(0.05f, 0.05f, 0.05f));
    to_clip[3].x = 2.5f;
    constexpr uint32_t side = 1024;
    in_part.raster.view_proj = to_clip;
    in_part.raster.size = math::vec2(float(side));
    const auto high = make_cube_at({-50.0f, 6.0f, 0.0f});
    const auto low = make_cube_at({-50.0f, -6.0f, 0.0f});
    check(in_part.sees(high) && in_part.sees(low), "a map sees all in its frustum");
    // The cube covers clip y 0.25 to 0.35.
    const float uv_from_offset[16] = {0.025f, 0.0f, 0.0f, 0.0f, 0.0f, -0.025f, 0.0f, 0.0f, 0.0f, 0.0f, 0.05f, 0.0f, 1.75f, 0.5f, 0.0f, 1.0f};
    auto& part = in_part.raster.part.emplace();
    part.placement = raster_placement::make(uv_from_offset, origin, 1.0f / float(side));
    part.tiles.add(part.placement.get_rect(high.center, high.half_edges));
    check(in_part.sees(high) && !in_part.sees(low), "and drawn in part only what lies there");
    uint32_t range_count = 0;
    in_part.raster.for_each_drawn_range(
        [&](uint32_t first, uint32_t count)
        {
            ++range_count;
            check(first <= 640u * side && first + count >= 692u * side && count <= side * side / 4u,
                  "whose rows count from the least y of clip space on");
        });
    check_eq(range_count, 1u, "a part without a gap is one block of rows");
    check(fine.sees(make_cube_at({-50.0f, 0.0f, 0.0f})) && !fine.sees(make_cube_at({0.0f, 0.0f, 0.0f})),
          "a map sees what is in its frustum, whose planes are moved to the origin");

    size_t finer = source.get_lod_face_count(0);
    bool is_falling = true;
    bool is_closed = true;
    bool is_within = true;
    for(const float texel : {0.001f, 0.01f, 0.05f, 0.2f})
    {
        const cluster_view view = make_map_view(math::vec3(0.0f), texel);
        const drawn_clusters drawn = draw_clusters(source, clusters, view);
        is_falling = is_falling && drawn.triangles.size() <= finer;
        is_closed = is_closed && !drawn.triangles.empty() && count_open_edges(drawn.triangles) == 0;
        is_within = is_within && drawn.largest_error <= texel;
        finer = drawn.triangles.size();
    }
    check(is_falling, "a map of larger texels draws no more triangles");
    check(is_closed, "what it draws has no holes");
    check(is_within, "nothing it draws is off by more than the texels allow");
}

void test_a_mesh_loaded_again_is_left_out()
{
    std::printf("test_a_mesh_loaded_again_is_left_out\n");
    const cluster_store store;
    const math::mat4 world(1.0f);
    batch_group batch;
    batch.key.mesh_ptr = std::make_shared<mesh>();
    batch.add_instance(batch_instance(&world));
    cluster_draw_list list;
    list.add_batch(store, batch, cull_type::none);
    check(batch.instances.empty() && list.get_instances().empty() && list.get_draw_count() == 0, "a batch whose mesh the store does not hold draws nothing");
}

/// As the pieces of a destructible: a game could only build its clusters while it is played.
void test_a_mesh_without_a_file_has_no_clusters()
{
    std::printf("test_a_mesh_without_a_file_has_no_clusters\n");
    const auto handle = test::publish_mesh("test/cluster_meshes/made_in_play", test::make_shape_data(mesh_shape_kind::cube));
    cluster_store store;
    const auto* stored = store.find_or_open(*handle.get(),
                                            [&]() -> const asset_handle<mesh>&
                                            {
                                                return handle;
                                            });
    check(stored == nullptr && store.get_opening_meshes() == 0, "a mesh that no compiled file holds has none built");
}

void test_a_view_lists_what_it_may_draw()
{
    std::printf("test_a_view_lists_what_it_may_draw\n");
    mesh source;
    load_rock(120, 200, source);
    stored_clusters stored;
    stored.clusters = std::make_shared<const cluster_mesh>(build_cluster_mesh(source));
    stored.first_chunk = 1000;
    const cluster_mesh& clusters = *stored.clusters;
    const math::vec3 origin(50.0f, 0.0f, 0.0f);
    cluster_view view = make_open_view({0.0f, 0.0f, 4.0f}, 500.0f);
    view.origin = origin;
    cluster_draw_list list;
    list.fill(view,
              {UINT32_MAX, UINT32_MAX},
              [&]()
              {
                  // The first draw has two instances, the second one.
                  for(uint32_t i = 0; i < 3; ++i)
                  {
                      if(i != 1)
                      {
                          list.begin_draw({.cull = cull_type::none, .may_fill = i == 2, .vertex_stride = 44});
                      }
                      const math::mat4 world = math::translate(math::mat4(1.0f), origin + math::vec3(0.0f, 0.0f, -20.0f * float(i)));
                      const math::mat4 prev_world = math::translate(world, math::vec3(1.0f, 0.0f, 0.0f));
                      list.add(stored, 0, world, {.prev_world = i == 1 ? &prev_world : nullptr, .model_slot = 65536 + i});
                  }
              });
    require(list.get_draw_count() == 2 && list.get_instances().size() == 3, "every draw and every instance is listed");
    uint32_t cluster_count = 0;
    uint64_t triangle_count = 0;
    std::array<uint64_t, 3> listed{};
    uint32_t chunk_count = 0;
    for(const cluster_range_draw& drawn : list.get_ranges())
    {
        require(drawn.instance < 3 && drawn.chunk_count <= cluster_range_size, "what is listed is of a listed instance, for one thread group");
        chunk_count += drawn.chunk_count;
        uint32_t held = 0;
        for(const cluster_range& range : clusters.ranges)
        {
            const uint32_t first_chunk = stored.first_chunk + range.first_chunk;
            if(first_chunk >= drawn.first_chunk && first_chunk < drawn.first_chunk + drawn.chunk_count)
            {
                held += range.chunk_count;
                cluster_count += range.cluster_count;
                listed[drawn.instance] += range.triangle_count;
            }
        }
        check_eq(drawn.chunk_count, held, "it holds whole ranges of the mesh");
    }
    check(list.get_ranges().size() < 3 * clusters.ranges.size(), "ranges that follow one another are listed as one");
    for(uint64_t& triangles : listed)
    {
        triangles = std::min<uint64_t>(triangles, clusters.submeshes[0].triangle_count);
        triangle_count += triangles;
    }
    check_eq(list.get_cluster_count(), cluster_count, "the list counts the clusters of its ranges");
    check_eq(list.get_chunk_count(), chunk_count, "their chunks");
    check(list.get_triangle_count() == triangle_count, "and the most triangles an instance shows of them");
    check(listed[2] > 0 && list.get_fillable_triangle_count() == listed[2], "those of draws that compute shaders may draw also by themselves");
    for(uint32_t i = 0; i < 3; ++i)
    {
        cluster_view moved = view;
        moved.viewpoint.z += 20.0f * float(i);
        const size_t drawn = draw_clusters(source, clusters, moved).triangles.size();
        const cluster_instance& instance = list.get_instances()[i];
        check_eq(instance.draw, i / 2, "an instance tells its draw");
        check(instance.world[2].w == -20.0f * float(i), "an instance stands where it is, seen from the origin");
        check(drawn > 0 && drawn <= listed[i], "an instance has room for what is drawn of it");
        check_eq(instance.flags & cluster_flag_may_fill, i == 2 ? cluster_flag_may_fill : 0u, "it tells whether compute shaders may draw its triangles");
        check_eq(instance.flags >> cluster_vertex_words_shift, 11u | i << 8u, "the words of its vertices, and the low bits of its model's slot");
    }
    const auto extra_rows = list.get_extra_rows();
    require(extra_rows.size() == 3, "only the instance that moves has extra rows");
    check_eq(list.get_instances()[1].extra_row, 3 * cluster_instance_rows + 3, "they follow the rows of all instances, its values after its matrix");
    check(extra_rows[0].w == 1.0f && extra_rows[2].w == -20.0f, "and hold where it stood, seen from the same origin");
    list.clear();
    check(list.get_instances().empty() && list.get_draw_count() == 0 && list.get_ranges().empty() && list.get_cluster_count() == 0 && list.get_triangle_count() == 0 &&
              list.get_fillable_triangle_count() == 0,
          "a cleared list is empty");
}

void test_small_meshes_are_listed_apart()
{
    std::printf("test_small_meshes_are_listed_apart\n");
    mesh small_source;
    load_rock(6, 8, small_source);
    stored_clusters small_mesh;
    small_mesh.clusters = std::make_shared<const cluster_mesh>(build_cluster_mesh(small_source));
    small_mesh.first_chunk = 70;
    require(small_mesh.clusters->ranges.size() == 1 && small_mesh.clusters->ranges[0].chunk_count == 1, "a small mesh has one range of one chunk");
    mesh large_source;
    load_rock(120, 200, large_source);
    stored_clusters large_mesh;
    large_mesh.clusters = std::make_shared<const cluster_mesh>(build_cluster_mesh(large_source));
    cluster_draw_list list;
    list.fill(make_open_view({0.0f, 0.0f, 4.0f}, 500.0f),
              {UINT32_MAX, UINT32_MAX},
              [&]()
              {
                  list.begin_draw({});
                  list.add(small_mesh, 0, math::mat4(1.0f));
                  list.add(large_mesh, 0, math::mat4(1.0f));
                  list.add(small_mesh, 0, math::translate(math::mat4(1.0f), math::vec3(0.0f, 0.0f, -500.0f)));
              });
    const auto lone = list.get_lone_ranges();
    require(lone.size() == 2, "each instance of it is listed apart, however far it is");
    check(lone[0].instance == 0 && lone[1].instance == 2 && lone[0].first_chunk == 70 && lone[1].first_chunk == 70, "with its own place");
    uint32_t chunk_count = uint32_t(lone.size());
    uint32_t others = 0;
    for(const cluster_range_draw& range : list.get_ranges())
    {
        others += range.instance != 1 ? 1 : 0;
        chunk_count += range.chunk_count;
    }
    check(!list.get_ranges().empty() && others == 0, "the ranges of a large mesh are not");
    check_eq(list.get_chunk_count(), chunk_count, "the chunks of both count");
    check(list.get_cluster_count() > 2 * small_mesh.clusters->ranges[0].cluster_count, "and so do their clusters");
    list.clear();
    check(list.get_lone_ranges().empty() && list.get_chunk_count() == 0, "a cleared list has none");
}

void test_a_list_too_large_takes_coarser_clusters()
{
    std::printf("test_a_list_too_large_takes_coarser_clusters\n");
    mesh source;
    load_rock(120, 200, source);
    stored_clusters stored;
    stored.clusters = std::make_shared<const cluster_mesh>(build_cluster_mesh(source));
    const cluster_view view = make_open_view({0.0f, 0.0f, 4.0f}, 5000.0f);
    cluster_draw_list list;
    const auto add = [&]()
    {
        list.begin_draw({});
        list.add(stored, 0, math::mat4(1.0f));
    };
    list.fill(view, {UINT32_MAX, UINT32_MAX}, add);
    const uint32_t clusters = list.get_cluster_count();
    const uint64_t triangles = list.get_triangle_count();
    check(list.get_most_coarsening() == 1.0f && clusters > 0, "a list with room keeps the error allowance");
    list.fill(view, {clusters, uint32_t(triangles)}, add);
    check(list.get_most_coarsening() == 1.0f, "so does one that just fits");
    list.fill(view, {clusters, uint32_t(triangles) - 1}, add);
    check(list.get_most_coarsening() > 1.0f, "one with too many triangles may take a larger error");
    check(list.get_instances().size() == 1 && list.get_cluster_count() == clusters, "it lists each instance once, and counts what the view may see");
    const auto ranges = list.get_ranges();
    std::set<uint32_t> listed;
    uint32_t chunk_count = 0;
    for(const cluster_range_draw& range : ranges)
    {
        listed.insert(range.first_chunk);
        chunk_count += range.chunk_count;
    }
    check(list.get_view_range_count() < ranges.size() && listed.size() == ranges.size(), "the ranges of larger errors follow, each listed once");
    check_eq(list.get_chunk_count(), chunk_count, "their chunks count too");
    list.fill(view, {clusters - 1, UINT32_MAX}, add);
    check(list.get_most_coarsening() > 1.0f, "so may one with too many clusters");
    list.fill(view, {UINT32_MAX, UINT32_MAX}, add);
    check(list.get_most_coarsening() == 1.0f && list.get_cluster_count() == clusters, "the next list starts anew");
}

void test_a_jittered_view_stands_still()
{
    std::printf("test_a_jittered_view_stands_still\n");
    constexpr uint32_t samples = 8;
    const usize32_t size{640, 360};
    camera cam;
    cam.set_viewport_size(size);
    cam.set_aspect_ratio(float(size.width) / float(size.height));
    cam.look_at({3.0f, 2.0f, -5.0f}, {0.0f, 0.0f, 0.0f});
    cam.set_aa_data(size, 1, samples, 1.5f);
    const auto first = cluster_view::make(cam, cam, size, 1.0f);
    uint32_t moved = 0;
    uint32_t cut = 0;
    for(uint32_t frame = 0; frame < samples; ++frame)
    {
        cam.set_aa_data(size, frame, samples, 1.5f);
        const auto view = cluster_view::make(cam, cam, size, 1.0f);
        for(size_t i = 0; i < view.planes.size(); ++i)
        {
            moved += math::length(view.planes[i] - first.planes[i]) > 1.0e-4f ? 1u : 0u;
        }
        // The corners of the picture, halfway to the far plane, are seen wherever the jitter moves them.
        const math::mat4 to_world = glm::inverse(cam.get_view_projection_relative().get_matrix());
        for(uint32_t corner = 0; corner < 4; ++corner)
        {
            const math::vec4 at = to_world * math::vec4(corner & 1u ? 1.0f : -1.0f, corner & 2u ? 1.0f : -1.0f, 0.01f, 1.0f);
            cut += view.sees({math::vec3(at) / at.w, {}}) ? 0u : 1u;
        }
    }
    check_eq(moved, 0u, "the jitter does not move what the clusters are culled by");
    check_eq(cut, 0u, "and none of the picture is cut off");
}

/// How views see the clusters of a mesh from behind.
struct clusters_from_behind
{
    uint32_t clusters = 0;
    /// Those no triangle of which shows the side that is drawn.
    uint32_t hidden = 0;
    /// Those cluster_facing leaves out, and the ones of them with a triangle that shows.
    uint32_t left_out = 0;
    uint32_t lost = 0;
};

/// Whether @p view sees a triangle of @p triangles, placed at @p world, from the side that a draw culling @p cull shows.
auto shows_triangle(const std::vector<cluster_corners>& triangles, const cluster_view& view, const math::mat4& world, cull_type cull)
    -> bool
{
    const float turn = cull == cull_type::counter_clockwise ? 1.0f : -1.0f;
    return std::any_of(triangles.begin(),
                       triangles.end(),
                       [&](const cluster_corners& corners)
                       {
                           std::array<math::vec3, 3> placed;
                           for(size_t corner = 0; corner < 3; ++corner)
                           {
                               placed[corner] = math::vec3(world * math::vec4(corners[corner], 1.0f));
                           }
                           const math::vec3 normal = math::cross(placed[1] - placed[0], placed[2] - placed[0]) * turn;
                           const math::vec3 back = math::vec3(view.viewpoint) - placed[0] * view.viewpoint.w;
                           return math::dot(normal, back) > 1.0e-4f * math::length(normal) * math::length(back);
                       });
}

void test_clusters_that_face_away()
{
    std::printf("test_clusters_that_face_away\n");
    mesh source;
    load_rock(120, 200, source);
    const cluster_mesh clusters = build_cluster_mesh(source);
    std::vector<std::vector<cluster_corners>> triangles;
    for(const cluster_record& cluster : clusters.clusters)
    {
        triangles.push_back(get_triangles(source, clusters, cluster));
    }
    std::mt19937 random(23u);
    std::map<cull_type, clusters_from_behind> seen;
    uint32_t mirrored = 0;
    uint32_t left_out_of_both = 0;
    for(uint32_t i = 0; i < 90; ++i)
    {
        const math::mat4 world = make_random_placement(random, 0.5f);
        mirrored += math::is_mirrored(world) ? 1u : 0u;
        cluster_view view = make_open_view(make_random_vector(random) * 8.0f, 1000.0f);
        if(i % 3 == 0)
        {
            view.viewpoint = math::vec4(make_random_vector(random), 0.0f);
        }
        const auto both = cluster_facing::make(view, world, cull_type::none);
        for(const cluster_record& cluster : clusters.clusters)
        {
            left_out_of_both += both.is_away(cluster.bounds, cluster.cone) ? 1u : 0u;
        }
        for(const cull_type cull : {cull_type::counter_clockwise, cull_type::clockwise})
        {
            const auto facing = cluster_facing::make(view, world, cull);
            clusters_from_behind& side = seen[cull];
            for(size_t cluster = 0; cluster < triangles.size(); ++cluster)
            {
                const bool is_shown = shows_triangle(triangles[cluster], view, world, cull);
                const bool is_left_out = facing.is_away(clusters.clusters[cluster].bounds, clusters.clusters[cluster].cone);
                ++side.clusters;
                side.hidden += is_shown ? 0u : 1u;
                side.left_out += is_left_out ? 1u : 0u;
                side.lost += is_left_out && is_shown ? 1u : 0u;
            }
        }
    }
    check(mirrored > 20 && mirrored < 70, "some placements mirror the mesh and some do not");
    check_eq(left_out_of_both, 0u, "a draw of both sides leaves out a cluster");
    for(const auto& [cull, side] : seen)
    {
        std::printf("  %u clusters, %u show nothing, %u of them left out\n", side.clusters, side.hidden, side.left_out);
        check_eq(side.lost, 0u, "clusters are left out that show a triangle");
        check(side.left_out * 2 > side.hidden, "most of the clusters that show nothing are left out");
    }

    // A wall 8 by 8 that faces along z, with a cutoff a little over that of a flat one.
    const cluster_box wall = cluster_box::make({math::vec3(-4.0f, -4.0f, 0.0f), math::vec3(4.0f, 4.0f, 0.0f)});
    const cluster_cone toward_z{127u << 16u | 2u << 24u};
    const auto is_wall_away = [&](float eye)
    {
        const cluster_view view = make_open_view({0.0f, 0.0f, eye}, 1.0f);
        return cluster_facing::make(view, math::mat4(1.0f), cull_type::counter_clockwise).is_away(wall, toward_z);
    };
    check(is_wall_away(-0.5f) != is_wall_away(0.5f), "a flat wall is left out from close behind it, and from there alone");

    math::mat4 flattened(1.0f);
    flattened[2] = math::vec4(0.0f);
    const auto none = cluster_facing::make(make_open_view({0.0f, 0.0f, 4.0f}, 1.0f), flattened, cull_type::counter_clockwise);
    check(none.viewpoint == math::vec4(0.0f), "a flattened mesh has no side to leave out");
}

void test_kept_positions_are_near()
{
    std::printf("test_kept_positions_are_near\n");
    mesh rock;
    load_rock(120, 200, rock);
    mesh crown;
    load_crown(20000, 0.02f, crown);
    for(mesh* source : {&rock, &crown})
    {
        const cluster_mesh clusters = build_cluster_mesh(*source);
        uint32_t off = 0;
        uint32_t too_wide = 0;
        uint32_t coarse = 0;
        size_t triangles = 0;
        for(const cluster_record& cluster : clusters.clusters)
        {
            const packed_cluster words(cluster, {clusters.words.data(), clusters.words.size()});
            const cluster_widths widths = cluster_widths::unpack(cluster.widths);
            too_wide += widths.position[0] + widths.position[1] + widths.position[2] > 32 ? 1u : 0u;
            // The step is a small part of the cluster, of a triangle, or of the error that does not show where it is drawn.
            const float error = clusters.groups[cluster.own_group].error;
            float side = 0.0f;
            for(uint32_t triangle = 0; triangle < cluster.get_triangle_count(); ++triangle)
            {
                const cluster_triangle corners = words.get_triangle(triangle);
                side = std::max(side, math::distance(words.get_position(corners[0]), words.get_position(corners[1])));
            }
            const float most_step = std::max({math::length(cluster.bounds.get_half_sizes()) * 2.0f / 1000.0f, side * 0.05f, error * 0.1f});
            coarse += cluster.position_step > most_step ? 1u : 0u;
            triangles += cluster.get_triangle_count();
            for(uint32_t vertex = 0; vertex < cluster.get_vertex_count(); ++vertex)
            {
                const math::vec3 kept = words.get_position(vertex);
                const math::vec3 real = get_position(*source, words.get_vertex(vertex));
                const math::vec3 apart = math::abs(kept - real);
                off += std::max({apart.x, apart.y, apart.z}) > cluster.position_step * 0.501f + 1.0e-6f ? 1u : 0u;
            }
        }
        std::printf("  %.1f bytes a triangle\n", double(clusters.words.size() * sizeof(uint32_t)) / double(triangles));
        check_eq(off, 0u, "positions are farther from the mesh's than half a step");
        check_eq(too_wide, 0u, "positions take more bits than are read at once");
        check_eq(coarse, 0u, "steps are too coarse to tell what shows");
    }
}

/// Whether a pixel of a target of @p size shows the triangle @p corners, in pixels: its center lies inside, and the triangle does
/// not have the winding @p culled_winding.
auto covers_a_pixel(const std::array<glm::dvec2, 3>& corners, const math::vec2& size, float culled_winding) -> bool
{
    const auto cross = [](const glm::dvec2& a, const glm::dvec2& b)
    {
        return a.x * b.y - a.y * b.x;
    };
    const double area = cross(corners[1] - corners[0], corners[2] - corners[0]);
    if(area == 0.0 || area * double(culled_winding) > 0.0)
    {
        return false;
    }
    const glm::dvec2 low = glm::max(glm::floor(glm::min(corners[0], glm::min(corners[1], corners[2]))), glm::dvec2(0.0));
    const glm::dvec2 high = glm::min(glm::ceil(glm::max(corners[0], glm::max(corners[1], corners[2]))), glm::dvec2(size));
    for(double y = low.y + 0.5; y < high.y; y += 1.0)
    {
        for(double x = low.x + 0.5; x < high.x; x += 1.0)
        {
            bool is_inside = true;
            for(size_t corner = 0; corner < 3; ++corner)
            {
                const glm::dvec2 edge = corners[(corner + 1) % 3] - corners[corner];
                is_inside = is_inside && cross(edge, glm::dvec2(x, y) - corners[corner]) * area >= 0.0;
            }
            if(is_inside)
            {
                return true;
            }
        }
    }
    return false;
}

void test_triangles_that_show_are_kept()
{
    std::printf("test_triangles_that_show_are_kept\n");
    mesh rock;
    load_rock(60, 100, rock);
    mesh crown;
    load_crown(8000, 0.05f, crown);
    const cluster_mesh rock_clusters = build_cluster_mesh(rock);
    const cluster_mesh crown_clusters = build_cluster_mesh(crown);
    std::mt19937 random(31u);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    // A rasterizer with 256 steps a pixel moves a corner by half a step at most.
    std::uniform_real_distribution<double> grid(-1.0 / 512.0, 1.0 / 512.0);
    uint32_t lost = 0;
    uint32_t shown = 0;
    uint32_t kept = 0;
    uint32_t tested = 0;
    for(uint32_t i = 0; i < 60; ++i)
    {
        mesh& source = i % 2 == 0 ? rock : crown;
        const cluster_mesh& clusters = i % 2 == 0 ? rock_clusters : crown_clusters;
        const bool has_eye = i % 3 != 0;
        const math::vec2 size(160.0f, 90.0f);
        math::mat4 world = make_random_placement(random, 0.3f);
        world[3] = math::vec4(unit(random) * 3.0f, unit(random) * 2.0f, 3.0f + 40.0f * std::abs(unit(random)), 1.0f);
        cluster_raster raster;
        raster.size = size;
        raster.slack = 1.0f / 256.0f;
        raster.view_proj = has_eye ? glm::perspectiveLH(1.0f, size.x / size.y, 0.05f, 200.0f) : glm::orthoLH(-6.0f, 6.0f, -3.4f, 3.4f, 0.0f, 200.0f);
        const float culled_winding = float(int(i / 6 % 3)) - 1.0f;
        const glm::dmat4 to_clip = glm::dmat4(raster.view_proj) * glm::dmat4(world);
        for(const cluster_record& cluster : clusters.clusters)
        {
            const packed_cluster words(cluster, {clusters.words.data(), clusters.words.size()});
            const cluster_triangle_test test(raster, world, words, culled_winding);
            for(uint32_t triangle = 0; triangle < cluster.get_triangle_count(); ++triangle)
            {
                std::array<glm::dvec2, 3> real;
                std::array<math::vec2, 3> placed;
                bool is_before_eye = true;
                const cluster_triangle places = words.get_triangle(triangle);
                for(size_t corner = 0; corner < 3; ++corner)
                {
                    const glm::dvec4 clip = to_clip * glm::dvec4(glm::dvec3(get_position(source, words.get_vertex(places[corner]))), 1.0);
                    is_before_eye = is_before_eye && clip.w > 0.05;
                    real[corner] = (glm::dvec2(clip) / clip.w * 0.5 + 0.5) * glm::dvec2(size) + glm::dvec2(grid(random), grid(random));
                    placed[corner] = test.place(words.get_position(places[corner]));
                }
                const bool is_kept = test.shows(placed[0], placed[1], placed[2]);
                const bool is_shown = is_before_eye && covers_a_pixel(real, size, culled_winding);
                ++tested;
                shown += is_shown ? 1u : 0u;
                // One that reaches behind the eye always stays: its corners have no place in the view.
                kept += is_kept && is_before_eye ? 1u : 0u;
                lost += is_shown && !is_kept ? 1u : 0u;
            }
        }
    }
    std::printf("  %u of %u triangles show, %u are kept\n", shown, tested, kept);
    check_eq(lost, 0u, "triangles are left out that a pixel shows");
    check(shown > 1000 && kept < shown * 2, "few are kept that no pixel shows");
}

void test_submeshes_stay_apart()
{
    std::printf("test_submeshes_stay_apart\n");
    mesh::load_data data = make_rock_data(80, 120);
    const uint32_t few = 100;
    const uint32_t part = data.triangle_count / 3;
    const uint32_t rest = data.triangle_count - 2 * part - few - 1;
    add_submeshes(data, {part, part, rest, few, 1});
    data.submeshes[1].skinned = true;
    mesh source;
    require(source.load_mesh(std::move(data), false), "the rock of five submeshes loads");
    const cluster_mesh clusters = build_cluster_mesh(source);
    require(clusters.submeshes.size() == 5, "every submesh keeps its place");
    check(clusters.get_ranges(1).empty(), "a skinned submesh has no clusters");
    uint32_t next_cluster = 0;
    uint32_t next_chunk = 0;
    bool are_in_order = true;
    bool are_counted = true;
    for(const auto& [submesh, triangles] : std::vector<std::pair<uint32_t, uint32_t>>{{0u, part}, {2u, rest}, {3u, few}, {4u, 1u}})
    {
        uint32_t finest = 0;
        for(const cluster_range& range : clusters.get_ranges(submesh))
        {
            are_in_order = are_in_order && range.first_chunk == next_chunk && range.chunk_count <= cluster_range_size;
            next_chunk += range.chunk_count;
            const uint32_t first_cluster = next_cluster;
            const uint32_t level = clusters.clusters[first_cluster].get_level();
            uint32_t held = 0;
            for(uint32_t i = range.first_chunk; i < next_chunk; ++i)
            {
                const cluster_chunk& chunk = clusters.chunks[i];
                are_in_order = are_in_order && chunk.first_cluster == next_cluster && chunk.cluster_count <= cluster_chunk_size;
                next_cluster += chunk.cluster_count;
                for(uint32_t k = chunk.first_cluster; k < next_cluster; ++k)
                {
                    held += clusters.clusters[k].get_triangle_count();
                    are_in_order = are_in_order && clusters.clusters[k].get_level() == level;
                }
            }
            are_counted = are_counted && range.cluster_count == next_cluster - first_cluster && range.triangle_count == held;
            finest += level == 0 ? held : 0u;
        }
        check_eq(finest, triangles, "a submesh's first level holds its triangles");
        check_eq(clusters.submeshes[submesh].triangle_count, triangles, "which it counts");
    }
    check(are_in_order && next_chunk == clusters.chunks.size() && next_cluster == clusters.clusters.size(),
          "each cluster lies in one chunk and each chunk in one range, of one level");
    check(are_counted, "a range counts its clusters and their triangles");
}

template<typename T>
auto are_same_bytes(const std::vector<T>& a, const std::vector<T>& b) -> bool
{
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0;
}

auto are_same_clusters(const cluster_mesh& a, const cluster_mesh& b) -> bool
{
    return are_same_bytes(a.submeshes, b.submeshes) && are_same_bytes(a.ranges, b.ranges) && are_same_bytes(a.chunks, b.chunks) &&
           are_same_bytes(a.groups, b.groups) && are_same_bytes(a.clusters, b.clusters) && are_same_bytes(a.words, b.words);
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

void test_a_faceted_mesh_fills_its_clusters()
{
    std::printf("test_a_faceted_mesh_fills_its_clusters\n");
    // Every triangle has a normal of its own, so no two of them share a vertex.
    mesh::load_data smooth = make_rock_data(40, 60);
    const uint32_t triangle_count = smooth.triangle_count;
    mesh::load_data data = make_mesh_data(triangle_count * 3);
    const uint32_t stride = data.vertex_format.getStride();
    for(uint32_t face = 0; face < triangle_count; ++face)
    {
        mesh::triangle& triangle = smooth.triangle_data[face];
        for(uint32_t corner = 0; corner < 3; ++corner)
        {
            const uint32_t vertex = face * 3 + corner;
            std::memcpy(data.vertex_data.data() + size_t(vertex) * stride,
                        smooth.vertex_data.data() + size_t(triangle.indices[corner]) * stride,
                        stride);
            triangle.indices[corner] = vertex;
        }
    }
    data.triangle_data = smooth.triangle_data;
    data.triangle_count = triangle_count;
    add_submeshes(data, {triangle_count});
    mesh source;
    require(source.load_mesh(std::move(data), false), "the faceted rock loads");
    const cluster_mesh clusters = build_cluster_mesh(source);
    uint32_t finest = 0;
    uint32_t most_vertices = 0;
    for(const cluster_record& cluster : clusters.clusters)
    {
        finest += cluster.get_level() == 0 ? 1u : 0u;
        most_vertices = std::max(most_vertices, cluster.get_vertex_count());
    }
    check(most_vertices > cluster_max_triangles && most_vertices <= cluster_max_vertices, "a cluster takes more vertices than triangles");
    check(finest * cluster_max_vertices / 3 <= triangle_count + triangle_count / 4, "the clusters at full detail are nearly full");
}

void test_a_game_reads_its_pack()
{
    std::printf("test_a_game_reads_its_pack\n");
    const fs::path folder = temp_path("cluster_meshes_pack");
    fs::error_code ec;
    fs::remove_all(folder, ec);
    fs::create_directories(folder / "game", ec);
    const fs::path file = folder / "rock.fbx.asset.clusters";
    mesh source;
    load_rock(60, 90, source);
    const cluster_mesh built = build_cluster_mesh(source);
    const std::string fingerprint = get_mesh_triangles_fingerprint(source);
    require(write_cluster_mesh_file(file, fingerprint, built), "the clusters are written");
    std::string error;
    require(fs::write_pack(folder / "app.pack", {{"compiled/rock.fbx.asset.clusters", file}}, {}, error), "the pack is written: " + error);
    fs::add_path_protocol("cluster-tests", folder / "game");
    require(fs::mount_pack("cluster-tests", folder / "app.pack", error), "the pack mounts: " + error);
    const auto packed = read_cluster_mesh_file(folder / "game/compiled/rock.fbx.asset.clusters", fingerprint);
    check(packed && are_same_clusters(*packed, built), "a file in a pack gives back what was written");
    fs::unmount_packs();
    fs::remove_all(folder, ec);
}

/// The project's compiled folder with models of a test in it, and their asset index.
struct compiled_models
{
    compiled_models()
    {
        clear();
        fs::error_code ec;
        fs::create_directories(folder, ec);
    }

    ~compiled_models()
    {
        clear();
    }

    void clear()
    {
        fs::error_code ec;
        fs::remove_all(folder, ec);
    }

    /// Adds or replaces the model @p name, whose rock has two submeshes of as many triangles, which bones move when @p is_skinned.
    void write(const std::string& name, uint32_t rings, uint32_t segments, bool is_skinned = false)
    {
        mesh::load_data data = make_rock_data(rings, segments);
        const uint32_t half = data.triangle_count / 2;
        add_submeshes(data, {half, data.triangle_count - half});
        for(auto& submesh : data.submeshes)
        {
            submesh.skinned = is_skinned;
        }
        save_to_file_bin((folder / (name + ".fbx.asset")).string(), data);
        asset_database::meta entry;
        entry.location = get_key(name);
        entry.meta.uid = generate_uuid(entry.location);
        database[entry.meta.uid] = entry;
    }

    auto has_clusters(const std::string& name) const -> bool
    {
        fs::error_code ec;
        return fs::exists(folder / (name + ".fbx.asset.clusters"), ec);
    }

    static auto get_key(const std::string& name) -> std::string
    {
        return "app:/data/cluster_cook_test/" + name + ".fbx";
    }

    fs::path folder = fs::resolve_protocol(ex::get_compiled_directory("app")) / "cluster_cook_test";
    asset_database::database_t database;
};

void test_a_deploy_builds_the_files()
{
    std::printf("test_a_deploy_builds_the_files\n");
    compiled_models models;
    models.write("rock", 80, 120);
    models.write("walker", 80, 120, true);
    models.write("left_out", 80, 120);
    settings runtime;
    deploy_settings params;
    params.profile = "Desktop";
    const auto make_plan = [&]()
    {
        return deployment::make_cluster_cook_plan(params, runtime, {}, models.database, {compiled_models::get_key("left_out")});
    };
    check(!make_plan().has_work(), "a profile without clusters cooks none");
    runtime.graphics.cluster_rendering = true;
    check(make_plan().meshes.size() == 2, "one that draws from them takes the models it ships");
    check(deployment::make_cluster_cook_plan(params, runtime, models.database, {}, {}).meshes.size() == 3, "those of the engine too");
    deploy_settings web;
    web.deploy_target = deploy_platform::web;
    web.web.graphics = web_graphics::webgl2;
    check(!deployment::make_cluster_cook_plan(web, runtime, {}, models.database, {}).has_work(), "a build for WebGL 2 alone cannot draw them");
    web.web.graphics = web_graphics::webgpu_then_webgl2;
    check(deployment::make_cluster_cook_plan(web, runtime, {}, models.database, {}).has_work(), "one that also runs with WebGPU can");
    auto report = deployment::cook_mesh_clusters(make_plan());
    check(report.failed.empty() && report.variants == 1 && report.compiled == 1, "the rock is cooked, and what bones move needs none");
    check(models.has_clusters("rock") && !models.has_clusters("walker") && !models.has_clusters("left_out"),
          "the file lies beside the model it was made for");
    report = deployment::cook_mesh_clusters(make_plan());
    check(report.variants == 1 && report.compiled == 0, "the next deploy takes it as it is");
    models.write("rock", 80, 100);
    report = deployment::cook_mesh_clusters(make_plan());
    check(report.variants == 1 && report.compiled == 1, "a model with other triangles gets it anew");
    models.write("rock", 10, 12);
    report = deployment::cook_mesh_clusters(make_plan());
    check(report.variants == 1 && report.compiled == 1 && models.has_clusters("rock"), "a small one too");
    models.write("rock", 10, 12, true);
    report = deployment::cook_mesh_clusters(make_plan());
    check(report.failed.empty() && report.variants == 0 && !models.has_clusters("rock"), "one that got bones loses it");
}

/// A build that waited for threads its own cook holds would never end.
void test_a_deploy_of_more_models_than_threads_ends()
{
    std::printf("test_a_deploy_of_more_models_than_threads_ends\n");
    compiled_models models;
    const uint32_t count = std::max(1u, std::thread::hardware_concurrency()) + 2;
    for(uint32_t i = 0; i < count; ++i)
    {
        models.write("rock" + std::to_string(i), 80, 120);
    }
    settings runtime;
    runtime.graphics.cluster_rendering = true;
    const deploy_settings params;
    const auto report = deployment::cook_mesh_clusters(deployment::make_cluster_cook_plan(params, runtime, {}, models.database, {}));
    check(report.failed.empty() && report.compiled == count, "every model gets its clusters");
}

void test_the_pool_keeps_meshes_apart()
{
    struct held_mesh
    {
        cluster_entries first;
        cluster_entries wanted;
    };
    const cluster_entries capacity{{4000, 200, 1500, 100000}};
    cluster_space space(capacity);
    std::mt19937 random(11);
    const auto pick = [&](uint32_t most)
    {
        return std::uniform_int_distribution<uint32_t>(1, most)(random);
    };
    const auto do_overlap = [](const held_mesh& a, const held_mesh& b)
    {
        bool result = false;
        for(size_t i = 0; i < a.first.values.size(); ++i)
        {
            result = result || (a.first.values[i] < b.first.values[i] + b.wanted.values[i] &&
                                b.first.values[i] < a.first.values[i] + a.wanted.values[i]);
        }
        return result;
    };
    std::vector<held_mesh> held;
    bool are_apart = true;
    bool are_inside = true;
    bool are_counted = true;
    size_t refused = 0;
    for(uint32_t step = 0; step < 2000; ++step)
    {
        if(!held.empty() && pick(5) < 3)
        {
            const size_t gone = pick(uint32_t(held.size())) - 1;
            space.give_back(held[gone].first, held[gone].wanted);
            held.erase(held.begin() + std::ptrdiff_t(gone));
        }
        else
        {
            const cluster_entries wanted{{pick(900), pick(60), pick(300), pick(30000)}};
            if(const auto first = space.take(wanted))
            {
                const held_mesh added{*first, wanted};
                are_inside = are_inside && capacity.holds(first->plus(wanted));
                are_apart = are_apart && std::none_of(held.begin(),
                                                      held.end(),
                                                      [&](const held_mesh& other)
                                                      {
                                                          return do_overlap(added, other);
                                                      });
                held.push_back(added);
            }
            else
            {
                ++refused;
            }
        }
        cluster_entries taken;
        for(const held_mesh& mesh : held)
        {
            taken = taken.plus(mesh.wanted);
        }
        are_counted = are_counted && taken.get_bytes() == space.get_taken_bytes();
    }
    check(are_apart, "no two meshes in the pool share an entry");
    check(are_inside, "every mesh lies within the arrays");
    check(refused > 0 && are_counted, "a mesh takes room in every array, or in none when one is full");
    for(const held_mesh& mesh : held)
    {
        space.give_back(mesh.first, mesh.wanted);
    }
    check(space.get_taken_bytes() == 0 && space.take(capacity).has_value(), "all of it can be taken again once every mesh left");
}

void test_the_pool_is_as_large_as_it_has_to_be()
{
    const cluster_entries needed{{1000, 50, 400, 80000}};
    const cluster_entries most{{1040, 5000, 5000, 5000000}};
    check(get_pool_capacity(needed, most, false).values == needed.values, "a pool for all meshes of a scene has no spare");
    const cluster_entries grown = get_pool_capacity(needed, most, true);
    check(grown.holds(needed) && grown[cluster_array::words] > needed[cluster_array::words], "one that grew has spare");
    check(most.holds(grown), "and no more than the device allows");
    check(!is_pool_loose(needed.get_bytes(), grown.get_bytes()), "its spare alone makes no pool loose");
    check(!is_pool_loose(0, 0) && is_pool_loose(0, 1) && is_pool_loose(49, 100), "one is once most of it is free");
}

/// Runs on a device: the system makes uniforms.
void test_a_frame_ends_without_a_project(rtti::context& ctx)
{
    std::printf("test_a_frame_ends_without_a_project\n");
    rendering_system rendering;
    require(rendering.init(ctx), "the rendering system starts");
    ctx.add<settings>().graphics.cluster_rendering = true;
    rendering.get_cluster_store();
    rendering.on_frame_end(ctx, {});
    ctx.remove<settings>();
    bool has_ended = true;
    try
    {
        rendering.on_frame_end(ctx, {});
    }
    catch(const std::exception&)
    {
        has_ended = false;
    }
    check(has_ended, "the frame in which a project with clusters closes ends");
    rendering.deinit(ctx);
}

void test_shader_constants_match()
{
    std::printf("test_shader_constants_match\n");
    check_shader_constants(std::string(GI_TESTS_SHADER_DIR) + "/clusters/clusters.sh",
                           "CLUSTER_",
                           {{"CLUSTER_MAX_TRIANGLES", cluster_max_triangles},
                            {"CLUSTER_MAX_VERTICES", cluster_max_vertices},
                            {"CLUSTER_CHUNK_SIZE", cluster_chunk_size},
                            {"CLUSTER_RANGE_SIZE", cluster_range_size},
                            {"CLUSTER_CHUNK_ROWS", cluster_chunk_rows},
                            {"CLUSTER_RECORD_ROWS", cluster_record_rows},
                            {"CLUSTER_GROUP_ROWS", cluster_group_rows},
                            {"CLUSTER_INSTANCE_ROWS", cluster_instance_rows},
                            {"CLUSTER_DRAWN_WORDS", cluster_drawn_words},
                            {"CLUSTER_MASK_WORDS", cluster_max_triangles / 32},
                            {"CLUSTER_DRAWN_MASK", cluster_drawn_words - cluster_max_triangles / 32 - 2},
                            {"CLUSTER_DRAWN_VERTICES", cluster_drawn_words - 2},
                            {"CLUSTER_FIRST_VERTEX_BITS", cluster_first_vertex_bits},
                            {"CLUSTER_CORNER_BITS", cluster_corner_bits},
                            {"CLUSTER_FLAG_CULLS_COUNTER_CLOCKWISE", cluster_flag_culls_counter_clockwise},
                            {"CLUSTER_FLAG_CULLS_CLOCKWISE", cluster_flag_culls_clockwise},
                            {"CLUSTER_FLAG_MAY_FILL", cluster_flag_may_fill},
                            {"CLUSTER_VERTEX_WORDS_SHIFT", cluster_vertex_words_shift},
                            {"CLUSTER_MODEL_SLOT_SHIFT", cluster_model_slot_shift},
                            {"CLUSTER_LISTED_WORDS", cluster_listed_words},
                            {"CLUSTER_HIDDEN_WORDS", cluster_hidden_words},
                            {"CLUSTER_HIDDEN_MASK_WORDS", cluster_chunk_size / 32},
                            {"CLUSTER_COUNTER_CLUSTERS", cluster_counter_clusters},
                            {"CLUSTER_COUNTER_TRIANGLES", cluster_counter_triangles},
                            {"CLUSTER_COARSENING_STEPS", cluster_coarsening_steps},
                            {"CLUSTER_COUNTER_COARSENING", cluster_counter_coarsening},
                            {"CLUSTER_COUNTER_STEPS", cluster_counter_steps},
                            {"CLUSTER_COUNTER_HIDDEN", cluster_counter_hidden},
                            {"CLUSTER_COUNTER_FIRST_REVEALED", cluster_counter_first_revealed},
                            {"CLUSTER_COUNTER_SHOWN", cluster_counter_shown},
                            {"CLUSTER_COUNTER_PICKED_AGAIN", cluster_counter_picked_again},
                            {"CLUSTER_COUNTER_LISTED", cluster_counter_listed},
                            {"CLUSTER_COUNTER_LOST", cluster_counter_lost},
                            {"CLUSTER_COUNTER_FILLED", cluster_counter_filled},
                            {"CLUSTER_COUNTER_SHOWING", cluster_counter_showing},
                            {"CLUSTER_COUNTER_DRAWS", cluster_counter_draws},
                            {"CLUSTER_DISPATCH_PICKED", cluster_dispatch_picked},
                            {"CLUSTER_DISPATCH_REVEALED", cluster_dispatch_revealed},
                            {"CLUSTER_DISPATCH_REVEALED_PICKED", cluster_dispatch_revealed_picked},
                            {"CLUSTER_DISPATCH_RANGES_AGAIN", cluster_dispatch_ranges_again},
                            {"CLUSTER_DISPATCH_COARSEN", cluster_dispatch_coarsen},
                            {"CLUSTER_DISPATCH_PICKED_AGAIN", cluster_dispatch_picked_again},
                            {"CLUSTER_DISPATCH_LISTED", cluster_dispatch_listed},
                            {"CLUSTER_DISPATCH_CLEAR_FILLED", cluster_dispatch_clear_filled},
                            {"CLUSTER_DISPATCH_TILES", cluster_dispatch_tiles},
                            {"CLUSTER_DISPATCH_SHOWING", cluster_dispatch_showing},
                            {"CLUSTER_DISPATCH_LIST_SHOWING", cluster_dispatch_list_showing},
                            {"CLUSTER_SHOWING_THREADS", cluster_showing_threads},
                            {"CLUSTER_TRIANGLE_BITS", cluster_triangle_bits},
                            {"CLUSTER_TILE_SIDE", cluster_tile_side},
                            {"CLUSTER_TILE_DRAWS", cluster_tile_draws},
                            {"CLUSTER_TILE_CORNER_BITS", cluster_tile_corner_bits},
                            {"CLUSTER_TILE_LIST_BITS", cluster_tile_list_bits},
                            {"CLUSTER_TILE_THREADS", cluster_tile_threads},
                            {"CLUSTER_WHOLE_TILE", cluster_whole_tile},
                            {"CLUSTER_TILES_LISTED", cluster_tiles_listed},
                            {"CLUSTER_TILES_PLACED", cluster_tiles_placed},
                            {"CLUSTER_TILES_DRAWS", cluster_tiles_draws},
                            {"CLUSTER_ROW_GROUPS", MAX_DISPATCH_GROUPS_PER_AXIS}});
    check_shader_fractions(std::string(GI_TESTS_SHADER_DIR) + "/clusters/clusters.sh",
                           "CLUSTER_",
                           {{"CLUSTER_ENDLESS_ERROR", cluster_endless_error},
                            {"CLUSTER_EXTENT_ERROR_SLACK", cluster_extent_error_slack},
                            {"CLUSTER_HALF_STEP", cluster_half_step},
                            {"CLUSTER_PLACE_ROUNDING", cluster_place_rounding},
                            {"CLUSTER_PIXEL_ROUNDING", cluster_pixel_rounding}});
    check_shader_constants(std::string(GI_TESTS_SHADER_DIR) + "/gpu_counts/gpu_counts.sh",
                           "GPU_COUNT",
                           {{"GPU_COUNT_SOURCE_CLUSTERS", uint32_t(gpu_count_source::clusters)},
                            {"GPU_COUNT_SOURCE_SHADOW_CLUSTERS", uint32_t(gpu_count_source::shadow_clusters)},
                            {"GPU_COUNT_SOURCE_PLANTS", uint32_t(gpu_count_source::plants)},
                            {"GPU_COUNT_SOURCES", uint32_t(gpu_count_source::count)},
                            {"GPU_COUNT_DRAWN", gpu_count_drawn},
                            {"GPU_COUNT_TRIANGLES", gpu_count_triangles},
                            {"GPU_COUNT_LOST", gpu_count_lost},
                            {"GPU_COUNT_ERROR", gpu_count_error},
                            {"GPU_COUNT_WORDS", gpu_count_words}});
}

void run_device_cases(rtti::context& ctx)
{
    bgfx::Init init;
    init.type = bgfx::RendererType::Noop;
    if(gfx::init(init))
    {
        RUN_CASE(test_a_frame_ends_without_a_project(ctx));
        // The shaders the system asked for go before the device does.
        ctx.get_cached<asset_manager>().unload_all();
    }
    else
    {
        check(false, "bgfx initialises on the Noop renderer");
    }
    gfx::shutdown();
}

void run_cluster_meshes_suite(rtti::context& ctx)
{
    RUN_CASE(test_clusters_hold_the_mesh());
    RUN_CASE(test_what_is_drawn_is_closed());
    RUN_CASE(test_far_views_draw_less());
    RUN_CASE(test_a_crown_keeps_its_leaves());
    RUN_CASE(test_a_flat_map_keeps_one_detail());
    RUN_CASE(test_boxes_hold_what_they_are_of());
    RUN_CASE(test_a_view_sees_boxes());
    RUN_CASE(test_extents_leave_out_nothing_drawn());
    RUN_CASE(test_a_view_lists_what_it_may_draw());
    RUN_CASE(test_small_meshes_are_listed_apart());
    RUN_CASE(test_a_list_too_large_takes_coarser_clusters());
    RUN_CASE(test_a_jittered_view_stands_still());
    RUN_CASE(test_a_mesh_loaded_again_is_left_out());
    RUN_CASE(test_a_mesh_without_a_file_has_no_clusters());
    RUN_CASE(test_clusters_that_face_away());
    RUN_CASE(test_kept_positions_are_near());
    RUN_CASE(test_triangles_that_show_are_kept());
    RUN_CASE(test_submeshes_stay_apart());
    RUN_CASE(test_a_faceted_mesh_fills_its_clusters());
    RUN_CASE(test_cluster_files());
    RUN_CASE(test_a_game_reads_its_pack());
    RUN_CASE(test_a_deploy_builds_the_files());
    RUN_CASE(test_a_deploy_of_more_models_than_threads_ends());
    RUN_CASE(test_the_pool_keeps_meshes_apart());
    RUN_CASE(test_the_pool_is_as_large_as_it_has_to_be());
    RUN_CASE(test_shader_constants_match());
    run_device_cases(ctx);
}

} // namespace

REGISTER_TEST_SUITE("cluster meshes", run_cluster_meshes_suite)
