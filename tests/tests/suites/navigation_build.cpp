/*
 * Validation suite for building navigation meshes: the sources a tile reads, the tile builder and its voxel cache, the
 * build scheduler, the world's meshes and the .nav file.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "navigation build"
 *
 * What it pins:
 *   - a tile's bytes are the same built in order on the calling thread, on the background pool and a stage at a time
 *     on the main thread (the single-threaded players' path), and again on a second build;
 *   - a tile rebuilt from its voxel cache is the tile built from its geometry; an obstacle marked into it takes away
 *     the ground under it, and the tile rebuilt without the mark is the baked tile again; a damaged cache fails with a
 *     sentence and no tile;
 *   - ground no steeper than the agent's slope is walked, steeper ground is not; colliders block the ground under them;
 *   - a convex mesh collider is the hull the physics makes of it, filled: no ground inside a closed box or inside a
 *     ring's hole, and its top walked; the same meshes as concave colliders keep the ground inside them;
 *   - a terrain's holes stay open in its tiles; the trunks of plants that collide block the ground, hidden plants not;
 *   - the scheduler hands back only the latest build of a tile, none of an owner it cancelled (even one finished and
 *     not yet taken), and is idle after;
 *   - tiles of two owners side by side link across their border and a path crosses it; a tile another owner holds
 *     is refused and recorded, and is free once its holder goes;
 *   - a mesh full of tiles grows and keeps every tile linked;
 *   - a .nav file survives its round trip byte for byte, a damaged or other-version file reads as none, and its tiles
 *     go into a world by agent type name;
 *   - gathering reads a static collider's box where the physics puts it, scales spheres and capsules as the physics
 *     does (round, by the largest stretch), and leaves out dynamic bodies and sensors;
 *   - a voxel cache made for another agent or tile is refused, and a .nav file's tiles built with another config of
 *     an agent type are left out;
 *   - a volume plans the tiles its box covers with the same key every time; a moved wall changes only the hash of the
 *     tile it stands in, and the key; a Nav Area marks the tiles its box meets for the agent types it is for, marks the
 *     ground a child's geometry makes, or leaves its children's geometry out;
 *   - a built volume's file puts its tiles in the world through the nav system by the volume's bake key, the same
 *     bytes as the tiles a scheduler builds; the tiles go when the volume goes, and a Bake In Game volume starts play
 *     without them;
 *   - the Nav Mesh Volume and Nav Area components, and the Navigation settings, keep their values through a save and a
 *     load, the bake key whole, the built-in areas in their places.
 */

#include "../tests.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/scene.h>
#include <engine/foliage/foliage_store.h>
#include <engine/meta/ecs/components/nav_components.hpp>
#include <engine/meta/navigation/nav_settings.hpp>
#include <engine/meta/settings/settings.hpp>
#include <engine/navigation/ecs/components/nav_area_component.h>
#include <engine/navigation/ecs/components/nav_mesh_volume_component.h>
#include <engine/navigation/ecs/systems/nav_system.h>
#include <engine/navigation/nav_build_scheduler.h>
#include <engine/navigation/nav_volume_build.h>
#include <engine/settings/settings.h>
#include <engine/navigation/nav_data.h>
#include <engine/navigation/nav_sources.h>
#include <engine/navigation/nav_tile_builder.h>
#include <engine/navigation/nav_world.h>
#include <engine/physics/ecs/components/physics_component.h>
#include <engine/rendering/mesh.h>
#include <engine/terrain/terrain_bake.h>
#include <engine/terrain/terrain_data.h>

#include <graphics/vertex_decl.h>
#include <serialization/associative_archive.h>
#include <serialization/types/vector.hpp>

#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

using namespace unravel;
using namespace unravel::test;

namespace
{

/// The uuid whose last byte is @p index: sources of a test scene in a fixed order.
auto make_test_uuid(uint8_t index) -> hpp::uuid
{
    std::array<uint8_t, 16> bytes{};
    bytes[15] = index;
    return hpp::uuid(bytes);
}

/// A box source of full size @p size centred at @p center, turned by @p yaw about y and @p roll about z (radians).
auto make_box(uint8_t id, const math::vec3& center, const math::vec3& size, float yaw = 0.0f, float roll = 0.0f)
    -> nav_source
{
    nav_source source;
    source.entity = make_test_uuid(id);
    source.kind = nav_source_kind::box;
    source.world = math::translate(math::mat4(1.0f), center) *
                   math::rotate(math::mat4(1.0f), yaw, math::vec3(0.0f, 1.0f, 0.0f)) *
                   math::rotate(math::mat4(1.0f), roll, math::vec3(0.0f, 0.0f, 1.0f));
    source.size = size;
    const math::vec3 half = size * 0.5f;
    for(int corner = 0; corner < 8; ++corner)
    {
        const math::vec3 local((corner & 1) ? half.x : -half.x,
                               (corner & 2) ? half.y : -half.y,
                               (corner & 4) ? half.z : -half.z);
        source.bounds.add_point(math::vec3(source.world * math::vec4(local, 1.0f)));
    }
    return source;
}

/// An upright cylinder source of @p radius and @p length centred at @p center.
auto make_cylinder(uint8_t id, const math::vec3& center, float radius, float length) -> nav_source
{
    nav_source source;
    source.entity = make_test_uuid(id);
    source.kind = nav_source_kind::cylinder;
    source.world = math::translate(math::mat4(1.0f), center);
    source.size = math::vec3(radius, length, 0.0f);
    source.bounds = math::bbox(center - math::vec3(radius, length * 0.5f, radius),
                               center + math::vec3(radius, length * 0.5f, radius));
    return source;
}

/// Flat ground with its top at y = 0 from @p min_xz to @p max_xz.
auto make_ground(uint8_t id, const math::vec2& min_xz, const math::vec2& max_xz) -> nav_source
{
    const math::vec2 centre = (min_xz + max_xz) * 0.5f;
    const math::vec2 size = max_xz - min_xz;
    return make_box(id, math::vec3(centre.x, -0.5f, centre.y), math::vec3(size.x, 1.0f, size.y));
}

constexpr float k_gentle_roll = 0.35f;
constexpr float k_steep_roll = 1.05f;

/// Ground over the tiles x 0..2, z 0..1 with a block, a pillar, a gentle ramp and a steep one on it.
auto make_test_scene() -> std::vector<nav_source>
{
    std::vector<nav_source> sources;
    sources.push_back(make_ground(1, math::vec2(-8.0f), math::vec2(56.0f, 40.0f)));
    sources.push_back(make_box(2, math::vec3(12.0f, 1.0f, 12.0f), math::vec3(4.0f, 2.0f, 4.0f), 0.3f));
    sources.push_back(make_cylinder(3, math::vec3(24.0f, 1.5f, 24.0f), 1.5f, 3.0f));
    sources.push_back(make_box(4, math::vec3(40.0f, 1.0f, 8.0f), math::vec3(8.0f, 0.5f, 4.0f), 0.0f, k_gentle_roll));
    sources.push_back(make_box(5, math::vec3(40.0f, 2.0f, 24.0f), math::vec3(6.0f, 0.5f, 4.0f), 0.0f, k_steep_roll));
    return sources;
}

/// The point on the top face of a ramp made by make_box with @p roll, at its centre.
auto ramp_top(const math::vec3& center, float thickness, float roll) -> math::vec3
{
    const math::vec3 up(-std::sin(roll), std::cos(roll), 0.0f);
    return center + up * (thickness * 0.5f);
}

auto make_standard_config(float tile_size = NAV_DEFAULT_TILE_SIZE) -> nav_build_config
{
    return make_nav_build_config(nav_agent_type{}, nav_detail::standard, tile_size);
}

/// The input of the tile at @p coord over @p sources.
auto make_input(const nav_build_config& config,
                const nav_tile_coord& coord,
                const std::vector<nav_source>& sources,
                bool keep_voxel_cache = false) -> nav_tile_input
{
    nav_tile_input input;
    input.config = config;
    input.coord = coord;
    input.min_y = -10.0f;
    input.max_y = 20.0f;
    input.sources = sources;
    input.keep_voxel_cache = keep_voxel_cache;
    return input;
}

auto get_scene_tiles() -> std::vector<nav_tile_coord>
{
    std::vector<nav_tile_coord> coords;
    for(int32_t z = 0; z < 2; ++z)
    {
        for(int32_t x = 0; x < 3; ++x)
        {
            coords.push_back({x, z});
        }
    }
    return coords;
}

/// Hands every request to @p scheduler and collects what comes back, by place, waiting at most a minute.
auto build_with(nav_build_scheduler& scheduler, std::vector<nav_build_request> requests, const std::string& what)
    -> std::map<nav_tile_coord, nav_build_result>
{
    for(auto& request : requests)
    {
        scheduler.request(std::move(request));
    }
    std::map<nav_tile_coord, nav_build_result> results;
    std::vector<nav_build_result> finished;
    wait_until(
        [&]()
        {
            scheduler.run_budget(std::chrono::microseconds(1000));
            finished.clear();
            scheduler.take_finished(64, finished);
            for(auto& result : finished)
            {
                results[result.output.coord] = std::move(result);
            }
            note_progress();
            return scheduler.is_idle();
        },
        std::chrono::minutes(1),
        what);
    return results;
}

/// A query over @p mesh with a filter that walks every polygon.
struct mesh_query
{
    std::unique_ptr<dtNavMeshQuery, void (*)(dtNavMeshQuery*)> query{dtAllocNavMeshQuery(), &dtFreeNavMeshQuery};
    dtQueryFilter filter;

