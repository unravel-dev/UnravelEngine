/*
 * Validation suite for navigation queries: paths, reachability, islands, raycasts, random points, area costs, cost
 * overlays and the thread contract.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "navigation query"
 *
 * What it pins:
 *   - a path goes around a wall through its gap and up a flight of stairs onto a platform, whole;
 *   - a target a little off the mesh gives a partial path to the nearest point, saying how far; one far off fails and
 *     says why; a search past its budget ends partial and names the budget;
 *   - two grounds with a gap are two islands, the larger first; a target on the other island is answered by the islands
 *     without a search, and its path ends at the nearest point the start connects to; a bridge makes them one;
 *   - an expensive area is walked around, and through when a filter makes it cheap; an excluded area is kept off, and
 *     reachability then searches; an area cheaper than plain ground draws the path along it; a cost overlay keeps a
 *     path off ground baked walkable until it goes, and a shape smaller than a polygon gives the polygon its area;
 *   - a raycast stops at a wall with the wall's normal, passes open ground, and is blocked where a start off the mesh
 *     begins; the nearest edge is the wall's; a sampled point lies on the ground under it;
 *   - a random point lies in its circle on the start's island, and a seed picks the same point again;
 *   - a query from another thread fails with a sentence, and runs inside a read scope; queries in the frame's parallel
 *     loops run each frame while tiles are swapped in at the commit point; path requests from another thread are
 *     answered there;
 *   - Nav Areas moved during play become cost overlays, are dropped when they move back, and all go at play end.
 */

#include "../tests.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/scene.h>
#include <engine/navigation/ecs/components/nav_area_component.h>
#include <engine/navigation/ecs/systems/nav_system.h>
#include <engine/navigation/nav_query.h>
#include <engine/navigation/nav_tile_builder.h>
#include <engine/navigation/nav_world.h>

#include <concurrency/parallel.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace unravel;
using namespace unravel::test;