    explicit mesh_query(const dtNavMesh& mesh)
    {
        query->init(&mesh, 4096);
    }

    /// Whether a polygon lies under or over @p point within @p reach metres up or down.
    auto is_walkable(const math::vec3& point, float reach = 0.5f) const -> bool
    {
        const float extents[3] = {0.05f, reach, 0.05f};
        dtPolyRef ref = 0;
        float nearest[3] = {};
        bool over = false;
        query->findNearestPoly(&point[0], extents, &filter, &ref, nearest, &over);
        return ref != 0 && over;
    }

    auto find_poly(const math::vec3& point) const -> dtPolyRef
    {
        const float extents[3] = {1.0f, 2.0f, 1.0f};
        dtPolyRef ref = 0;
        float nearest[3] = {};
        query->findNearestPoly(&point[0], extents, &filter, &ref, nearest);
        return ref;
    }

    /// Whether a whole path leads from @p from to @p to, not one that stops short.
    auto has_path(const math::vec3& from, const math::vec3& to) const -> bool
    {
        const dtPolyRef start = find_poly(from);
        const dtPolyRef end = find_poly(to);
        if(start == 0 || end == 0)
        {
            return false;
        }
        std::vector<dtPolyRef> path(4096);
        int count = 0;
        const dtStatus status =
            query->findPath(start, end, &from[0], &to[0], &filter, path.data(), &count, int(path.size()));
        return dtStatusSucceed(status) && !dtStatusDetail(status, DT_PARTIAL_RESULT) && count > 0 &&
               path[size_t(count - 1)] == end;
    }
};

/// A Detour mesh of the one tile @p data, for queries over a tile alone.
struct single_tile_mesh
{
    std::unique_ptr<dtNavMesh, void (*)(dtNavMesh*)> mesh{dtAllocNavMesh(), &dtFreeNavMesh};
    std::vector<uint8_t> data;

    single_tile_mesh(std::vector<uint8_t> tile, float tile_size) : data(std::move(tile))
    {
        dtNavMeshParams params{};
        params.tileWidth = tile_size;
        params.tileHeight = tile_size;
        params.maxTiles = 4;
        params.maxPolys = 1 << DT_POLY_BITS;
        mesh->init(&params);
        mesh->addTile(data.data(), int(data.size()), 0, 0, nullptr);
    }
};

void test_tiles_build_alike_on_every_thread()
{
    const auto config = make_standard_config();
    const auto sources = make_test_scene();
    const auto coords = get_scene_tiles();

    std::map<nav_tile_coord, nav_tile_output> in_order;
    for(const auto& coord : coords)
    {
        in_order[coord] = build_nav_tile(make_input(config, coord, sources));
        const auto& output = in_order[coord];
        check(output.error.empty(), "tile (" + std::to_string(coord.x) + ", " + std::to_string(coord.z) + ") builds: " + output.error);
        check(!output.data.empty() && output.stats.polygon_count > 0, "every tile of the ground has polygons");
        note_progress();
    }

    const auto again = build_nav_tile(make_input(config, coords[1], sources));
    check(again.data == in_order[coords[1]].data, "a tile built twice is the same bytes");

    const auto make_requests = [&]()
    {
        std::vector<nav_build_request> requests;
        for(const auto& coord : coords)
        {
            nav_build_request request;
            request.owner = 1;
            request.input = make_input(config, coord, sources);
            requests.push_back(std::move(request));
        }
        return requests;
    };
    for(const auto mode : {nav_schedule_mode::workers, nav_schedule_mode::main_thread})
    {
        const std::string name = mode == nav_schedule_mode::workers ? "on the background pool" : "a stage at a time on the main thread";
        nav_scheduler_settings settings;
        settings.mode = mode;
        nav_build_scheduler scheduler(settings);
        const auto results = build_with(scheduler, make_requests(), "every tile builds " + name);
        check_eq(results.size(), coords.size(), "every tile comes back " + name);
        bool same = results.size() == coords.size();
        for(const auto& [coord, result] : results)
        {
            same = same && result.output.data == in_order[coord].data;
        }
        check(same, "the tiles built " + name + " are the bytes built in order");
    }
}

void test_voxel_cache_marks_and_restores()
{
    const auto config = make_standard_config();
    const auto sources = make_test_scene();
    const nav_tile_coord coord{1, 0};
    const auto baked = build_nav_tile(make_input(config, coord, sources, true));
    require(baked.error.empty() && !baked.data.empty(), "the tile builds");
    require(baked.voxel_cache && !baked.voxel_cache->empty(), "the build kept its voxel cache");
    check(baked.stats.voxel_cache_bytes < baked.stats.span_count * 8u, "the cache is compressed below eight bytes a span");

    auto from_cache = make_input(config, coord, {});
    from_cache.voxel_cache = baked.voxel_cache;
    const auto restored = build_nav_tile(from_cache);
    check(restored.error.empty(), "the tile builds from its cache: " + restored.error);
    check(restored.stats.from_voxel_cache, "it says it was built from the cache");
    check(restored.data == baked.data, "a tile built from its cache is the tile built from its geometry");

    const math::vec3 obstacle(22.0f, 0.0f, 8.0f);
    auto marked_input = from_cache;
    marked_input.marks.push_back(nav_area_mark::make_box(obstacle, math::vec3(1.5f, 2.0f, 1.5f), 0.4f));
    const auto marked = build_nav_tile(marked_input);
    check(marked.error.empty() && !marked.data.empty(), "the tile builds with an obstacle marked");
    check(marked.data != baked.data, "the obstacle changes the tile");
    {
        single_tile_mesh before(baked.data, config.tile_size);
        single_tile_mesh after(marked.data, config.tile_size);
        mesh_query query_before(*before.mesh);
        mesh_query query_after(*after.mesh);
        check(query_before.is_walkable(obstacle), "the ground is walkable before the obstacle");
        check(!query_after.is_walkable(obstacle), "the obstacle takes the ground under it away");
        check(query_after.is_walkable(math::vec3(28.0f, 0.0f, 8.0f)), "the ground beside it stays walkable");
    }

    const auto cleared = build_nav_tile(from_cache);
    check(cleared.data == baked.data, "rebuilt without the obstacle the tile is the baked tile again");

    auto other_agent = from_cache;
    nav_agent_type wide;
    wide.radius = 0.6f;
    other_agent.config = make_nav_build_config(wide, nav_detail::standard, NAV_DEFAULT_TILE_SIZE);
    const auto refused = build_nav_tile(other_agent);
    check(!refused.error.empty() && refused.data.empty(), "a cache made for another agent is refused");
    auto other_place = from_cache;
    other_place.coord = {2, 0};
    check(!build_nav_tile(other_place).error.empty(), "a cache made for another tile is refused");

    auto damaged_cache = std::make_shared<std::vector<uint8_t>>(*baked.voxel_cache);
    damaged_cache->resize(damaged_cache->size() / 2);
    auto damaged_input = from_cache;
    damaged_input.voxel_cache = damaged_cache;
    const auto damaged = build_nav_tile(damaged_input);
    check(!damaged.error.empty() && damaged.data.empty(), "a damaged cache fails with a reason and no tile");
    check(!damaged.error.empty() && damaged.error.back() == '.', "the reason is a sentence");
}

void test_slopes_and_colliders()
{
    const auto config = make_standard_config();
    const auto sources = make_test_scene();
    nav_world world;
    world.configure({nav_agent_type{}}, config.tile_size);
    for(const auto& coord : get_scene_tiles())
    {
        auto output = build_nav_tile(make_input(config, coord, sources));
        require(output.error.empty(), "the tile builds");
        world.set_tile(0, coord, 1, std::move(output.data), 0, nullptr);
    }
    mesh_query query(*world.get_navmesh(0));
    check(query.is_walkable(math::vec3(4.0f, 0.0f, 4.0f)), "open ground is walkable");
    check(!query.is_walkable(math::vec3(12.0f, 0.0f, 12.0f)), "the ground under the block is not");
    check(query.is_walkable(math::vec3(12.0f, 2.0f, 12.0f)), "the block's top is");
    check(!query.is_walkable(math::vec3(24.0f, 0.0f, 24.0f)), "the ground under the pillar is not");
    check(query.is_walkable(ramp_top(math::vec3(40.0f, 1.0f, 8.0f), 0.5f, k_gentle_roll)),
          "a ramp gentler than the agent's slope is walkable");
    check(!query.is_walkable(ramp_top(math::vec3(40.0f, 2.0f, 24.0f), 0.5f, k_steep_roll)),
          "a ramp steeper than the agent's slope is not");
    check(query.has_path(math::vec3(4.0f, 0.0f, 4.0f), math::vec3(44.0f, 0.0f, 28.0f)),
          "a path crosses the scene's tiles from end to end");
}

/// A mesh collider source of @p made placed by @p world: the hull of each submesh when @p convex, its triangles when
/// not.
auto make_mesh_collider(uint8_t id, const std::shared_ptr<mesh>& made, const math::mat4& world, bool convex) -> nav_source
{
    nav_source source;
    source.entity = make_test_uuid(id);
    source.kind = convex ? nav_source_kind::convex_mesh : nav_source_kind::mesh;
    source.world = world;
    source.mesh_data = made;
    const auto& local = made->get_bounds();
    for(int corner = 0; corner < 8; ++corner)
    {
        const math::vec3 point((corner & 1) ? local.max.x : local.min.x,
                               (corner & 2) ? local.max.y : local.min.y,
                               (corner & 4) ? local.max.z : local.min.z);
        source.bounds.add_point(math::vec3(world * math::vec4(point, 1.0f)));
    }
    return source;
}

/// Turns @p made so its thinnest axis is y: a ring lies flat.
auto lay_flat(const mesh& made) -> math::mat4
{
    const math::vec3 size = made.get_bounds().get_dimensions();
    if(size.z < size.y && size.z <= size.x)
    {
        return math::rotate(math::mat4(1.0f), 0.5f * math::pi<float>(), math::vec3(1.0f, 0.0f, 0.0f));
    }
    if(size.x < size.y && size.x < size.z)
    {
        return math::rotate(math::mat4(1.0f), 0.5f * math::pi<float>(), math::vec3(0.0f, 0.0f, 1.0f));
    }
    return math::mat4(1.0f);
}

void test_convex_mesh_colliders_are_solid()
{
    const auto& layout = gfx::mesh_vertex::get_layout();
    auto cube = std::make_shared<mesh>();
    require(cube->create_cube(layout, 4.0f, 4.0f, 4.0f, 1, 1, 1, false), "the cube mesh is made");
    auto ring = std::make_shared<mesh>();
    require(ring->create_torus(layout, 4.0f, 0.5f, 32, 12, false), "the ring mesh is made");
    const math::mat4 ring_flat = lay_flat(*ring);
    const math::vec3 ring_size = ring->get_bounds().get_dimensions();
    const float ring_half = 0.5f * std::min(ring_size.x, std::min(ring_size.y, ring_size.z));
    // The ring's middle is clear of the tube when the hole is wider than the agent needs.
    const math::vec3 box_middle(8.0f, 0.0f, 8.0f);
    const math::vec3 ring_middle(24.0f, 0.0f, 8.0f);

    const auto config = make_standard_config();
    for(const bool convex : {false, true})
    {
        std::vector<nav_source> sources;
        sources.push_back(make_ground(1, math::vec2(-8.0f), math::vec2(40.0f, 24.0f)));
        sources.push_back(make_mesh_collider(2, cube, math::translate(math::mat4(1.0f), box_middle + math::vec3(0.0f, 2.0f, 0.0f)), convex));
        sources.push_back(make_mesh_collider(
            3, ring, math::translate(math::mat4(1.0f), ring_middle + math::vec3(0.0f, ring_half, 0.0f)) * ring_flat, convex));
        nav_world world;
        world.configure({nav_agent_type{}}, config.tile_size);
        for(const auto& coord : {nav_tile_coord{0, 0}, nav_tile_coord{1, 0}})
        {
            auto output = build_nav_tile(make_input(config, coord, sources));
            require(output.error.empty(), "the tile builds: " + output.error);
            world.set_tile(0, coord, 1, std::move(output.data), 0, nullptr);
        }
        mesh_query query(*world.get_navmesh(0));
        const std::string kind = convex ? "a convex collider" : "a concave collider";
        check(query.is_walkable(math::vec3(1.0f, 0.0f, 1.0f)), "open ground beside " + kind + " is walkable");
        check(query.is_walkable(box_middle + math::vec3(0.0f, 4.0f, 0.0f)), "the top of a box as " + kind + " is walkable");
        check(query.is_walkable(box_middle, 0.3f) == !convex,
              convex ? "the inside of a box as a convex collider is filled" : "the inside of a box as a concave collider is open");
        check(query.is_walkable(ring_middle, 0.3f) == !convex,
              convex ? "the hole of a ring as a convex collider is filled by its hull"
                     : "the hole of a ring as a concave collider is open ground");
        if(convex)
        {
            check(query.is_walkable(ring_middle + math::vec3(0.0f, 2.0f * ring_half, 0.0f), 0.3f),
                  "the top of the ring's hull is walkable");
        }
    }
}

void test_terrain_holes_stay_open()
{
    terrain_bake_input input;
    input.layout.sample_spacing = 1.0f;
    input.layout.tile_quads = 64;
    input.layout.tiles_x = 1;
    input.layout.tiles_z = 1;
    input.layout.height_min = -10.0f;
    input.layout.height_max = 50.0f;
    input.cook_box3d = false;
    terrain_area all;
    all.max = math::vec2(64.0f);
    input.modifiers.push_back(std::make_shared<terrain_flatten_op>(all, 2.0f, terrain_height_blend::replace, 0.0f));
    terrain_area hole;
    hole.min = math::vec2(20.0f);
    hole.max = math::vec2(25.0f);
    input.modifiers.push_back(std::make_shared<terrain_hole_op>(nullptr, hole));
    std::shared_ptr<const terrain_data> data = bake_terrain(input);
    require(data && data->has_holes(), "the terrain bakes with a hole");

    nav_source source;
    source.entity = make_test_uuid(1);
    source.kind = nav_source_kind::terrain;
    source.terrain = data;
    source.world = math::translate(math::mat4(1.0f), math::vec3(0.0f));
    source.bounds = math::bbox(math::vec3(0.0f, -10.0f, 0.0f), math::vec3(64.0f, 50.0f, 64.0f));

    const auto config = make_standard_config();
    const nav_tile_coord coord{1, 1};
    auto output = build_nav_tile(make_input(config, coord, {source}));
    require(output.error.empty() && !output.data.empty(), "the terrain's tile builds");
    check(output.stats.triangle_count > 0, "the terrain gives the tile triangles");
    single_tile_mesh tile(std::move(output.data), config.tile_size);
    mesh_query query(*tile.mesh);
    check(query.is_walkable(math::vec3(28.0f, 2.0f, 28.0f)), "the terrain is walkable at its height");
    check(!query.is_walkable(math::vec3(22.5f, 2.0f, 22.5f), 20.0f), "its hole is open: nothing walkable there");
}

void test_foliage_trunks_block()
{
    auto store = std::make_shared<foliage_store>();
    std::vector<foliage_placement> placements(2);
    placements[0].position = math::vec3(8.0f, 0.0f, 8.0f);
    placements[1].position = math::vec3(8.0f, 0.0f, 3.0f);
    store->add(placements);
    std::vector<uint32_t> ids;
    for(const auto& cell : store->get_cells())
    {
        for(const auto& instance : cell.instances)
        {
            ids.push_back(instance.id);
        }
    }
    require(ids.size() == 2, "the store holds both plants");

    const auto make_plants = [&](std::unordered_set<uint32_t> hidden)
    {
        auto plants = std::make_shared<nav_foliage_plants>();
        plants->store = store;
        foliage_collision_shape trunk;
        trunk.kind = foliage_collision::trunk;
        trunk.trunk = math::bbox(math::vec3(-0.5f, 0.0f, -0.5f), math::vec3(0.5f, 5.0f, 0.5f));
        trunk.reach = 5.0f;
        plants->shapes.push_back(trunk);
        plants->hull_meshes.resize(1);
        plants->hidden = std::move(hidden);
        nav_source source;
        source.entity = make_test_uuid(2);
        source.kind = nav_source_kind::foliage;
        source.foliage = plants;
        source.bounds = math::bbox(math::vec3(0.0f), math::vec3(16.0f, 5.0f, 16.0f));
        return source;
    };
    const auto config = make_standard_config();
    const auto ground = make_ground(1, math::vec2(-8.0f), math::vec2(24.0f));

    auto output = build_nav_tile(make_input(config, {0, 0}, {ground, make_plants({})}));
    require(output.error.empty() && !output.data.empty(), "the tile builds with the plants");
    single_tile_mesh tile(std::move(output.data), config.tile_size);
    mesh_query query(*tile.mesh);
    check(!query.is_walkable(math::vec3(8.0f, 0.0f, 8.0f)), "a trunk takes the ground under it away");
    check(!query.is_walkable(math::vec3(8.0f, 0.0f, 3.0f)), "so does the other");
    check(query.is_walkable(math::vec3(12.0f, 0.0f, 12.0f)), "the ground between the trees is walkable");

    // The store gives the plant at z = 3 the id kept second or first, by its cell: find it by place.
    uint32_t near_edge = 0;
    for(const auto& cell : store->get_cells())
    {
        for(const auto& instance : cell.instances)
        {
            if(std::abs(store->decode(cell, instance).position.z - 3.0f) < 0.01f)
            {
                near_edge = instance.id;
            }
        }
    }
    auto hidden_output = build_nav_tile(make_input(config, {0, 0}, {ground, make_plants({near_edge})}));
    require(hidden_output.error.empty() && !hidden_output.data.empty(), "the tile builds with a plant hidden");
    single_tile_mesh hidden_tile(std::move(hidden_output.data), config.tile_size);
    mesh_query hidden_query(*hidden_tile.mesh);
    check(hidden_query.is_walkable(math::vec3(8.0f, 0.0f, 3.0f)), "a hidden plant blocks nothing");
    check(!hidden_query.is_walkable(math::vec3(8.0f, 0.0f, 8.0f)), "the other still blocks");
}

/// How many vertices of @p triangles lie inside @p box.
auto count_vertices_within(const nav_triangles& triangles, const math::bbox& box) -> size_t
{
    size_t count = 0;
    for(size_t v = 0; v < triangles.get_vertex_count(); ++v)
    {
        const float* at = &triangles.vertices[v * 3];
        count += box.contains_point(math::vec3(at[0], at[1], at[2])) ? 1u : 0u;
    }
    return count;
}

void test_stretched_foliage_reaches_every_tile()
{
    auto store = std::make_shared<foliage_store>();
    std::vector<foliage_placement> placements;
    for(int z = 0; z < 16; ++z)
    {
        for(int x = 0; x < 16; ++x)
        {
            foliage_placement plant;
            plant.position = math::vec3(float(x) * 8.0f + 0.5f, 0.0f, float(z) * 8.0f + 0.5f);
            placements.push_back(plant);
        }
    }
    store->add(placements);
    auto plants = std::make_shared<nav_foliage_plants>();
    plants->store = store;
    foliage_collision_shape trunk;
    trunk.kind = foliage_collision::trunk;
    trunk.trunk = math::bbox(math::vec3(-1.0f, 0.0f, -1.0f), math::vec3(1.0f, 2.0f, 1.0f));
    trunk.reach = math::length(math::vec3(1.0f, 2.0f, 1.0f));
    plants->shapes.push_back(trunk);
    plants->hull_meshes.resize(1);
    nav_source source;
    source.kind = nav_source_kind::foliage;
    source.foliage = plants;

    struct placed_component
    {
        const char* name;
        math::mat4 world;
    };
    const math::mat4 one(1.0f);
    const placed_component cases[] = {
        {"as it is", one},
        {"stretched", math::scale(one, math::vec3(1.0f, 1.0f, 5.0f))},
        {"turned under a stretched parent",
         math::scale(one, math::vec3(4.0f, 3.0f, 0.5f)) * math::rotate(one, 0.785f, math::vec3(0.0f, 1.0f, 0.0f))},
        {"leaning", math::scale(one, math::vec3(1.0f, 3.0f, 1.0f)) * math::rotate(one, 0.6f, math::vec3(0.0f, 0.0f, 1.0f))}};
    for(const auto& item : cases)
    {
        source.world = item.world;
        nav_triangles all;
        extract_nav_triangles({source}, math::bbox(math::vec3(-2000.0f), math::vec3(2000.0f)), all);
        require(all.get_triangle_count() >= placements.size(), "a box round everything holds every trunk");
        math::bbox reach;
        for(size_t v = 0; v < all.get_vertex_count(); ++v)
        {
            reach.add_point(math::vec3(all.vertices[v * 3], all.vertices[v * 3 + 1], all.vertices[v * 3 + 2]));
        }
        // Tiles over the whole of it: each must hold what the box round everything holds there.
        constexpr int tiles = 40;
        const math::vec3 step = (reach.max - reach.min) / float(tiles);
        int short_tiles = 0;
        for(int z = 0; z < tiles; ++z)
        {
            for(int x = 0; x < tiles; ++x)
            {
                const math::vec3 low(reach.min.x + float(x) * step.x, reach.min.y - 1.0f, reach.min.z + float(z) * step.z);
                const math::bbox tile(low, math::vec3(low.x + step.x, reach.max.y + 1.0f, low.z + step.z));
                nav_triangles found;
                extract_nav_triangles({source}, tile, found);
                short_tiles += count_vertices_within(found, tile) == count_vertices_within(all, tile) ? 0 : 1;
            }
        }
        check(short_tiles == 0,
              "every tile holds the trunks that reach it, the component " + std::string(item.name) + ": " + std::to_string(short_tiles) +
                  " of " + std::to_string(tiles * tiles) + " miss some");
    }
}

void test_scheduler_keeps_the_latest()
{
    const auto config = make_standard_config();
    const auto sources = make_test_scene();
    auto with_block = sources;
    with_block.push_back(make_box(9, math::vec3(20.0f, 1.0f, 8.0f), math::vec3(3.0f, 2.0f, 3.0f)));
    const nav_tile_coord coord{1, 0};
    const auto expected = build_nav_tile(make_input(config, coord, with_block));

    for(const auto mode : {nav_schedule_mode::workers, nav_schedule_mode::main_thread})
    {
        const std::string name = mode == nav_schedule_mode::workers ? " on the background pool" : " on the main thread";
        nav_scheduler_settings settings;
        settings.mode = mode;
        nav_build_scheduler scheduler(settings);
        std::vector<nav_build_request> requests(2);
        requests[0].owner = 1;
        requests[0].input = make_input(config, coord, sources);
        requests[1].owner = 1;
        requests[1].source_hash = 42;
        requests[1].input = make_input(config, coord, with_block);
        check_eq(scheduler.get_pending_count(), 0, "a new scheduler has nothing pending" + name);
        const auto results = build_with(scheduler, std::move(requests), "the tile builds" + name);
        check_eq(results.size(), 1, "one tile comes back for two requests" + name);
        if(!results.empty())
        {
            const auto& result = results.begin()->second;
            check(result.source_hash == 42 && result.output.data == expected.data, "it is the latest request's tile" + name);
        }

        std::vector<nav_build_request> cancelled(3);
        for(size_t i = 0; i < cancelled.size(); ++i)
        {
            cancelled[i].owner = 7;
            cancelled[i].input = make_input(config, {int32_t(i), 1}, sources);
        }
        for(auto& request : cancelled)
        {
            scheduler.request(std::move(request));
        }
        scheduler.cancel_owner(7);
        const auto after_cancel = build_with(scheduler, {}, "the cancelled builds end" + name);
        check(after_cancel.empty(), "a cancelled owner's tiles do not come back" + name);
        check(scheduler.is_idle() && scheduler.get_pending_count() == 0, "the scheduler is idle after" + name);

        if(mode == nav_schedule_mode::main_thread)
        {
            // A build that finished and was not taken, then cancelled, never passes for the next request of its tile.
            nav_build_request first;
            first.owner = 8;
            first.input = make_input(config, coord, sources);
            scheduler.request(std::move(first));
            scheduler.run_budget(std::chrono::minutes(1));
            scheduler.cancel_owner(8);
            std::vector<nav_build_request> second(1);
            second[0].owner = 8;
            second[0].source_hash = 77;
            second[0].input = make_input(config, coord, with_block);
            const auto after = build_with(scheduler, std::move(second), "the tile requested again builds");
            check(after.size() == 1 && after.begin()->second.source_hash == 77 && after.begin()->second.output.data == expected.data,
                  "only the request after the cancel comes back");
        }
    }
}

void test_two_volumes_stitch()
{
    const auto config = make_standard_config();
    const std::vector<nav_source> ground = {make_ground(1, math::vec2(-8.0f), math::vec2(40.0f, 24.0f))};
    nav_world world;
    world.configure({nav_agent_type{}}, config.tile_size);
    auto left = build_nav_tile(make_input(config, {0, 0}, ground));
    auto right = build_nav_tile(make_input(config, {1, 0}, ground));
    require(left.error.empty() && right.error.empty(), "both tiles build");
    const auto left_bytes = left.data;
    check(world.set_tile(0, {0, 0}, 1, std::move(left.data), 0, nullptr) == nav_tile_commit::added, "the first volume's tile goes in");
    check(world.set_tile(0, {1, 0}, 2, std::move(right.data), 0, nullptr) == nav_tile_commit::added, "the second volume's tile goes in");

    const dtNavMesh& mesh = *world.get_navmesh(0);
    const dtMeshTile* left_tile = mesh.getTileAt(0, 0, 0);
    const dtMeshTile* right_tile = mesh.getTileAt(1, 0, 0);
    require(left_tile != nullptr && right_tile != nullptr, "the mesh holds both tiles");
    const dtTileRef right_ref = mesh.getTileRef(right_tile);
    size_t crossing = 0;
    for(int p = 0; p < left_tile->header->polyCount; ++p)
    {
        for(unsigned int link = left_tile->polys[p].firstLink; link != DT_NULL_LINK; link = left_tile->links[link].next)
        {
            const dtPolyRef ref = left_tile->links[link].ref;
            crossing += mesh.decodePolyIdTile(ref) == mesh.decodePolyIdTile(right_ref) ? 1 : 0;
        }
    }
    check(crossing > 0, "the tiles link across their border");
    mesh_query query(mesh);
    check(query.has_path(math::vec3(3.0f, 0.0f, 8.0f), math::vec3(29.0f, 0.0f, 8.0f)), "a path crosses from one volume to the other");

    auto third = left_bytes;
    check(world.set_tile(0, {0, 0}, 3, std::move(third), 0, nullptr) == nav_tile_commit::conflict,
          "a tile another owner holds is refused");
    check_eq(world.get_conflicts().size(), 1, "the refusal is recorded");
    world.forget_refused(3,
                         [](uint32_t, const nav_tile_coord& coord)
                         {
                             return coord == nav_tile_coord{0, 0};
                         });
    check_eq(world.get_conflicts().size(), 1, "a refusal its owner still asks for is kept");
    world.forget_refused(3,
                         [](uint32_t, const nav_tile_coord&)
                         {
                             return false;
                         });
    check(world.get_conflicts().empty(), "a refusal its owner no longer asks for is forgotten");
    check(world.set_tile(0, {0, 0}, 3, left_bytes, 0, nullptr) == nav_tile_commit::conflict, "the tile is refused again");
    check(world.find_tile(0, {0, 0}) != nullptr && world.find_tile(0, {0, 0})->owner == 1, "the holder keeps the tile");
    const auto revision = world.get_revision();
    check_eq(world.remove_owner(1), 1, "the holder's tile goes with it");
    check(world.get_revision() > revision, "removing a tile changes the revision");
    check(world.get_conflicts().empty(), "and its conflicts go too");
    check(world.set_tile(0, {0, 0}, 3, left_bytes, 0, nullptr) == nav_tile_commit::added, "the freed place takes the other owner's tile");
    check(world.set_tile(0, {2, 0}, 3, left_bytes, 0, nullptr) == nav_tile_commit::rejected,
          "a tile's data at another place is refused");
}

void test_world_grows()
{
    constexpr int32_t count = 17;
    constexpr float tile_size = 4.0f;
    const auto config = make_nav_build_config(nav_agent_type{}, nav_detail::coarse, tile_size);
    const std::vector<nav_source> ground = {make_ground(1, math::vec2(-4.0f), math::vec2(float(count) * tile_size + 4.0f))};
    nav_world world;
    world.configure({nav_agent_type{}}, tile_size);
    const uint64_t epoch = world.get_mesh_epoch();
    for(int32_t z = 0; z < count; ++z)
    {
        for(int32_t x = 0; x < count; ++x)
        {
            nav_build_request request;
            request.owner = 1;
            request.input = make_input(config, {x, z}, ground);
            world.get_scheduler().request(std::move(request));
        }
    }
    nav_sync_budget budget;
    budget.max_tiles = 1000;
    budget.build_time = std::chrono::microseconds(5000);
    size_t built = 0;
    wait_until(
        [&]()
        {
            built += world.sync(budget);
            note_progress();
            return world.get_scheduler().is_idle();
        },
        std::chrono::minutes(2),
        "every tile of the large ground builds");
    check_eq(built, size_t(count * count), "the commit point swaps every tile in");
    check_eq(world.get_tiles(0).size(), size_t(count * count), "the world holds them all, past the mesh's first room");
    check(world.get_mesh_epoch() > epoch, "making the mesh again larger changes the mesh epoch");
    mesh_query query(*world.get_navmesh(0));
    check(query.has_path(math::vec3(1.0f, 0.0f, 1.0f), math::vec3(float(count) * tile_size - 1.0f, 0.0f, float(count) * tile_size - 1.0f)),
          "a path crosses the grown mesh corner to corner");
}

void test_format_round_trip()
{
    const auto config = make_standard_config();
    const auto sources = make_test_scene();
    nav_data data;
    data.detour_version = get_nav_detour_version();
    data.tile_size = config.tile_size;
    nav_data_agent_type agent;
    agent.name = nav_agent_type{}.name;
    agent.config_hash = hash_nav_build_config(config);
    for(const auto& coord : {nav_tile_coord{0, 0}, nav_tile_coord{1, 0}})
    {
        auto output = build_nav_tile(make_input(config, coord, sources, coord.x == 1));
        require(output.error.empty(), "the tile builds");
        nav_data_tile tile;
        tile.x = coord.x;
        tile.z = coord.z;
        tile.source_hash = 1000u + uint64_t(coord.x);
        tile.data = std::move(output.data);
        tile.voxel_cache = output.voxel_cache;
        agent.tiles.push_back(std::move(tile));
    }
    data.agent_types.push_back(agent);
    nav_data_agent_type other;
    other.name = "Ogre";
    data.agent_types.push_back(other);

    const auto bytes = write_nav_data_bytes(data);
    require(!bytes.empty(), "the data writes");
    const auto read = read_nav_data_bytes(bytes);
    require(read != nullptr, "the bytes read back");
    check(read->detour_version == data.detour_version && read->tile_size == data.tile_size, "the header survives");
    require(read->agent_types.size() == 2, "both agent types survive");
    const auto& read_agent = read->agent_types[0];
    check(read_agent.name == agent.name && read_agent.config_hash == agent.config_hash, "the agent type survives");
    const auto get_cache = [](const nav_data_tile& tile)
    {
        return tile.voxel_cache ? *tile.voxel_cache : std::vector<uint8_t>();
    };
    bool tiles_same = read_agent.tiles.size() == agent.tiles.size();
    for(size_t i = 0; tiles_same && i < agent.tiles.size(); ++i)
    {
        const auto& a = agent.tiles[i];
        const auto& b = read_agent.tiles[i];
        tiles_same = a.x == b.x && a.z == b.z && a.layer == b.layer && a.source_hash == b.source_hash && a.data == b.data &&
                     get_cache(a) == get_cache(b);
    }
    check(tiles_same, "every tile survives, its voxel cache included");
    check(write_nav_data_bytes(*read) == bytes, "written again it is the same bytes");

    const auto path = temp_path("navigation_build/round_trip.nav");
    require(save_nav_data(path, data), "the file saves");
    const auto loaded = load_nav_data(path);
    check(loaded && write_nav_data_bytes(*loaded) == bytes, "the file loads to the same data");
    check(load_nav_data(temp_path("navigation_build/missing.nav")) == nullptr, "a missing file loads as none");

    auto truncated = bytes;
    truncated.resize(truncated.size() / 2);
    check(read_nav_data_bytes(truncated) == nullptr, "a damaged file reads as none");
    auto other_version = data;
    other_version.detour_version += 1;
    check(read_nav_data_bytes(write_nav_data_bytes(other_version)) == nullptr, "tiles of another Detour version read as none");

    // Play puts a bake in the world as the nav system does: a volume names the bake's key.
    auto keyed = std::make_shared<nav_data>(*read);
    keyed->key = 0x5eedu;
    scene scn("navigation build");
    auto volume = scene::create_entity(*scn.registry, "volume");
    (void)volume.get_or_emplace<active_component>();
    volume.emplace<nav_mesh_volume_component>().set_bake_key(keyed->key);
    const uint64_t owner = get_nav_volume_info(volume).owner;
    const auto put_in = [&](nav_world& world)
    {
        nav_system system;
        system.publish(keyed);
        system.sync_volumes(*scn.registry, world, false);
        return world.get_tiles(0).size();
    };
    nav_world world;
    world.configure({nav_agent_type{}}, config.tile_size);
    nav_agent_type wider;
    wider.radius += 0.2f;
    nav_world stale_world;
    stale_world.configure({wider}, config.tile_size);
    check_eq(put_in(stale_world), 0, "tiles built with another config of the agent type are left out");
    check_eq(put_in(world), 2, "both tiles go into the world, the unknown agent type left out");
    const auto* tile = world.find_tile(0, {1, 0});
    check(tile && tile->owner == owner && tile->source_hash == 1001u && tile->voxel_cache,
          "a tile keeps its volume as owner, its hash and its cache");
    check(tile && tile->voxel_cache == keyed->agent_types[0].tiles[1].voxel_cache, "the world shares the bake's cache");
    nav_world other_size;
    other_size.configure({nav_agent_type{}}, 8.0f);
    check_eq(put_in(other_size), 0, "tiles of another size go into no world");

    check(get_nav_bake_path(0x1234u).generic_string() == "app:/compiled/.navmesh/0000000000001234.nav",
          "a bake's file is named by its key in the compiled cache");
}

void test_gather_reads_colliders()
{
    entt::registry registry;
    const auto make_body = [&](const std::string& name, rigidbody_type type, bool sensor)
    {
        auto entity = scene::create_entity(registry, name);
        (void)entity.get_or_emplace<active_component>();
        auto& transform = entity.get<transform_component>();
        transform.set_position_global(math::vec3(5.0f, 1.0f, 5.0f));
        transform.set_rotation_euler_global(math::vec3(0.0f, 90.0f, 0.0f));
        auto& body = entity.emplace<physics_component>();
        body.set_body_type(type);
        body.set_is_sensor(sensor);
        physics_box_shape box;
        box.center = math::vec3(0.0f, 0.5f, 0.0f);
        box.extends = math::vec3(1.0f, 2.0f, 3.0f);
        body.set_shapes({physics_compound_shape{box}});
        return entity;
    };
    auto wall = make_body("wall", rigidbody_type::static_body, false);

    std::vector<nav_source> sources;
    const auto result = gather_nav_sources(wall, {}, sources);
    check_eq(result.pending, 0, "a box waits for nothing");
    require(sources.size() == 1, "a static box collider is one source");
    const auto& box = sources[0];
    check(box.kind == nav_source_kind::box, "it is a box");
    check_near(box.bounds.min.x, 3.5f, 0.001f, "turned a quarter, its depth runs along x (min x)");
    check_near(box.bounds.max.x, 6.5f, 0.001f, "max x");
    check_near(box.bounds.min.y, 0.5f, 0.001f, "its centre is raised half a metre (min y)");
    check_near(box.bounds.max.y, 2.5f, 0.001f, "max y");
    check_near(box.bounds.min.z, 4.5f, 0.001f, "its width runs along z (min z)");
    check_near(box.bounds.max.z, 5.5f, 0.001f, "max z");
    check(box.hash != 0, "the source has a content hash");

    std::vector<nav_source> again;
    gather_nav_sources(wall, {}, again);
    check(hash_nav_sources(sources) == hash_nav_sources(again), "gathering twice hashes alike");
    wall.get<transform_component>().set_position_global(math::vec3(6.0f, 1.0f, 5.0f));
    again.clear();
    gather_nav_sources(wall, {}, again);
    check(hash_nav_sources(sources) != hash_nav_sources(again), "a moved collider hashes otherwise");

    auto ball = scene::create_entity(registry, "ball");
    (void)ball.get_or_emplace<active_component>();
    ball.get<transform_component>().set_position_global(math::vec3(20.0f, 1.0f, 20.0f));
    ball.get<transform_component>().set_scale_global(math::vec3(1.0f, 2.0f, 3.0f));
    {
        auto& body = ball.emplace<physics_component>();
        body.set_body_type(rigidbody_type::static_body);
        physics_sphere_shape sphere;
        sphere.center = math::vec3(0.0f, 1.0f, 0.0f);
        sphere.radius = 0.5f;
        physics_capsule_shape capsule;
        capsule.radius = 0.5f;
        capsule.length = 2.0f;
        body.set_shapes({physics_compound_shape{sphere}, physics_compound_shape{capsule}});
    }
    std::vector<nav_source> round;
    gather_nav_sources(ball, {}, round);
    require(round.size() == 2, "a sphere and a capsule are two sources");
    check(round[0].kind == nav_source_kind::sphere, "a scaled sphere stays a sphere");
    check_near(round[0].size.x, 1.5f, 0.001f, "its radius grows by the largest scale, as the physics grows it");
    check_near(round[0].bounds.get_center().y, 3.0f, 0.001f, "its centre moves with the scale");
    check(round[1].kind == nav_source_kind::capsule, "a scaled capsule stays a capsule");
    check_near(round[1].size.x, 1.5f, 0.001f, "its radius grows by the largest stretch across its axis");
    check_near(round[1].size.y, 4.0f, 0.001f, "its length grows by the scale along its axis");

    auto falling = make_body("falling", rigidbody_type::dynamic, false);
    auto trigger = make_body("trigger", rigidbody_type::static_body, true);
    std::vector<nav_source> none;
    gather_nav_sources(falling, {}, none);
    gather_nav_sources(trigger, {}, none);
    check(none.empty(), "dynamic bodies and sensors are not navigation geometry");

    nav_source_index index;
    check_eq(gather_registry_nav_sources(registry, {}, index), 0, "the scene gathers with nothing loading");
    check_eq(index.get_entity_count(), 2, "the index holds the wall and the ball, the entities with sources");
    const auto found = index.query(math::bbox(math::vec3(0.0f), math::vec3(16.0f)));
    check(found.size() == 1 && found[0].kind == nav_source_kind::box, "a tile over the wall finds its box");
    check(index.query(math::bbox(math::vec3(100.0f), math::vec3(116.0f))).empty(), "a tile far away finds nothing");
}

/// A static box collider on a new entity of @p registry: its centre and full size in world space.
auto add_box_body(entt::registry& registry, const std::string& name, const math::vec3& center, const math::vec3& size)
    -> entt::handle
{
    auto entity = scene::create_entity(registry, name);
    (void)entity.get_or_emplace<active_component>();
    entity.get<transform_component>().set_position_global(center);
    auto& body = entity.emplace<physics_component>();
    body.set_body_type(rigidbody_type::static_body);
    physics_box_shape box;
    box.extends = size;
    body.set_shapes({physics_compound_shape{box}});
    return entity;
}

/// A Nav Mesh Volume on a new entity of @p registry.
auto add_volume(entt::registry& registry, const std::string& name, const math::vec3& center, const math::vec3& size)
    -> entt::handle
{
    auto entity = scene::create_entity(registry, name);
    (void)entity.get_or_emplace<active_component>();
    entity.get<transform_component>().set_position_global(center);
    auto& volume = entity.emplace<nav_mesh_volume_component>();
    volume.size = size;
    return entity;
}

/// The plan of @p volume in @p registry for the default agent type.
auto plan_volume(entt::registry& registry, entt::handle volume) -> nav_volume_plan
{
    const auto info = get_nav_volume_info(volume);
    nav_scene_sources sources;
    sources.gather(registry, {info}, NAV_DEFAULT_TILE_SIZE);
    return plan_nav_volume(info, sources, {nav_agent_type{}}, NAV_DEFAULT_TILE_SIZE, {});
}

auto find_plan_tile(const nav_volume_plan& plan, const nav_tile_coord& coord) -> const nav_tile_plan*
{
    const auto found = std::find_if(plan.tiles.begin(),
                                    plan.tiles.end(),
                                    [&](const nav_tile_plan& tile)
                                    {
                                        return tile.coord == coord;
                                    });
    return found != plan.tiles.end() ? &*found : nullptr;
}

void test_volume_overlaps()
{
    const auto make_volume = [](math::vec3 min, math::vec3 max, uint32_t agent_types)
    {
        nav_volume_info volume;
        volume.bounds = math::bbox(min, max);
        volume.agent_types.bits = agent_types;
        return volume;
    };
    // Two tiles by two, the same two tiles by one beside it, and one far away; tiles are 16 metres.
    std::vector<nav_volume_info> volumes;
    volumes.push_back(make_volume({1.0f, 0.0f, 1.0f}, {31.0f, 4.0f, 31.0f}, ~0u));
    volumes.push_back(make_volume({17.0f, 0.0f, 1.0f}, {47.0f, 4.0f, 15.0f}, ~0u));
    volumes.push_back(make_volume({101.0f, 0.0f, 101.0f}, {111.0f, 4.0f, 111.0f}, ~0u));
    auto overlaps = find_nav_volume_overlaps(volumes, 16.0f, 1);
    require(overlaps.size() == 1, "only the two volumes that share a tile overlap");
    check(overlaps[0].first == 0 && overlaps[0].second == 1, "the pair is named by place, first before second");
    check_eq(overlaps[0].tiles, 1, "they share the one tile at (1, 0)");
    check_eq(overlaps[0].agent_types, 1u, "for the one agent type the project has");

    volumes[0].agent_types.bits = 1u;
    volumes[1].agent_types.bits = 2u;
    overlaps = find_nav_volume_overlaps(volumes, 16.0f, 2);
    check(overlaps.empty(), "volumes built for different agent types share no tile");
    volumes[0].agent_types.bits = ~0u;
    volumes[1].agent_types.bits = ~0u;
    overlaps = find_nav_volume_overlaps(volumes, 16.0f, 2);
    require(overlaps.size() == 1, "volumes that both build for every agent type overlap again");
    check_eq(overlaps[0].agent_types, 3u, "for both agent types the project has, not the bits past them");

    // A box in tiles of its own shares none.
    volumes[1] = make_volume({33.0f, 0.0f, 1.0f}, {47.0f, 4.0f, 15.0f}, ~0u);
    check(find_nav_volume_overlaps(volumes, 16.0f, 1).empty(), "volumes in tiles of their own do not overlap");
}

void test_volume_plans_alike()
{
    scene scn("navigation");
    auto& registry = *scn.registry;
    add_box_body(registry, "ground", math::vec3(16.0f, -0.5f, 16.0f), math::vec3(40.0f, 1.0f, 40.0f));
    auto wall = add_box_body(registry, "wall", math::vec3(8.0f, 1.0f, 8.0f), math::vec3(4.0f, 2.0f, 0.5f));
    auto volume = add_volume(registry, "volume", math::vec3(16.0f, 2.0f, 16.0f), math::vec3(30.0f, 8.0f, 30.0f));

    const auto plan = plan_volume(registry, volume);
    check_eq(plan.agents.size(), 1, "the volume builds for the one agent type");
    check_eq(plan.tiles.size(), 4, "its box covers two tiles by two");
    check(plan.key != 0, "the plan has a key");
    check(get_nav_volume_owner(get_nav_volume_info(volume).id) == plan.owner, "the plan belongs to the volume's owner");
    for(const auto& tile : plan.tiles)
    {
        check(!tile.input.sources.empty(), "every tile reads the ground");
        check(tile.input.keep_voxel_cache, "Runtime Updates Obstacles keeps a voxel cache");
    }
    const auto again = plan_volume(registry, volume);
    check(again.key == plan.key, "planning twice gives the same key");

    wall.get<transform_component>().set_position_global(math::vec3(7.0f, 1.0f, 8.0f));
    const auto moved = plan_volume(registry, volume);
    check(moved.key != plan.key, "a moved wall changes the key");
    size_t changed = 0;
    for(const auto& tile : moved.tiles)
    {
        const auto* before = find_plan_tile(plan, tile.coord);
        changed += before != nullptr && before->hash != tile.hash ? 1 : 0;
    }
    check_eq(changed, 1, "only the tile the wall stands in plans otherwise");
    check(find_plan_tile(moved, {0, 0})->hash != find_plan_tile(plan, {0, 0})->hash, "and that is the wall's tile");

    volume.get<nav_mesh_volume_component>().agent_types.bits = 0;
    check(plan_volume(registry, volume).tiles.empty(), "a volume for no agent type plans no tile");
}

void test_areas_mark_and_leave_out()
{
    scene scn("navigation");
    auto& registry = *scn.registry;
    add_box_body(registry, "ground", math::vec3(8.0f, -0.5f, 8.0f), math::vec3(14.0f, 1.0f, 14.0f));
    auto volume = add_volume(registry, "volume", math::vec3(8.0f, 2.0f, 8.0f), math::vec3(12.0f, 8.0f, 12.0f));

    auto swamp = scene::create_entity(registry, "swamp");
    (void)swamp.get_or_emplace<active_component>();
    swamp.get<transform_component>().set_position_global(math::vec3(8.0f, 0.0f, 8.0f));
    auto& area = swamp.emplace<nav_area_component>();
    area.mode = nav_area_mode::mark_volume;
    area.area.index = 3;
    area.size = math::vec3(2.0f, 2.0f, 2.0f);

    auto plan = plan_volume(registry, volume);
    require(plan.tiles.size() == 1, "the volume is one tile");
    require(plan.tiles[0].input.marks.size() == 1, "the area marks the tile it stands in");
    check_eq(plan.tiles[0].input.marks[0].area, 3, "with its area");
    const auto marked_key = plan.key;

    area.agent_types.bits = 2;
    plan = plan_volume(registry, volume);
    check(plan.tiles[0].input.marks.empty(), "an area for another agent type marks nothing");
    check(plan.key != marked_key, "and the key says so");

    auto rubble = scene::create_entity(registry, "rubble");
    (void)rubble.get_or_emplace<active_component>();
    auto& modifier = rubble.emplace<nav_area_component>();
    modifier.mode = nav_area_mode::mark_geometry;
    modifier.area.index = 4;
    auto stone = add_box_body(registry, "stone", math::vec3(4.0f, 0.5f, 4.0f), math::vec3(1.0f, 1.0f, 1.0f));
    stone.get<transform_component>().set_parent(rubble, false);
    plan = plan_volume(registry, volume);
    const auto stone_source = std::find_if(plan.tiles[0].input.sources.begin(),
                                           plan.tiles[0].input.sources.end(),
                                           [](const nav_source& source)
                                           {
                                               return source.area == 4;
                                           });
    check(stone_source != plan.tiles[0].input.sources.end(), "a child's geometry makes ground of its parent's area");

    modifier.mode = nav_area_mode::leave_out;
    const size_t with_stone = plan.tiles[0].input.sources.size();
    plan = plan_volume(registry, volume);
    check_eq(plan.tiles[0].input.sources.size(), with_stone - 1, "Leave Out drops the child's geometry");
    modifier.agent_types.bits = 2;
    plan = plan_volume(registry, volume);
    check_eq(plan.tiles[0].input.sources.size(), with_stone, "Leave Out for another agent type keeps it");
}

void test_volume_file_applies()
{
    scene scn("navigation");
    auto& registry = *scn.registry;
    add_box_body(registry, "ground", math::vec3(16.0f, -0.5f, 8.0f), math::vec3(40.0f, 1.0f, 20.0f));
    auto volume = add_volume(registry, "volume", math::vec3(16.0f, 2.0f, 8.0f), math::vec3(30.0f, 8.0f, 12.0f));
    const auto plan = plan_volume(registry, volume);
    require(plan.tiles.size() == 2, "the volume is two tiles");

    std::vector<std::string> errors;
    const auto data = build_nav_volume(plan, &errors);
    require(data != nullptr && errors.empty(), "the volume builds");
    check(data->key == plan.key, "its file carries the plan's key");
    require(data->agent_types.size() == 1 && data->agent_types[0].tiles.size() == 2, "the file holds both tiles");

    nav_build_scheduler scheduler(nav_scheduler_settings{nav_schedule_mode::workers, 2});
    std::vector<nav_build_request> requests;
    for(const auto& tile : plan.tiles)
    {
        requests.push_back({tile.agent_type, plan.owner, tile.hash, tile.input});
    }
    const auto results = build_with(scheduler, requests, "the volume's tiles");
    nav_built_tiles built;
    for(const auto& [coord, result] : results)
    {
        built[{result.agent_type, coord}] = {result.source_hash, result.output.data, result.output.voxel_cache, result.output.graph};
    }
    const auto assembled = assemble_nav_data(plan, built);
    require(assembled != nullptr, "the scheduler's tiles assemble into the file");
    check(write_nav_data_bytes(*assembled) == write_nav_data_bytes(*data), "the same bytes as the volume built at once");
    built.erase(built.begin());
    check(assemble_nav_data(plan, built) == nullptr, "a file is not assembled while a tile is missing");

    nav_world world;
    nav_system::configure_world(world, {nav_agent_type{}}, NAV_DEFAULT_TILE_SIZE);
    nav_system system;
    system.publish(data);
    volume.get<nav_mesh_volume_component>().set_bake_key(data->key);
    system.sync_volumes(registry, world, false);
    check_eq(world.get_tiles(0).size(), 2, "the bake key puts the volume's tiles in the world");
    check(system.find_applied(plan.owner) == data, "the system knows which file the volume has in");
    check(world.find_tile(0, {0, 0})->owner == plan.owner, "the tiles are the volume's");
    const auto revision = world.get_revision();
    system.sync_volumes(registry, world, false);
    check(world.get_revision() == revision, "a volume already in changes nothing");

    volume.get<nav_mesh_volume_component>().bake = nav_bake::in_game;
    system.sync_volumes(registry, world, true);
    check(world.get_tiles(0).empty(), "a Bake In Game volume starts play without the editor's tiles");
    volume.get<nav_mesh_volume_component>().bake = nav_bake::ahead_of_time;
    system.sync_volumes(registry, world, false);
    check_eq(world.get_tiles(0).size(), 2, "back in the editor its baked tiles return");

    registry.destroy(volume.entity());
    system.sync_volumes(registry, world, false);
    check(world.get_tiles(0).empty(), "the tiles go with the volume");
    check(system.find_applied(plan.owner) == nullptr, "and the system forgets it");
}

template<typename T>
auto round_trip(const T& value) -> T
{
    std::stringstream stream;
    {
        auto ar = ser20::create_oarchive_associative(stream);
        try_save(ar, ser20::make_nvp("value", value));
    }
    T loaded{};
    auto ar = ser20::create_iarchive_associative(stream);
    try_load(ar, ser20::make_nvp("value", loaded));
    return loaded;
}

void test_components_round_trip()
{
    nav_mesh_volume_component volume;
    volume.size = math::vec3(48.0f, 12.0f, 20.0f);
    volume.agent_types.bits = 5;
    volume.geometry = nav_geometry::both;
    volume.include_layers.mask = 6;
    volume.bake = nav_bake::in_game;
    volume.runtime_updates = nav_runtime_updates::geometry;
    volume.detail = nav_detail::fine;
    volume.set_bake_key(0xfedcba9876543210ull);
    const auto loaded = round_trip(volume);
    check(loaded.size == volume.size, "the size survives");
    check_eq(loaded.agent_types.bits, 5u, "the agent types survive");
    check(loaded.geometry == nav_geometry::both && loaded.bake == nav_bake::in_game, "geometry and bake survive");
    check(loaded.runtime_updates == nav_runtime_updates::geometry && loaded.detail == nav_detail::fine,
          "runtime updates and detail survive");
    check_eq(loaded.include_layers.mask, 6, "the layers survive");
    check(loaded.get_bake_key() == 0xfedcba9876543210ull, "the 64-bit bake key survives whole");

    nav_area_component area;
    area.mode = nav_area_mode::leave_out;
    area.area.index = 7;
    area.shape = nav_area_shape::cylinder;
    area.size = math::vec3(3.0f, 4.0f, 5.0f);
    area.agent_types.bits = 3;
    const auto area_loaded = round_trip(area);
    check(area_loaded.mode == nav_area_mode::leave_out && area_loaded.shape == nav_area_shape::cylinder,
          "the area's mode and shape survive");
    check_eq(area_loaded.area.index, 7, "its area survives");
    check(area_loaded.size == area.size && area_loaded.agent_types.bits == 3u, "its size and agent types survive");

    settings project;
    auto& navigation = project.navigation;
    navigation.agent_types.push_back(nav_agent_type{"Giant", 1.2f, 4.0f, 0.8f, 30.0f});
    navigation.areas.push_back(nav_area_type{"Swamp", 3.0f, math::color(0.2f, 0.5f, 0.2f, 1.0f)});
    navigation.areas[0].name = "Renamed";
    navigation.tile_size = 24.0f;
    const auto settings_loaded = round_trip(project).navigation;
    check_eq(settings_loaded.agent_types.size(), 2, "both agent types survive");
    check(settings_loaded.agent_types[1] == navigation.agent_types[1], "the second agent type survives");
    check_eq(settings_loaded.areas.size(), 4, "the built-in areas and the project's own survive");
    check(settings_loaded.areas[0].name == "Walkable", "a built-in area keeps its name");
    check(settings_loaded.areas[3].name == "Swamp" && settings_loaded.areas[3].cost == 3.0f, "the project's area survives");
    check_eq(settings_loaded.tile_size, 24.0f, "the tile size survives");
}

void run_navigation_build_suite(rtti::context& ctx)
{
    (void)ctx;
    install_nav_library_hooks();
    RUN_CASE(test_tiles_build_alike_on_every_thread());
    RUN_CASE(test_voxel_cache_marks_and_restores());
    RUN_CASE(test_slopes_and_colliders());
    RUN_CASE(test_convex_mesh_colliders_are_solid());
    RUN_CASE(test_terrain_holes_stay_open());
    RUN_CASE(test_foliage_trunks_block());
    RUN_CASE(test_stretched_foliage_reaches_every_tile());
    RUN_CASE(test_scheduler_keeps_the_latest());
    RUN_CASE(test_two_volumes_stitch());
    RUN_CASE(test_world_grows());
    RUN_CASE(test_format_round_trip());
    RUN_CASE(test_gather_reads_colliders());
    RUN_CASE(test_volume_overlaps());
    RUN_CASE(test_volume_plans_alike());
    RUN_CASE(test_areas_mark_and_leave_out());
    RUN_CASE(test_volume_file_applies());
    RUN_CASE(test_components_round_trip());
}

} // namespace

REGISTER_TEST_SUITE("navigation build", run_navigation_build_suite)