namespace
{

/// The uuid whose last byte is @p index.
auto make_query_uuid(uint8_t index) -> hpp::uuid
{
    std::array<uint8_t, 16> bytes{};
    bytes[15] = index;
    return hpp::uuid(bytes);
}

/// A box source from @p min to @p max.
auto make_block(uint8_t id, const math::vec3& min, const math::vec3& max) -> nav_source
{
    nav_source source;
    source.entity = make_query_uuid(id);
    source.kind = nav_source_kind::box;
    source.world = math::translate(math::mat4(1.0f), (min + max) * 0.5f);
    source.size = max - min;
    source.bounds = math::bbox(min, max);
    return source;
}

/// Flat ground with its top at y = 0 from @p min_xz to @p max_xz.
auto make_floor(uint8_t id, const math::vec2& min_xz, const math::vec2& max_xz) -> nav_source
{
    return make_block(id, math::vec3(min_xz.x, -1.0f, min_xz.y), math::vec3(max_xz.x, 0.0f, max_xz.y));
}

/// A mark of @p area over the box from @p min to @p max.
auto make_area_mark(const math::vec3& min, const math::vec3& max, uint8_t area) -> nav_area_mark
{
    return nav_area_mark::make_box((min + max) * 0.5f, (max - min) * 0.5f, 0.0f, area);
}

/// Builds the tiles x 0..1, z 0 over @p sources and @p marks into @p world for owner 1, on this thread.
void build_into(nav_world& world, const std::vector<nav_source>& sources, const std::vector<nav_area_mark>& marks = {})
{
    const auto config = make_nav_build_config(nav_agent_type{}, nav_detail::standard, NAV_DEFAULT_TILE_SIZE);
    for(int32_t x = 0; x < 2; ++x)
    {
        nav_tile_input input;
        input.config = config;
        input.coord = {x, 0};
        input.min_y = -10.0f;
        input.max_y = 20.0f;
        input.sources = sources;
        input.marks = marks;
        auto output = build_nav_tile(std::move(input));
        require(output.error.empty(), "a test tile builds: " + output.error);
        const auto commit = world.set_tile(0, {x, 0}, 1, std::move(output.data), 0, nullptr);
        require(commit == nav_tile_commit::added, "a test tile goes in");
    }
}

/// A world of the default agent type on the default tile grid.
auto make_query_world() -> std::unique_ptr<nav_world>
{
    auto world = std::make_unique<nav_world>();
    world->configure({nav_agent_type{}}, NAV_DEFAULT_TILE_SIZE);
    return world;
}

/// Ground over both tiles with a wall across x = 16 from z 0 to 12, leaving a gap at z 12 to 16.
auto make_wall_scene() -> std::vector<nav_source>
{
    return {make_floor(1, math::vec2(0.0f, 0.0f), math::vec2(32.0f, 16.0f)),
            make_block(2, math::vec3(15.5f, 0.0f, 0.0f), math::vec3(16.5f, 3.0f, 12.0f))};
}

auto has_corner_beyond_z(const nav_path& path, float z) -> bool
{
    return std::any_of(path.corners.begin(),
                       path.corners.end(),
                       [z](const math::vec3& corner)
                       {
                           return corner.z > z;
                       });
}

auto contains(const std::string& text, const std::string& part) -> bool
{
    return text.find(part) != std::string::npos;
}

const math::vec3 k_left(8.0f, 0.0f, 4.0f);
const math::vec3 k_right(24.0f, 0.0f, 4.0f);

void test_paths_go_around_walls()
{
    auto world = make_query_world();
    build_into(*world, make_wall_scene());
    nav_path path;
    check(find_nav_path(*world, k_left, k_right, {}, path), "a path leads around the wall: " + path.reason);
    check(path.status == nav_path_status::complete && path.reason.empty(), "whole, with no reason");
    check(path.corners.size() >= 3, "it turns at the wall's end");
    check(has_corner_beyond_z(path, 11.5f), "through the gap past the wall's end");
    check(path.length > 20.0f, "longer than the line through the wall");
    check_near(path.cost, path.length, 0.01f, "plain ground costs its length");
    check(path.polygons_explored > 0 && !path.polygons.empty(), "it reports the polygons it looked at and walked");
    for(const auto& corner : path.corners)
    {
        const bool in_wall = corner.x > 15.4f && corner.x < 16.6f && corner.z < 12.0f;
        check(!in_wall, "no corner lies in the wall");
    }
    check_near(path.corners.front().x, k_left.x, 0.01f, "it starts at the start");
    check_near(path.corners.back().x, k_right.x, 0.01f, "and ends at the target");
}

void test_paths_climb_stairs()
{
    auto world = make_query_world();
    std::vector<nav_source> sources = {make_floor(1, math::vec2(0.0f, 0.0f), math::vec2(32.0f, 16.0f))};
    // Eight steps of a quarter metre up to a platform two metres high.
    for(uint8_t step = 0; step < 8; ++step)
    {
        const float x = 4.0f + float(step);
        sources.push_back(make_block(uint8_t(10 + step),
                                     math::vec3(x, 0.0f, 6.0f),
                                     math::vec3(x + 1.0f, 0.25f * float(step + 1), 10.0f)));
    }
    sources.push_back(make_block(30, math::vec3(12.0f, 0.0f, 6.0f), math::vec3(16.0f, 2.0f, 10.0f)));
    build_into(*world, sources);
    const math::vec3 top(14.0f, 2.0f, 8.0f);
    nav_path path;
    check(find_nav_path(*world, math::vec3(2.0f, 0.0f, 8.0f), top, {}, path), "a path climbs the stairs: " + path.reason);
    require(!path.corners.empty(), "the path has corners");
    check_near(path.corners.back().y, 2.0f, 0.3f, "it ends on the platform");
    check(path.length > 11.0f, "it walks the length of the stairs");
    const auto on_top = sample_nav_position(*world, top + math::vec3(0.0f, 0.5f, 0.0f), 1.0f);
    check(on_top.has_value() && std::abs(on_top->position.y - 2.0f) < 0.3f, "a sample above the platform lands on it");
}

void test_partial_paths_say_why()
{
    auto world = make_query_world();
    build_into(*world, make_wall_scene());

    nav_path path;
    const math::vec3 beyond_edge(4.0f, 0.0f, 19.0f);
    check(!find_nav_path(*world, k_left, beyond_edge, {}, path), "a target off the mesh is not reached");
    check(path.status == nav_path_status::partial, "the path is partial");
    check(contains(path.reason, "m from the navigation mesh"), "it says how far the target is: " + path.reason);
    require(!path.corners.empty(), "it has corners");
    check(path.corners.back().z < 16.0f && path.corners.back().z > 14.0f, "it ends at the mesh's edge nearest the target");

    check(!find_nav_path(*world, k_left, math::vec3(8.0f, 0.0f, 40.0f), {}, path), "a target far off is not reached");
    check(path.status == nav_path_status::failed && path.corners.empty(), "the path fails with no corners");
    check(contains(path.reason, "more than 8 m"), "it says the target is too far: " + path.reason);

    // A field of pillars cuts the ground into many polygons.
    std::vector<nav_source> field = {make_floor(1, math::vec2(0.0f, 0.0f), math::vec2(32.0f, 16.0f))};
    uint8_t id = 10;
    for(float x = 3.0f; x < 30.0f; x += 3.0f)
    {
        for(float z = 2.0f; z < 15.0f; z += 3.0f)
        {
            field.push_back(make_block(id++, math::vec3(x, 0.0f, z), math::vec3(x + 0.8f, 2.0f, z + 0.8f)));
        }
    }
    auto pillars = make_query_world();
    build_into(*pillars, field);
    pillars->set_path_search_budget(16);
    check_eq(pillars->get_path_search_budget(), 16, "the budget is set");
    const math::vec3 far_left(1.0f, 0.0f, 1.0f);
    const math::vec3 far_right(31.0f, 0.0f, 15.0f);
    check(!find_nav_path(*pillars, far_left, far_right, {}, path), "a search past its budget does not finish");
    check(path.status == nav_path_status::partial, "it ends partial");
    check(contains(path.reason, "budget of 16 polygons"), "it names the budget: " + path.reason);
    check(path.polygons_explored <= 16, "it looked at no more polygons than the budget");
    require(!path.corners.empty(), "it walks toward the target");
    check(math::distance(path.corners.back(), far_right) < math::distance(far_left, far_right),
          "and ends nearer the target than it began");
    pillars->set_path_search_budget(1);
    check_eq(pillars->get_path_search_budget(), 16, "a budget below the fewest Detour takes is raised to it");
    pillars->set_path_search_budget(4096);
    check(find_nav_path(*pillars, far_left, far_right, {}, path), "with the budget back it finishes: " + path.reason);
}

void test_islands_answer_without_search()
{
    auto world = make_query_world();
    build_into(*world,
               {make_floor(1, math::vec2(0.0f, 0.0f), math::vec2(14.0f, 16.0f)),
                make_floor(2, math::vec2(20.0f, 0.0f), math::vec2(28.0f, 16.0f))});
    const auto index = world->get_poly_index(0);
    require(index != nullptr, "the mesh has islands");
    const auto& islands = index->get_islands();
    require(islands.size() == 2, "two grounds with a gap are two islands");
    check(islands[0].area > islands[1].area, "the larger island first");
    check(islands[0].id == 1 && islands[1].id == 2, "numbered from 1");
    check(islands[0].bounds.max.x < 15.0f, "the larger island is the left ground");

    const auto start = sample_nav_position(*world, k_left, 1.0f);
    require(start.has_value(), "the start is on the mesh");
    check_eq(start->island, 1, "on the first island");

    const math::vec3 across(24.0f, 0.0f, 8.0f);
    const auto reach = check_nav_reachable(*world, k_left, across);
    check(!reach.is_reachable, "the other island is not reachable");
    check(!reach.searched, "the islands answer it without a search");
    check(contains(reach.reason, "another island"), "and say so: " + reach.reason);

    nav_path path;
    check(!find_nav_path(*world, k_left, across, {}, path), "no whole path leads to the other island");
    check(path.status == nav_path_status::partial && contains(path.reason, "another island"),
          "the path is partial and says why: " + path.reason);
    require(!path.corners.empty(), "it has corners");
    check(path.corners.back().x < 14.0f && path.corners.back().x > 12.0f, "it ends at the edge nearest the target");

    const auto same = check_nav_reachable(*world, k_left, math::vec3(2.0f, 0.0f, 12.0f));
    check(same.is_reachable && !same.searched, "a target on the same island is reachable without a search");

    build_into(*world,
               {make_floor(1, math::vec2(0.0f, 0.0f), math::vec2(14.0f, 16.0f)),
                make_floor(2, math::vec2(20.0f, 0.0f), math::vec2(28.0f, 16.0f)),
                make_floor(3, math::vec2(13.0f, 6.0f), math::vec2(21.0f, 10.0f))});
    const auto bridged = world->get_poly_index(0);
    check(bridged != index, "a changed mesh gets new tables");
    check_eq(bridged->get_islands().size(), 1, "a bridge makes the grounds one island");
    check(check_nav_reachable(*world, k_left, across).is_reachable, "and the far ground reachable");
}

void test_area_costs_and_exclusions()
{
    auto world = make_query_world();
    constexpr uint8_t mud = 3;
    std::vector<float> costs = {1.0f, 1.0f, 1.0f, 20.0f};
    world->set_area_costs(costs);
    const std::vector<nav_source> ground = {make_floor(1, math::vec2(0.0f, 0.0f), math::vec2(32.0f, 16.0f))};
    build_into(*world, ground, {make_area_mark(math::vec3(14.0f, -1.0f, -1.0f), math::vec3(18.0f, 2.0f, 12.0f), mud)});

    const auto in_mud = sample_nav_position(*world, math::vec3(16.0f, 0.0f, 4.0f), 0.5f);
    require(in_mud.has_value(), "the mud is walkable");
    check_eq(in_mud->area, mud, "with its area");

    nav_path path;
    check(find_nav_path(*world, k_left, k_right, {}, path), "a path crosses the mud's ground: " + path.reason);
    check(has_corner_beyond_z(path, 11.0f), "around the expensive mud");

    nav_query_filter cheap;
    cheap.costs[mud] = 1.0f;
    check(find_nav_path(*world, k_left, k_right, cheap, path), "a filter that makes mud cheap finds a path");
    check_eq(path.corners.size(), 2, "straight through it");
    check_near(path.cost, path.length, 0.01f, "at the plain cost: a metre for a metre");

    // A little dearer than the rest: the way around costs more than the mud's 4 m across.
    nav_query_filter dear;
    dear.costs[mud] = 1.25f;
    const math::vec3 west(4.0f, 0.0f, 8.0f);
    const math::vec3 east(28.0f, 0.0f, 8.0f);
    check(find_nav_path(*world, west, east, dear, path), "a path through the strip of mud: " + path.reason);
    check_eq(path.corners.size(), 2, "straight across it");
    check_near(path.cost, path.length + 0.25f * 4.0f, 0.2f, "the line walked, at each area's cost");

    nav_query_filter dry;
    dry.excluded_areas = 1u << mud;
    check(find_nav_path(*world, k_left, k_right, dry, path), "a filter that keeps off mud goes around it");
    check(has_corner_beyond_z(path, 11.0f), "through the dry gap");
    const auto dry_reach = check_nav_reachable(*world, k_left, k_right, dry);
    check(dry_reach.is_reachable && dry_reach.searched, "reachability searches when a filter keeps areas off");

    auto blocked = make_query_world();
    build_into(*blocked, ground, {make_area_mark(math::vec3(14.0f, -1.0f, -1.0f), math::vec3(18.0f, 2.0f, 17.0f), mud)});
    const auto reach = check_nav_reachable(*blocked, k_left, k_right, dry);
    check(!reach.is_reachable && reach.searched, "mud across the whole ground keeps the far side out of reach");
    check(contains(reach.reason, "keeps off"), "and the reason names the kept-off areas: " + reach.reason);
    check(check_nav_reachable(*blocked, k_left, k_right).is_reachable, "while the plain filter walks through the mud");

    nav_query_filter no_walkable;
    no_walkable.excluded_areas = 1u << nav_area::walkable;
    check(!find_nav_path(*world, k_left, k_right, no_walkable, path), "no path when the start's ground is kept off");
    check(contains(path.reason, "keeps off"), "the reason says the start's ground is kept off: " + path.reason);

    // A road cheaper than plain ground, round three sides: its ends are 24 m apart across plain ground, and the
    // 40 m along it cost a fifth of that. The search finds the cheap way, though each metre of it costs less than 1.
    auto roads = make_query_world();
    constexpr uint8_t road = 3;
    roads->set_area_costs({1.0f, 1.0f, 1.0f, 0.1f});
    build_into(*roads,
               ground,
               {make_area_mark(math::vec3(1.0f, -1.0f, -1.0f), math::vec3(7.0f, 2.0f, 17.0f), road),
                make_area_mark(math::vec3(1.0f, -1.0f, 11.0f), math::vec3(31.0f, 2.0f, 17.0f), road),
                make_area_mark(math::vec3(25.0f, -1.0f, -1.0f), math::vec3(31.0f, 2.0f, 17.0f), road)});
    const math::vec3 road_west(4.0f, 0.0f, 2.0f);
    const math::vec3 road_east(28.0f, 0.0f, 2.0f);
    check(find_nav_path(*roads, road_west, road_east, {}, path), "a path between the road's two ends: " + path.reason);
    check(has_corner_beyond_z(path, 10.0f), "along the road");
    check(path.cost < 10.0f, "for less than half the plain way across: " + std::to_string(path.cost));
}

void test_cost_overlays()
{
    auto world = make_query_world();
    const std::vector<nav_source> ground = {make_floor(1, math::vec2(0.0f, 0.0f), math::vec2(32.0f, 16.0f))};
    // A strip of its own area, so that its polygons are its own; its cost is the plain one.
    build_into(*world, ground, {make_area_mark(math::vec3(14.0f, -1.0f, -1.0f), math::vec3(18.0f, 2.0f, 12.0f), 3)});
    nav_path path;
    check(find_nav_path(*world, k_left, k_right, {}, path), "a path crosses the strip");
    check_eq(path.corners.size(), 2, "straight");
    const auto strip = sample_nav_position(*world, math::vec3(16.0f, 0.0f, 4.0f), 0.5f);
    require(strip.has_value(), "the strip is on the mesh");

    world->set_cost_overlay(7,
                            make_area_mark(math::vec3(13.5f, -1.0f, -1.0f), math::vec3(18.5f, 2.0f, 12.5f), nav_area::not_walkable),
                            1);
    check_eq(world->get_cost_overlay_count(), 1, "the overlay is held");
    check_eq(get_nav_polygon_area(*world, 0, strip->polygon), nav_area::not_walkable, "the strip's polygons read as not walkable");
    check(find_nav_path(*world, k_left, k_right, {}, path), "a path still reaches the target");
    check(has_corner_beyond_z(path, 11.0f), "around the overlaid strip");
    check(!sample_nav_position(*world, math::vec3(16.0f, 0.0f, 4.0f), 0.3f).has_value(), "nothing samples onto it");
    world->remove_cost_overlay(7);

    // A shape smaller than a polygon, away from its middle, gives the polygon its area: the polygon holds all of it.
    const auto under = sample_nav_position(*world, math::vec3(16.0f, 0.0f, 10.0f), 0.5f);
    require(under.has_value(), "the strip's far end is on the mesh");
    nav_area_mark post;
    post.shape = nav_area_mark::shape_kind::cylinder;
    post.base = math::vec3(16.0f, -1.0f, 10.0f);
    post.radius = 0.5f;
    post.height = 3.0f;
    post.area = nav_area::not_walkable;
    world->set_cost_overlay(9, post, 1);
    check_eq(get_nav_polygon_area(*world, 0, under->polygon), nav_area::not_walkable, "the polygon it touches reads as its area");
    world->remove_cost_overlay(9);
    world->set_cost_overlay(7,
                            make_area_mark(math::vec3(13.5f, -1.0f, -1.0f), math::vec3(18.5f, 2.0f, 12.5f), nav_area::not_walkable),
                            1);

    world->set_cost_overlay(8,
                            make_area_mark(math::vec3(13.5f, -1.0f, -1.0f), math::vec3(18.5f, 2.0f, 12.5f), nav_area::not_walkable),
                            2);
    world->remove_cost_overlay(7);
    check(find_nav_path(*world, k_left, k_right, {}, path), "with the overlay gone a path crosses");
    check_eq(path.corners.size(), 2, "straight again, as an overlay for another agent type leaves this one alone");
    world->clear_cost_overlays();
    check_eq(world->get_cost_overlay_count(), 0, "clearing drops every overlay");
}

void test_raycast_edges_and_samples()
{
    auto world = make_query_world();
    build_into(*world, make_wall_scene());

    const auto blocked = raycast_nav(*world, k_left, k_right);
    require(blocked.has_value(), "a ray into the wall stops");
    check(blocked->position.x > 14.5f && blocked->position.x < 15.5f, "at the wall less the agent's radius");
    check(blocked->normal.x < -0.5f, "facing back along the ray");
    check_near(blocked->distance, blocked->position.x - k_left.x, 0.05f, "and says how far it went");

    check(!raycast_nav(*world, math::vec3(2.0f, 0.0f, 4.0f), math::vec3(12.0f, 0.0f, 4.0f)).has_value(),
          "a ray over open ground passes");
    const math::vec3 off(8.0f, 0.0f, 30.0f);
    const auto off_start = raycast_nav(*world, off, k_left);
    check(off_start.has_value() && math::distance(off_start->position, off) < 0.01f,
          "a start off the mesh is blocked where it begins");

    const auto edge = find_nav_nearest_edge(*world, math::vec3(14.0f, 0.0f, 4.0f), 5.0f);
    require(edge.has_value(), "an edge is near");
    check(edge->distance > 0.5f && edge->distance < 1.6f, "the wall's edge, a metre and a little away");
    check(edge->normal.x < -0.5f, "facing away from the wall");
    check(!find_nav_nearest_edge(*world, math::vec3(8.0f, 0.0f, 8.0f), 0.5f).has_value(),
          "no edge lies within a short reach of open ground");

    const auto sample = sample_nav_position(*world, math::vec3(8.0f, 0.5f, 4.0f), 1.0f);
    require(sample.has_value(), "a point above the ground samples");
    check_near(sample->position.y, 0.0f, 0.3f, "onto the ground");
    check_near(sample->distance, 0.5f, 0.3f, "half a metre away");
    check(sample->polygon != 0 && sample->island == 1, "with its polygon and island");
    check(!sample_nav_position(*world, math::vec3(8.0f, 0.0f, 40.0f), 2.0f).has_value(), "a point far off samples nothing");
}

void test_random_points()
{
    auto world = make_query_world();
    build_into(*world,
               {make_floor(1, math::vec2(0.0f, 0.0f), math::vec2(14.0f, 16.0f)),
                make_floor(2, math::vec2(20.0f, 0.0f), math::vec2(28.0f, 16.0f))});
    const math::vec3 center(12.0f, 0.0f, 8.0f);
    for(uint64_t seed = 1; seed <= 32; ++seed)
    {
        const auto point = find_nav_random_point(*world, center, 3.0f, {}, seed);
        require(point.has_value(), "a random point is found");
        const float across = math::length(math::vec2(point->position.x - center.x, point->position.z - center.z));
        check(across <= 3.01f, "inside the circle");
        check_eq(point->island, 1, "on the centre's island");
    }
    const auto first = find_nav_random_point(*world, center, 3.0f, {}, 42);
    const auto again = find_nav_random_point(*world, center, 3.0f, {}, 42);
    check(first && again && math::distance(first->position, again->position) < 1e-5f, "a seed picks the same point again");
    const auto wide = find_nav_random_point(*world, center, 30.0f, {}, 7);
    check(wide.has_value() && wide->island == 1, "a circle over both islands keeps to the centre's");
}

void test_off_thread_queries_fail()
{
    auto world = make_query_world();
    build_into(*world, make_wall_scene());
    bool can_query = true;
    bool sampled = true;
    std::string reason;
    bool scoped = false;
    std::thread other(
        [&]()
        {
            can_query = can_query_nav(*world);
            sampled = sample_nav_position(*world, k_left, 1.0f).has_value();
            nav_path path;
            find_nav_path(*world, k_left, k_right, {}, path);
            reason = path.reason;
            const nav_read_scope scope;
            scoped = find_nav_path(*world, k_left, k_right, {}, path);
        });
    other.join();
    check(!can_query, "another thread may not query outside a read scope");
    check(!sampled, "its sample finds nothing");
    check_eq(reason, std::string(get_nav_off_thread_reason()), "its path says why");
    check(scoped, "inside a read scope it finds the path");
    check_eq(size_t(nav_read_scope::get_open_count()), 0, "no read scope stays open");
}

void test_frame_loop_queries_and_requests()
{
    auto world = make_query_world();
    const auto sources = make_wall_scene();
    build_into(*world, sources);
    const auto config = make_nav_build_config(nav_agent_type{}, nav_detail::standard, NAV_DEFAULT_TILE_SIZE);

    std::atomic<bool> requesting{true};
    std::vector<std::shared_ptr<nav_path_request>> requests;
    std::thread requester(
        [&]()
        {
            for(int i = 0; i < 16; ++i)
            {
                requests.push_back(world->request_path(k_left, k_right, {}));
            }
            requesting = false;
        });

    constexpr size_t queries_per_frame = 64;
    std::atomic<size_t> whole{0};
    size_t asked = 0;
    size_t swapped = 0;
    nav_sync_budget budget;
    budget.build_time = std::chrono::microseconds(2000);
    int32_t next_x = 0;
    const auto started = std::chrono::steady_clock::now();
    while(swapped < 4 || requesting || world->get_pending_request_count() > 0)
    {
        require(std::chrono::steady_clock::now() - started < std::chrono::minutes(1), "the frames finish");
        // A tile is rebuilt whenever the last one went in, so the commit point swaps tiles in between the frames'
        // queries.
        if(world->get_scheduler().is_idle())
        {
            nav_build_request request;
            request.owner = 1;
            request.input.config = config;
            request.input.coord = {next_x, 0};
            request.input.min_y = -10.0f;
            request.input.max_y = 20.0f;
            request.input.sources = sources;
            world->get_scheduler().request(std::move(request));
            next_x = 1 - next_x;
        }
        std::vector<size_t> jobs(queries_per_frame);
        poolstl::for_each_par_if(true,
                                 jobs.begin(),
                                 jobs.end(),
                                 [&](size_t&)
                                 {
                                     const nav_read_scope scope;
                                     nav_path path;
                                     if(find_nav_path(*world, k_left, k_right, {}, path))
                                     {
                                         whole.fetch_add(1, std::memory_order_relaxed);
                                     }
                                 });
        asked += queries_per_frame;
        swapped += world->sync(budget);
        note_progress();
    }
    requester.join();
    check_eq(whole.load(), asked, "every query of the frame's loops finds the whole path");
    check(swapped > 0, "tiles were swapped in between the frames' queries");
    world->sync(budget);
    size_t answered = 0;
    for(const auto& request : requests)
    {
        answered += request->is_done() && request->get_path().status == nav_path_status::complete ? 1 : 0;
    }
    check_eq(answered, requests.size(), "the commit point answers every request of the other thread");

    auto cancelled = world->request_path(k_left, k_right, {});
    cancelled->cancel();
    world->sync(budget);
    check(!cancelled->is_done(), "a cancelled request is not answered");
    check_eq(world->get_pending_request_count(), 0, "and leaves the queue");
}

void test_play_areas_become_overlays()
{
    scene scn("navigation query");
    auto& registry = *scn.registry;
    auto swamp = scene::create_entity(registry, "swamp");
    (void)swamp.get_or_emplace<active_component>();
    swamp.get<transform_component>().set_position_global(math::vec3(8.0f, 0.0f, 8.0f));
    auto& area = swamp.emplace<nav_area_component>();
    area.mode = nav_area_mode::mark_volume;
    area.area.index = 3;
    area.size = math::vec3(2.0f, 2.0f, 2.0f);

    auto world = make_query_world();
    nav_system system;
    system.sync_area_overlays(registry, *world, true);
    check_eq(world->get_cost_overlay_count(), 0, "areas as play found them are in the baked tiles");
    swamp.get<transform_component>().set_position_global(math::vec3(12.0f, 0.0f, 8.0f));
    system.sync_area_overlays(registry, *world, true);
    check_eq(world->get_cost_overlay_count(), 1, "an area moved in play becomes an overlay");
    swamp.get<transform_component>().set_position_global(math::vec3(8.0f, 0.0f, 8.0f));
    system.sync_area_overlays(registry, *world, true);
    check_eq(world->get_cost_overlay_count(), 0, "moved back, the baked tiles mark it again");

    auto pool = scene::create_entity(registry, "pool");
    (void)pool.get_or_emplace<active_component>();
    auto& late = pool.emplace<nav_area_component>();
    late.mode = nav_area_mode::mark_volume;
    late.area.index = nav_area::not_walkable;
    system.sync_area_overlays(registry, *world, true);
    check_eq(world->get_cost_overlay_count(), 1, "an area made in play becomes an overlay");
    pool.destroy();
    system.sync_area_overlays(registry, *world, true);
    check_eq(world->get_cost_overlay_count(), 0, "and goes when it does");

    swamp.get<transform_component>().set_position_global(math::vec3(14.0f, 0.0f, 8.0f));
    system.sync_area_overlays(registry, *world, true);
    check_eq(world->get_cost_overlay_count(), 1, "moved again, it is an overlay");
    system.sync_area_overlays(registry, *world, false);
    check_eq(world->get_cost_overlay_count(), 0, "play end drops every overlay");
}

void test_moved_areas_mark_the_ground()
{
    auto world = make_query_world();
    const std::vector<nav_source> ground = {make_floor(1, math::vec2(0.0f, 0.0f), math::vec2(32.0f, 16.0f))};
    // A gateway of its own area, as a strip across the floor, so that its polygons are its own.
    build_into(*world, ground, {make_area_mark(math::vec3(14.0f, -1.0f, -1.0f), math::vec3(18.0f, 2.0f, 17.0f), 3)});
    const auto strip = sample_nav_position(*world, math::vec3(16.0f, 0.0f, 8.0f), 0.5f);
    require(strip.has_value(), "the strip is on the mesh");

    // A gate under a turned parent, parked below the ground when play starts.
    scene scn("navigation query");
    auto& registry = *scn.registry;
    auto station = scene::create_entity(registry, "station");
    (void)station.get_or_emplace<active_component>();
    station.get<transform_component>().set_position_global(math::vec3(16.0f, 0.0f, 8.0f));
    station.get<transform_component>().set_rotation_euler_global(math::vec3(0.0f, 90.0f, 0.0f));
    auto gate = scene::create_entity(registry, "gate", station);
    (void)gate.get_or_emplace<active_component>();
    gate.get<transform_component>().set_position_local(math::vec3(0.0f, -20.0f, 0.0f));
    auto& area = gate.emplace<nav_area_component>();
    area.mode = nav_area_mode::mark_volume;
    area.area.index = nav_area::not_walkable;
    area.size = math::vec3(18.0f, 2.0f, 4.0f);
    area.agent_types.bits = 3;

    nav_system system;
    system.sync_area_overlays(registry, *world, true);
    check_eq(get_nav_polygon_area(*world, 0, strip->polygon), uint8_t(3), "the gate below the ground marks nothing");
    gate.get<transform_component>().set_position_local(math::vec3(0.0f, 0.0f, 0.0f));
    system.sync_area_overlays(registry, *world, true);
    check_eq(world->get_cost_overlay_count(), 1, "the raised gate is an overlay");
    check_eq(get_nav_polygon_area(*world, 0, strip->polygon), nav_area::not_walkable, "the raised gate closes the strip");
    nav_path path;
    check(!find_nav_path(*world, k_left, k_right, {}, path) || path.status != nav_path_status::complete,
          "no path crosses the closed strip");
}

void run_navigation_query_suite(rtti::context& ctx)
{
    (void)ctx;
    install_nav_library_hooks();
    RUN_CASE(test_paths_go_around_walls());
    RUN_CASE(test_moved_areas_mark_the_ground());
    RUN_CASE(test_paths_climb_stairs());
    RUN_CASE(test_partial_paths_say_why());
    RUN_CASE(test_islands_answer_without_search());
    RUN_CASE(test_area_costs_and_exclusions());
    RUN_CASE(test_cost_overlays());
    RUN_CASE(test_raycast_edges_and_samples());
    RUN_CASE(test_random_points());
    RUN_CASE(test_off_thread_queries_fail());
    RUN_CASE(test_frame_loop_queries_and_requests());
    RUN_CASE(test_play_areas_become_overlays());
}

} // namespace

REGISTER_TEST_SUITE("navigation query", run_navigation_query_suite)
