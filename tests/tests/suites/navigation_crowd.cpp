/*
 * Validation suite for the navigation crowd: Nav Agents and script groups walking the mesh together.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "navigation crowd"
 *
 * What it pins:
 *   - one agent walks around a wall to its destination, stops within its stop distance and stands on the mesh; a
 *     destination off the mesh ends at the nearest point with a partial path that says why;
 *   - two agents swap places through a doorway one agent wide, both arriving, never overlapping;
 *   - an agent steps aside from a crate sliding head-on toward it, never touching it, and still arrives; one a crate
 *     lands on leaves it;
 *   - 500 followers of one target share one search, settle in a pack round it, the pack's edge walking around to its
 *     far side, without overlapping and on the mesh;
 *   - the crowd ends in the same positions, bit for bit, on one thread and on many;
 *   - an agent replans when the tiles under its path change, and walks through the gap a new wall leaves;
 *   - an agent keeps off a costly area its search went round, and goes round one, or a Not Walkable one, that an
 *     overlay lays across its way while it walks;
 *   - Stop, Warp, Push and a followed target that goes do what they say; an agent its mover keeps in place is stuck;
 *   - agents far from every view step every fourth frame and still arrive;
 *   - Nav Agents move their entities: Agent mode places and turns them, a teleport warps the agent, Character
 *     Controller mode hands the controller its velocity and follows where it went, Script mode moves nothing;
 *   - an inactive entity's agent leaves the crowd, and play's end drops every agent and group, the agents joining
 *     again at the next step.
 *
 * The benchmark "navigation bench" (with --bench or --bench-only) reports the plan's performance numbers.
 */

#include "../tests.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/scene.h>
#include <engine/navigation/ecs/components/nav_agent_component.h>
#include <engine/navigation/ecs/components/nav_mesh_volume_component.h>
#include <engine/navigation/ecs/systems/nav_agent_system.h>
#include <engine/navigation/ecs/systems/nav_system.h>
#include <engine/navigation/nav_avoidance.h>
#include <engine/navigation/nav_crowd.h>
#include <engine/navigation/nav_query.h>
#include <engine/navigation/nav_data.h>
#include <engine/navigation/nav_tile_builder.h>
#include <engine/navigation/nav_volume_build.h>
#include <engine/navigation/nav_world.h>
#include <engine/physics/ecs/components/character_controller_component.h>
#include <logging/logging.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace unravel;
using namespace unravel::test;

namespace
{

constexpr float crowd_dt = 1.0f / 60.0f;

/// An agent's state in a sentence, for a check that fails.
auto describe_agent(const nav_agent_state& state) -> std::string
{
    return fmt::format("status {}, path {}, at ({:.2f}, {:.2f}, {:.2f}), speed {:.2f}, {:.2f} m left, reason \"{}\"",
                       int(state.status),
                       int(state.path_status),
                       state.position.x,
                       state.position.y,
                       state.position.z,
                       math::length(state.velocity),
                       state.remaining_distance,
                       state.reason);
}

auto make_crowd_uuid(uint8_t index) -> hpp::uuid
{
    std::array<uint8_t, 16> bytes{};
    bytes[15] = index;
    return hpp::uuid(bytes);
}

/// A box source from @p min to @p max.
auto make_crowd_block(uint8_t id, const math::vec3& min, const math::vec3& max) -> nav_source
{
    nav_source source;
    source.entity = make_crowd_uuid(id);
    source.kind = nav_source_kind::box;
    source.world = math::translate(math::mat4(1.0f), (min + max) * 0.5f);
    source.size = max - min;
    source.bounds = math::bbox(min, max);
    return source;
}

/// Flat ground with its top at y = 0 from @p min_xz to @p max_xz.
auto make_crowd_floor(uint8_t id, const math::vec2& min_xz, const math::vec2& max_xz) -> nav_source
{
    return make_crowd_block(id, math::vec3(min_xz.x, -1.0f, min_xz.y), math::vec3(max_xz.x, 0.0f, max_xz.y));
}

/// Builds the tiles x 0..tiles_x-1, z 0..tiles_z-1 over @p sources and @p marks into @p world for owner 1, on this
/// thread.
void build_crowd_tiles(nav_world& world,
                       const std::vector<nav_source>& sources,
                       int32_t tiles_x,
                       int32_t tiles_z,
                       const nav_agent_type& type = {},
                       const std::vector<nav_area_mark>& marks = {})
{
    const auto config = make_nav_build_config(type, nav_detail::standard, NAV_DEFAULT_TILE_SIZE);
    for(int32_t z = 0; z < tiles_z; ++z)
    {
        for(int32_t x = 0; x < tiles_x; ++x)
        {
            nav_tile_input input;
            input.config = config;
            input.coord = {x, z};
            input.min_y = -10.0f;
            input.max_y = 20.0f;
            input.sources = sources;
            input.marks = marks;
            auto output = build_nav_tile(std::move(input));
            require(output.error.empty(), "a test tile builds: " + output.error);
            const auto commit = world.set_tile(0, {x, z}, 1, std::move(output.data), 0, nullptr);
            require(commit == nav_tile_commit::added, "a test tile goes in");
        }
    }
}

auto make_crowd_world() -> std::unique_ptr<nav_world>
{
    auto world = std::make_unique<nav_world>();
    world->configure({nav_agent_type{}}, NAV_DEFAULT_TILE_SIZE);
    return world;
}

/// Ground over two tiles, 32 x 16 m.
auto make_open_ground() -> std::vector<nav_source>
{
    return {make_crowd_floor(1, math::vec2(0.0f, 0.0f), math::vec2(32.0f, 16.0f))};
}

/// The open ground with a wall across x = 16 from z 0 to 12, leaving a gap at z 12 to 16.
auto make_wall_ground() -> std::vector<nav_source>
{
    return {make_crowd_floor(1, math::vec2(0.0f, 0.0f), math::vec2(32.0f, 16.0f)),
            make_crowd_block(2, math::vec3(15.5f, 0.0f, 0.0f), math::vec3(16.5f, 3.0f, 12.0f))};
}

/// Steps @p crowd up to @p seconds, until @p done holds; returns the seconds stepped.
template<typename Done>
auto step_crowd_until(nav_crowd& crowd, const nav_world& world, float seconds, Done&& done,
                      const nav_crowd_settings& settings = {}) -> float
{
    float elapsed = 0.0f;
    while(elapsed < seconds && !done())
    {
        crowd.step(world, crowd_dt, settings);
        elapsed += crowd_dt;
    }
    return elapsed;
}

auto is_on_crowd_mesh(const nav_world& world, const math::vec3& point) -> bool
{
    const auto hit = sample_nav_position(world, point, 0.5f);
    return hit.has_value() && math::distance(math::vec2(hit->position.x, hit->position.z), math::vec2(point.x, point.z)) < 0.05f;
}

auto get_flat_distance(const math::vec3& a, const math::vec3& b) -> float
{
    return math::distance(math::vec2(a.x, a.z), math::vec2(b.x, b.z));
}

void test_one_agent_arrives()
{
    auto world = make_crowd_world();
    build_crowd_tiles(*world, make_wall_ground(), 2, 1);
    nav_crowd crowd;
    nav_agent_params params;
    params.stop_distance = 0.2f;
    const auto id = crowd.add(math::vec3(8.0f, 0.0f, 4.0f), params);
    const math::vec3 goal(24.0f, 0.0f, 4.0f);
    crowd.set_destination(id, goal);
    check(crowd.get_state(id)->status == nav_agent_status::waiting, "a new destination waits for its search");

    bool went_through_gap = false;
    step_crowd_until(crowd,
                     *world,
                     30.0f,
                     [&]
                     {
                         const auto* state = crowd.get_state(id);
                         went_through_gap |= state->position.z > 11.5f && std::abs(state->position.x - 16.0f) < 1.0f;
                         return state->status == nav_agent_status::arrived;
                     });
    const auto* state = crowd.get_state(id);
    check(state->status == nav_agent_status::arrived, "the agent arrives");
    check(went_through_gap, "it walks around the wall through its gap");
    check(get_flat_distance(state->position, goal) <= params.stop_distance + 0.1f, "it stops within its stop distance");
    check(is_on_crowd_mesh(*world, state->position), "it stands on the mesh");
    check(state->reason.empty(), "an arrival has no reason");

    // A destination 3 m past the ground's edge ends at the nearest point of the mesh.
    crowd.set_destination(id, math::vec3(24.0f, 0.0f, 19.0f));
    step_crowd_until(crowd,
                     *world,
                     20.0f,
                     [&]
                     {
                         return crowd.get_state(id)->status == nav_agent_status::arrived;
                     });
    state = crowd.get_state(id);
    check(state->status == nav_agent_status::arrived, "an agent sent off the mesh arrives at its edge: " + describe_agent(*state));
    check(state->path_status == nav_path_status::partial, "with a partial path");
    check(!state->reason.empty(), "that says why");
    check(state->position.z > 14.5f, "at the edge nearest the destination");
}

/// An agent beside a free-standing wall walks round its end to a point behind it at its own speed: the wall's corner
/// does not slow it while it passes.
/// A square crate 2 m across at @p middle, moving at @p velocity: an obstacle the crowd steers round.
auto make_crowd_crate(const math::vec2& middle, const math::vec2& velocity) -> nav_crowd_obstacle
{
    nav_crowd_obstacle crate;
    crate.outline = {middle + math::vec2(-1.0f, -1.0f),
                     middle + math::vec2(1.0f, -1.0f),
                     middle + math::vec2(1.0f, 1.0f),
                     middle + math::vec2(-1.0f, 1.0f)};
    crate.middle = middle;
    crate.radius = std::sqrt(2.0f);
    crate.min_y = 0.0f;
    crate.max_y = 1.5f;
    crate.velocity = velocity;
    return crate;
}

void test_steps_aside_from_a_moving_crate()
{
    auto world = make_crowd_world();
    build_crowd_tiles(*world, make_open_ground(), 2, 1);
    nav_crowd crowd;
    nav_agent_params params;
    params.stop_distance = 0.2f;
    const auto id = crowd.add(math::vec3(3.0f, 0.0f, 8.0f), params);
    const math::vec3 goal(29.0f, 0.0f, 8.0f);
    crowd.set_destination(id, goal);

    // The crate slides along the agent's line toward it at 1.5 m/s.
    const math::vec2 crate_velocity(-1.5f, 0.0f);
    math::vec2 crate_middle(26.0f, 8.0f);
    float closest = std::numeric_limits<float>::max();
    nav_crowd_settings settings;
    std::vector<nav_crowd_obstacle> crates;
    const float elapsed = step_crowd_until(
        crowd,
        *world,
        30.0f,
        [&]
        {
            const auto* state = crowd.get_state(id);
            const math::vec2 offset = math::abs(math::vec2(state->position.x, state->position.z) - crate_middle);
            const float gap = math::length(math::max(offset - math::vec2(1.0f), math::vec2(0.0f)));
            closest = std::min(closest, gap);
            crate_middle += crate_velocity * crowd_dt;
            crates.assign(1, make_crowd_crate(crate_middle, crate_velocity));
            settings.obstacles = crates;
            return state->status == nav_agent_status::arrived;
        },
        settings);
    const auto* state = crowd.get_state(id);
    check(state->status == nav_agent_status::arrived, "the agent arrives past the crate: " + describe_agent(*state));
    check(closest >= params.radius * 0.75f,
          fmt::format("it never touches the crate: the nearest it came was {:.2f} m from its side", closest));
    check(elapsed < 15.0f, fmt::format("stepping aside costs it little: {:.1f} s for 26 m", elapsed));

    // A crate that lands on a walking agent: the agent leaves it through its nearest side.
    const auto caught = crowd.add(math::vec3(4.0f, 0.0f, 7.6f), params);
    crowd.set_destination(caught, math::vec3(28.0f, 0.0f, 7.6f));
    step_crowd_until(crowd,
                     *world,
                     1.0f,
                     []
                     {
                         return false;
                     });
    const auto* walking = crowd.get_state(caught);
    const math::vec2 landed(walking->position.x + 0.3f, 8.0f);
    nav_crowd_settings on_top;
    crates.assign(1, make_crowd_crate(landed, math::vec2(0.0f)));
    on_top.obstacles = crates;
    step_crowd_until(crowd,
                     *world,
                     1.0f,
                     []
                     {
                         return false;
                     },
                     on_top);
    walking = crowd.get_state(caught);
    const math::vec2 offset = math::abs(math::vec2(walking->position.x, walking->position.z) - landed);
    check(offset.x >= 1.0f || offset.y >= 1.0f,
          fmt::format("a second later it stands outside the crate: {:.2f} m and {:.2f} m from its middle", offset.x, offset.y));
}

void test_walks_round_a_wall_end_at_speed()
{
    auto world = make_crowd_world();
    build_crowd_tiles(*world,
                      {make_crowd_floor(1, math::vec2(0.0f, 0.0f), math::vec2(32.0f, 16.0f)),
                       make_crowd_block(2, math::vec3(15.5f, 0.0f, 4.0f), math::vec3(16.5f, 3.0f, 10.0f))},
                      2,
                      1);
    struct walk
    {
        math::vec3 from;
        math::vec3 to;
    };
    const walk walks[] = {
        {math::vec3(14.6f, 0.0f, 7.0f), math::vec3(17.4f, 0.0f, 7.0f)},
        {math::vec3(17.4f, 0.0f, 8.5f), math::vec3(14.6f, 0.0f, 9.0f)},
        {math::vec3(13.0f, 0.0f, 9.5f), math::vec3(17.2f, 0.0f, 9.0f)},
        {math::vec3(14.8f, 0.0f, 5.0f), math::vec3(17.0f, 0.0f, 4.5f)},
    };
    for(const auto& item : walks)
    {
        nav_crowd crowd;
        nav_agent_params params;
        params.stop_distance = 0.2f;
        const auto id = crowd.add(item.from, params);
        crowd.set_destination(id, item.to);
        nav_path path;
        find_nav_path(*world, item.from, item.to, nav_query_filter{}, path);
        require(path.status == nav_path_status::complete, "a path leads round the wall");
        float slowest = params.speed;
        const float seconds = step_crowd_until(crowd,
                                               *world,
                                               20.0f,
                                               [&]
                                               {
                                                   const auto* state = crowd.get_state(id);
                                                   const float moved = get_flat_distance(state->position, item.from);
                                                   // Past the start and short of the end, where it speeds up and brakes.
                                                   if(moved > 1.0f && state->remaining_distance > 1.0f)
                                                   {
                                                       const math::vec3 velocity = state->velocity;
                                                       slowest = std::min(slowest,
                                                                          math::length(math::vec2(velocity.x, velocity.z)));
                                                   }
                                                   return state->status == nav_agent_status::arrived;
                                               });
        const float expected = path.length / params.speed + params.speed / params.acceleration * 2.0f;
        const std::string walked = fmt::format("from ({:.1f}, {:.1f}): {:.2f} s for {:.2f} m, slowest {:.2f} m/s",
                                               item.from.x,
                                               item.from.z,
                                               seconds,
                                               path.length,
                                               slowest);
        check(crowd.get_state(id)->status == nav_agent_status::arrived, "the agent arrives " + walked);
        check(seconds <= expected * 1.25f + 0.25f, "it walks round the wall's end at its speed " + walked);
        check(slowest >= params.speed * 0.5f, "the corner does not slow it to a crawl " + walked);
    }
}

/// Agents walk out of a 2 m gap between two high blocks, from anywhere in it, round either block's corner; with the
/// drops Generate Links makes down into the gap too, and far from every view, where agents step every fourth frame.
void test_walks_out_of_a_narrow_gap(bool generate_links, bool is_far)
{
    nav_crowd_settings settings;
    if(is_far)
    {
        settings.detail_distance = 6.0f;
        settings.views.push_back(math::vec3(30.0f, 0.0f, 15.0f));
    }
    nav_agent_type type;
    type.generate_links = generate_links;
    auto world = make_crowd_world();
    build_crowd_tiles(*world,
                      {make_crowd_floor(1, math::vec2(0.0f, 0.0f), math::vec2(32.0f, 16.0f)),
                       make_crowd_block(2, math::vec3(6.0f, 0.0f, 6.0f), math::vec3(16.0f, 1.6f, 14.0f)),
                       make_crowd_block(3, math::vec3(18.0f, 0.0f, 6.0f), math::vec3(26.0f, 1.6f, 14.0f))},
                      2,
                      1,
                      type);
    const math::vec3 starts[] = {math::vec3(17.45f, 0.0f, 6.81f), math::vec3(16.55f, 0.0f, 6.81f),
                                 math::vec3(17.0f, 0.0f, 10.0f), math::vec3(17.5f, 0.0f, 12.0f),
                                 math::vec3(22.5f, 1.6f, 10.0f), math::vec3(12.0f, 1.6f, 10.0f)};
    const math::vec3 ends[] = {math::vec3(9.0f, 0.0f, 1.0f), math::vec3(24.0f, 0.0f, 1.0f)};
    for(const auto& from : starts)
    {
        for(const auto& to : ends)
        {
            nav_crowd crowd;
            nav_agent_params params;
            params.radius = 0.35f;
            params.stop_distance = 0.2f;
            const auto id = crowd.add(from, params);
            crowd.set_destination(id, to);
            const float seconds = step_crowd_until(crowd,
                                                   *world,
                                                   15.0f,
                                                   [&] { return crowd.get_state(id)->status == nav_agent_status::arrived; },
                                                   settings);
            const auto* state = crowd.get_state(id);
            check(state->status == nav_agent_status::arrived,
                  fmt::format("{}{}from ({:.2f}, {:.2f}) to ({:.0f}, {:.0f}) it walks out of the gap and arrives: {}, "
                              "{:.1f} s",
                              generate_links ? "with links, " : "",
                              is_far ? "far, " : "",
                              from.x,
                              from.z,
                              to.x,
                              to.z,
                              describe_agent(*state),
                              seconds));
        }
    }
}

/// A station of two terraces 1.6 m high with a 2 m gap, turned on the grid, with a ladder, a jump across the gap, a
/// teleporter and the drops Generate Links makes: two agents walk between the ground and the tops for a minute and
/// never stand still on the way.
void test_walks_a_turned_terrace_station(bool is_far)
{
    const math::vec3 origin(24.0f, 0.0f, 24.0f);
    const float yaw = math::radians(308.57143f);
    const math::mat4 turn = math::rotate(math::mat4(1.0f), yaw, math::vec3(0.0f, 1.0f, 0.0f));
    const auto place = [&](const math::vec3& local) { return origin + math::vec3(turn * math::vec4(local, 0.0f)); };
    const auto block = [&](uint8_t id, const math::vec3& center, const math::vec3& size)
    {
        nav_source source;
        source.entity = make_crowd_uuid(id);
        source.kind = nav_source_kind::box;
        source.world = math::translate(math::mat4(1.0f), place(center)) * turn;
        source.size = size;
        math::bbox bounds;
        for(int corner = 0; corner < 8; ++corner)
        {
            const math::vec3 offset((corner & 1) ? 0.5f : -0.5f, (corner & 2) ? 0.5f : -0.5f, (corner & 4) ? 0.5f : -0.5f);
            bounds.add_point(place(center + offset * size));
        }
        source.bounds = bounds;
        return source;
    };
    const auto link = [&](uint32_t id, const math::vec3& start, const math::vec3& end, nav_link_traversal traversal,
                          bool two_way)
    {
        nav_link_source source;
        source.start = place(start);
        source.end = place(end);
        source.traversal = traversal;
        source.two_way = two_way;
        source.id = id;
        return source;
    };
    nav_agent_type type;
    type.generate_links = true;
    const std::vector<nav_source> sources = {make_crowd_floor(1, math::vec2(0.0f, 0.0f), math::vec2(48.0f, 48.0f)),
                                             block(2, math::vec3(-5.0f, 0.8f, 5.0f), math::vec3(10.0f, 1.6f, 8.0f)),
                                             block(3, math::vec3(6.0f, 0.8f, 5.0f), math::vec3(8.0f, 1.6f, 8.0f))};
    const std::vector<nav_link_source> links = {
        link(1, math::vec3(-6.0f, 0.0f, 0.3f), math::vec3(-6.0f, 1.6f, 1.7f), nav_link_traversal::climb, true),
        link(2, math::vec3(-0.7f, 1.6f, 6.5f), math::vec3(2.7f, 1.6f, 6.5f), nav_link_traversal::jump, true),
        link(3, math::vec3(9.0f, 0.0f, -2.0f), math::vec3(8.5f, 1.6f, 8.0f), nav_link_traversal::teleport, false)};
    auto world = make_crowd_world();
    const auto config = make_nav_build_config(type, nav_detail::standard, NAV_DEFAULT_TILE_SIZE);
    for(int32_t z = 0; z < 3; ++z)
    {
        for(int32_t x = 0; x < 3; ++x)
        {
            nav_tile_input input;
            input.config = config;
            input.coord = {x, z};
            input.min_y = -10.0f;
            input.max_y = 20.0f;
            input.sources = sources;
            input.links = links;
            auto output = build_nav_tile(std::move(input));
            require(output.error.empty(), "a test tile builds: " + output.error);
            require(world->set_tile(0, {x, z}, 1, std::move(output.data), 0, nullptr) == nav_tile_commit::added,
                    "a test tile goes in");
        }
    }
    nav_crowd_settings settings;
    if(is_far)
    {
        settings.detail_distance = 6.0f;
        settings.views.push_back(math::vec3(2.0f, 0.0f, 2.0f));
    }
    struct porter
    {
        math::vec3 a;
        math::vec3 b;
        nav_agent_id id{};
        bool to_b = true;
        int trips = 0;
        float still = 0.0f;
        float longest_still = 0.0f;
        std::string where;
    };
    porter porters[] = {{place(math::vec3(6.5f, 1.6f, 5.0f)), place(math::vec3(-7.0f, 0.0f, -7.0f))},
                        {place(math::vec3(-4.0f, 1.6f, 5.0f)), place(math::vec3(6.0f, 0.0f, -7.0f))}};
    nav_crowd crowd;
    for(auto& item : porters)
    {
        nav_agent_params params;
        params.radius = 0.35f;
        params.speed = 3.0f;
        params.stop_distance = 0.2f;
        item.id = crowd.add(item.a, params);
        crowd.set_destination(item.id, item.b);
    }
    for(float elapsed = 0.0f; elapsed < 60.0f; elapsed += crowd_dt)
    {
        std::vector<math::vec3> before;
        for(const auto& item : porters)
        {
            before.push_back(crowd.get_state(item.id)->position);
        }
        crowd.step(*world, crowd_dt, settings);
        for(size_t i = 0; i < std::size(porters); ++i)
        {
            auto& item = porters[i];
            const auto* state = crowd.get_state(item.id);
            if(state->status == nav_agent_status::arrived)
            {
                ++item.trips;
                item.to_b = !item.to_b;
                crowd.set_destination(item.id, item.to_b ? item.b : item.a);
                item.still = 0.0f;
                continue;
            }
            const bool is_still = math::distance(before[i], state->position) < 1e-4f && !is_far;
            item.still = is_still ? item.still + crowd_dt : 0.0f;
            if(item.still > item.longest_still)
            {
                item.longest_still = item.still;
                const math::vec3 local = math::vec3(math::transpose(turn) * math::vec4(state->position - origin, 0.0f));
                item.where = fmt::format("at ({:.2f}, {:.2f}, {:.2f}) in the station: {}", local.x, local.y, local.z,
                                         describe_agent(*state));
            }
        }
    }
    for(size_t i = 0; i < std::size(porters); ++i)
    {
        const auto& item = porters[i];
        const std::string what = fmt::format("{}porter {}: {} trips, stood still {:.1f} s {}", is_far ? "far, " : "", i,
                                             item.trips, item.longest_still, item.where);
        check(item.trips >= 4, "it keeps making trips " + what);
        check(item.longest_still < 1.0f, "it never stands still on the way " + what);
    }
}

/// An agent the corridor holds on a wall's line, at the mouth of a gap, walks on into the gap: the walls it stands on
/// hold nothing back, and those in front of it leave it the way it wants. The walls are a mesh's, as an agent took
/// them at a stop.
void test_walks_off_a_wall_it_stands_on()
{
    const auto v = [](float x, float z) { return math::vec2(x, z); };
    const float t = 1.0f / 15.0f;
    const math::vec2 walls[][2] = {
        {v(-32.0f, 410 * t), v(-29.6f, 382 * t)}, {v(-30.0f, 368 * t), v(-32.0f, 392 * t)},
        {v(-29.6f, 382 * t), v(-434 * t, 382 * t)}, {v(-32.0f, 392 * t), v(-546 * t, 446 * t)},
        {v(-36.0f, 460 * t), v(-32.0f, 410 * t)}, {v(-30.0f, 24.0f), v(-30.0f, 368 * t)},
        {v(-434 * t, 382 * t), v(-428 * t, 26.0f)}, {v(-428 * t, 26.0f), v(-356 * t, 32.0f)}};
    const math::vec2 position(-30.167858f, 25.908337f);
    const math::vec2 preferred(0.386688f, -2.97497f);
    check(!is_in_front_of_nav_wall(position, walls[0][0], walls[0][1]), "the agent stands on the first wall's line");
    check(is_in_front_of_nav_wall(position, walls[1][0], walls[1][1]), "and in front of the gap's other side");
    std::vector<nav_velocity_line> lines;
    for(const auto& wall : walls)
    {
        if(!is_in_front_of_nav_wall(position, wall[0], wall[1]))
        {
            continue;
        }
        if(auto line = make_nav_wall_line(position, wall[0], wall[1], 0.0f, 0.5f, preferred))
        {
            lines.push_back(*line);
        }
    }
    const math::vec2 chosen = solve_nav_velocity(lines, lines.size(), 3.0f, preferred);
    check(math::distance(chosen, preferred) < 0.05f,
          fmt::format("it walks on as it wants: ({:.2f}, {:.2f}) for ({:.2f}, {:.2f})", chosen.x, chosen.y, preferred.x,
                      preferred.y));
}

void test_two_agents_swap_through_a_doorway()
{
    auto world = make_crowd_world();
    // A wall across x = 16 with a 2 m doorway at z 7 to 9: 1.2 m of mesh once the walls keep 0.4 m off.
    build_crowd_tiles(*world,
                      {make_crowd_floor(1, math::vec2(0.0f, 0.0f), math::vec2(32.0f, 16.0f)),
                       make_crowd_block(2, math::vec3(15.5f, 0.0f, 0.0f), math::vec3(16.5f, 3.0f, 7.0f)),
                       make_crowd_block(3, math::vec3(15.5f, 0.0f, 9.0f), math::vec3(16.5f, 3.0f, 16.0f))},
                      2,
                      1);
    nav_crowd crowd;
    nav_agent_params params;
    const math::vec3 west(11.0f, 0.0f, 8.0f);
    const math::vec3 east(21.0f, 0.0f, 8.0f);
    const auto a = crowd.add(west, params);
    const auto b = crowd.add(east, params);
    crowd.set_destination(a, east);
    crowd.set_destination(b, west);
    float closest = 100.0f;
    step_crowd_until(crowd,
                     *world,
                     40.0f,
                     [&]
                     {
                         const auto* sa = crowd.get_state(a);
                         const auto* sb = crowd.get_state(b);
                         closest = std::min(closest, get_flat_distance(sa->position, sb->position));
                         return sa->status == nav_agent_status::arrived && sb->status == nav_agent_status::arrived;
                     });
    check(crowd.get_state(a)->status == nav_agent_status::arrived,
          "the first agent gets through the doorway: " + describe_agent(*crowd.get_state(a)));
    check(crowd.get_state(b)->status == nav_agent_status::arrived,
          "and so does the second, the other way: " + describe_agent(*crowd.get_state(b)));
    check(closest >= 2.0f * params.radius * 0.8f, "they never overlap by more than a fifth of their size");
    check(is_on_crowd_mesh(*world, crowd.get_state(a)->position) && is_on_crowd_mesh(*world, crowd.get_state(b)->position),
          "both stand on the mesh");
}

/// @p count agents on a grid from @p corner, @p spacing apart, @p columns to a row.
auto add_crowd_grid(nav_crowd& crowd, size_t count, const math::vec3& corner, float spacing, size_t columns,
                    const nav_agent_params& params, uint32_t group = 0) -> std::vector<nav_agent_id>
{
    std::vector<nav_agent_id> ids;
    for(size_t i = 0; i < count; ++i)
    {
        const math::vec3 offset(float(i % columns) * spacing, 0.0f, float(i / columns) * spacing);
        ids.push_back(crowd.add(corner + offset, params, group));
    }
    return ids;
}

void test_followers_reach_a_target()
{
    auto world = make_crowd_world();
    build_crowd_tiles(*world, {make_crowd_floor(1, math::vec2(0.0f, 0.0f), math::vec2(64.0f, 64.0f))}, 4, 4);
    nav_crowd crowd;
    nav_agent_params params;
    constexpr size_t followers = 500;
    const auto ids = add_crowd_grid(crowd, followers, math::vec3(2.0f, 0.0f, 2.0f), 1.2f, 25, params, 1);
    constexpr uint64_t key = 7;
    const math::vec3 target(40.0f, 0.0f, 40.0f);
    for(const auto id : ids)
    {
        crowd.follow(id, key, 1.5f);
    }
    size_t most_fields = 0;
    size_t most_searches = 0;
    for(int frame = 0; frame < 60 * 30; ++frame)
    {
        crowd.set_target(key, target);
        crowd.step(*world, crowd_dt, {});
        most_fields = std::max(most_fields, crowd.get_stats().fields);
        most_searches = std::max(most_searches, crowd.get_stats().searches);
        note_progress();
    }
    check(most_fields == 1, "the followers of one target share one search");
    check(most_searches < 32, "and each needs no search of its own");

    // A pack of 500 agents of 0.8 m packs within about 10 m of its target; 14.6 m leaves room for the pack's slack.
    const float pack_radius = std::sqrt(float(followers) * 0.64f / 3.14159f) * 1.3f + 1.5f;
    size_t in_pack = 0;
    size_t off_mesh = 0;
    size_t settled = 0;
    math::vec3 middle(0.0f);
    std::vector<math::vec3> positions;
    std::string outside;
    for(const auto id : ids)
    {
        const auto* state = crowd.get_state(id);
        positions.push_back(state->position);
        middle += state->position / float(followers);
        settled += state->status == nav_agent_status::arrived ? 1 : 0;
        const bool is_in = get_flat_distance(state->position, target) <= pack_radius;
        in_pack += is_in ? 1 : 0;
        off_mesh += is_on_crowd_mesh(*world, state->position) ? 0 : 1;
        if(!is_in && outside.size() < 600)
        {
            outside += "\n    " + describe_agent(*state);
        }
    }
    check_eq(in_pack,
             followers,
             fmt::format("every follower reaches the pack within {:.1f} m of the target{}", pack_radius, outside));
    check_eq(off_mesh, 0, "every follower stands on the mesh");
    // The followers came from one side: those the pack held up walked around it, so it stands round its target.
    check(get_flat_distance(middle, target) <= 2.0f,
          fmt::format("the pack stands round its target, not on the side the followers came from (its middle is {:.2f} m "
                      "away)",
                      get_flat_distance(middle, target)));
    check(settled >= followers - followers / 100,
          fmt::format("the pack settles: all but a few followers stand (got {} of {})", settled, followers));
    float closest = 100.0f;
    for(size_t i = 0; i < positions.size(); ++i)
    {
        for(size_t j = i + 1; j < positions.size(); ++j)
        {
            closest = std::min(closest, get_flat_distance(positions[i], positions[j]));
        }
    }
    check(closest >= 2.0f * params.radius * 0.7f,
          fmt::format("no two followers overlap by more than 30% of their size (closest {:.2f} m)", closest));
}

void test_small_pack_stands_round_its_target()
{
    auto world = make_crowd_world();
    build_crowd_tiles(*world, {make_crowd_floor(1, math::vec2(0.0f, 0.0f), math::vec2(64.0f, 64.0f))}, 4, 4);
    nav_crowd crowd;
    nav_agent_params params;
    constexpr size_t followers = 60;
    const auto ids = add_crowd_grid(crowd, followers, math::vec3(2.0f, 0.0f, 2.0f), 1.2f, 10, params, 1);
    constexpr uint64_t key = 9;
    const math::vec3 target(32.0f, 0.0f, 32.0f);
    for(const auto id : ids)
    {
        crowd.follow(id, key, 1.5f);
    }
    for(int frame = 0; frame < 60 * 20; ++frame)
    {
        crowd.set_target(key, target);
        crowd.step(*world, crowd_dt, {});
        note_progress();
    }
    math::vec3 middle(0.0f);
    size_t settled = 0;
    for(const auto id : ids)
    {
        const auto* state = crowd.get_state(id);
        middle += state->position / float(followers);
        settled += state->status == nav_agent_status::arrived ? 1 : 0;
    }
    // A pack of 60 reaches about 6 m: its middle within a metre of the target is a pack all round it.
    check(get_flat_distance(middle, target) <= 1.0f,
          fmt::format("a small pack that came from one side stands round its target (its middle is {:.2f} m away)",
                      get_flat_distance(middle, target)));
    check(settled >= followers - 2,
          fmt::format("and it settles: all but a few followers stand (got {} of {})", settled, followers));
}

/// Runs the same crowd for 400 frames; returns every agent's position and velocity.
auto run_crowd_threads(const nav_world& world, bool parallel) -> std::vector<math::vec3>
{
    nav_crowd crowd;
    crowd.set_parallel(parallel);
    nav_agent_params params;
    const auto pack = add_crowd_grid(crowd, 200, math::vec3(2.0f, 0.0f, 2.0f), 1.1f, 20, params, 1);
    for(const auto id : pack)
    {
        crowd.follow(id, 3, 1.0f);
    }
    nav_agent_params hero = params;
    hero.priority = nav_agent_priority::highest;
    const auto runner = crowd.add(math::vec3(60.0f, 0.0f, 60.0f), hero);
    crowd.set_destination(runner, math::vec3(4.0f, 0.0f, 60.0f));
    const auto walkers = add_crowd_grid(crowd, 40, math::vec3(40.0f, 0.0f, 4.0f), 1.5f, 8, params);
    for(size_t i = 0; i < walkers.size(); ++i)
    {
        crowd.set_destination(walkers[i], math::vec3(4.0f + float(i % 8) * 1.5f, 0.0f, 40.0f + float(i / 8) * 1.5f));
    }
    nav_crowd_settings settings;
    settings.views.push_back(math::vec3(10.0f, 0.0f, 10.0f));
    settings.detail_distance = 30.0f;
    for(int frame = 0; frame < 400; ++frame)
    {
        crowd.set_target(3, math::vec3(40.0f + float(frame) * 0.02f, 0.0f, 30.0f));
        crowd.step(world, crowd_dt, settings);
        note_progress();
    }
    std::vector<math::vec3> out;
    crowd.for_each(
        [&](nav_agent_id, const nav_agent_state& state, const nav_agent_params&)
        {
            out.push_back(state.position);
            out.push_back(state.velocity);
        });
    return out;
}

void test_same_positions_on_any_thread_count()
{
    auto world = make_crowd_world();
    build_crowd_tiles(*world,
                      {make_crowd_floor(1, math::vec2(0.0f, 0.0f), math::vec2(64.0f, 64.0f)),
                       make_crowd_block(2, math::vec3(20.0f, 0.0f, 10.0f), math::vec3(22.0f, 3.0f, 40.0f))},
                      4,
                      4);
    const auto one = run_crowd_threads(*world, false);
    const auto many = run_crowd_threads(*world, true);
    require(one.size() == many.size(), "both runs keep every agent");
    size_t differing = 0;
    for(size_t i = 0; i < one.size(); ++i)
    {
        differing += std::memcmp(&one[i], &many[i], sizeof(math::vec3)) != 0 ? 1 : 0;
    }
    check_eq(differing, 0, "one thread and many end in the same positions and velocities, bit for bit");
}

void test_replans_when_tiles_change()
{
    auto world = make_crowd_world();
    build_crowd_tiles(*world, make_open_ground(), 2, 1);
    nav_crowd crowd;
    nav_agent_params params;
    const auto id = crowd.add(math::vec3(4.0f, 0.0f, 4.0f), params);
    const math::vec3 goal(28.0f, 0.0f, 4.0f);
    crowd.set_destination(id, goal);
    step_crowd_until(crowd,
                     *world,
                     1.0f,
                     []
                     {
                         return false;
                     });
    check(crowd.get_state(id)->status == nav_agent_status::moving, "the agent walks straight for its goal");
    // A wall goes up across its way, leaving a gap at the far side.
    build_crowd_tiles(*world, make_wall_ground(), 2, 1);
    bool went_through_gap = false;
    step_crowd_until(crowd,
                     *world,
                     30.0f,
                     [&]
                     {
                         const auto* state = crowd.get_state(id);
                         went_through_gap |= state->position.z > 11.5f && std::abs(state->position.x - 16.0f) < 1.0f;
                         return state->status == nav_agent_status::arrived;
                     });
    check(crowd.get_state(id)->status == nav_agent_status::arrived, "the agent arrives after the tiles change");
    check(went_through_gap, "through the gap the new wall leaves");
}

/// A box mark of @p area from @p min to @p max.
auto make_crowd_mark(const math::vec3& min, const math::vec3& max, uint8_t area) -> nav_area_mark
{
    return nav_area_mark::make_box((min + max) * 0.5f, (max - min) * 0.5f, 0.0f, area);
}

/// What an agent did walking past a plate that an overlay covers.
struct plate_walk
{
    bool arrived = false;
    /// It stood on the plate while the overlay covered it.
    bool crossed = false;
    std::string state;
};

/**
 * @brief Walks an agent across the open ground from x 4 to x 28, past a plate of its own area at x 14..18, z 0..12
 * that lies on the straight way. @p lit_after seconds into the walk, or before it when 0, an overlay of @p area
 * covers the plate.
 */
auto walk_past_plate(uint8_t area, float lit_after) -> plate_walk
{
    constexpr uint8_t plate = 3;
    auto world = make_crowd_world();
    world->set_area_costs({1.0f, 1.0f, 1.0f, 1.0f, 20.0f});
    build_crowd_tiles(*world,
                      make_open_ground(),
                      2,
                      1,
                      {},
                      {make_crowd_mark(math::vec3(14.0f, -1.0f, -1.0f), math::vec3(18.0f, 2.0f, 12.0f), plate)});
    const auto mark = make_crowd_mark(math::vec3(13.5f, -1.0f, -1.0f), math::vec3(18.5f, 2.0f, 12.5f), area);
    nav_crowd crowd;
    const auto id = crowd.add(math::vec3(4.0f, 0.0f, 4.0f), nav_agent_params{});
    bool lit = false;
    if(lit_after <= 0.0f)
    {
        world->set_cost_overlay(7, mark, 1);
        lit = true;
    }
    crowd.set_destination(id, math::vec3(28.0f, 0.0f, 4.0f));
    plate_walk result;
    for(float elapsed = 0.0f; elapsed < 30.0f && !result.arrived; elapsed += crowd_dt)
    {
        if(!lit && elapsed >= lit_after)
        {
            world->set_cost_overlay(7, mark, 1);
            lit = true;
        }
        crowd.step(*world, crowd_dt, {});
        const auto* state = crowd.get_state(id);
        const math::vec3& at = state->position;
        result.crossed = result.crossed || (lit && at.x > 14.3f && at.x < 17.7f && at.z < 11.7f);
        result.arrived = state->status == nav_agent_status::arrived;
    }
    const auto* state = crowd.get_state(id);
    result.state =
        fmt::format("status {}, at ({:.2f}, {:.2f})", int(state->status), state->position.x, state->position.z);
    return result;
}

void test_keeps_off_costly_areas()
{
    constexpr uint8_t fire = 4;
    // The search goes round the burning plate, and straightening the corridor as it walks keeps it round.
    const auto burning = walk_past_plate(fire, 0.0f);
    check(burning.arrived, "an agent walks past a burning plate and arrives: " + burning.state);
    check(!burning.crossed, "round the plate its search went round, not across it");
    // The plate catches fire while the agent walks toward it on a straight corridor.
    const auto lit = walk_past_plate(fire, 1.0f);
    check(lit.arrived, "an agent arrives when a plate on its way catches fire: " + lit.state);
    check(!lit.crossed, "it searches again and goes round the fire");
    const auto blocked = walk_past_plate(nav_area::not_walkable, 1.0f);
    check(blocked.arrived, "an agent arrives when a Not Walkable overlay lands on its way: " + blocked.state);
    check(!blocked.crossed, "it goes round the overlay, never over it");
}

void test_commands()
{
    auto world = make_crowd_world();
    build_crowd_tiles(*world, make_open_ground(), 2, 1);
    nav_crowd crowd;
    nav_agent_params params;
    const auto id = crowd.add(math::vec3(4.0f, 0.0f, 8.0f), params);

    crowd.set_destination(id, math::vec3(28.0f, 0.0f, 8.0f));
    step_crowd_until(crowd,
                     *world,
                     1.0f,
                     []
                     {
                         return false;
                     });
    const uint32_t walk = crowd.get_state(id)->walk;
    crowd.stop(id);
    check(crowd.get_state(id)->walk == walk + 1, "a stop counts as a new walk");
    check(crowd.get_state(id)->status == nav_agent_status::idle && !crowd.get_state(id)->has_destination,
          "a stopped agent is idle with no destination");
    step_crowd_until(crowd,
                     *world,
                     1.0f,
                     []
                     {
                         return false;
                     });
    check(math::length(crowd.get_state(id)->velocity) < 0.05f, "and slows to a stand");

    crowd.warp(id, math::vec3(20.0f, 0.5f, 12.0f));
    crowd.step(*world, crowd_dt, {});
    check(get_flat_distance(crowd.get_state(id)->position, math::vec3(20.0f, 0.0f, 12.0f)) < 0.05f, "a warp moves it at once");
    check(std::abs(crowd.get_state(id)->position.y) < 0.2f, "onto the mesh under the point");

    const math::vec3 before = crowd.get_state(id)->position;
    crowd.push(id, math::vec3(0.0f, 0.0f, 10.0f));
    crowd.step(*world, crowd_dt, {});
    const math::vec3 after = crowd.get_state(id)->position;
    check(after.z > before.z + 2.0f, "a push shoves it along the mesh");
    check(after.z < 16.0f && is_on_crowd_mesh(*world, after), "and stops it at the mesh's edge");

    // A followed target that is not given any more stops its follower with a reason.
    crowd.follow(id, 42, 1.0f);
    crowd.set_target(42, math::vec3(8.0f, 0.0f, 8.0f));
    crowd.step(*world, crowd_dt, {});
    check(crowd.get_state(id)->follow_key == 42, "the agent follows the target");
    crowd.step(*world, crowd_dt, {});
    crowd.step(*world, crowd_dt, {});
    check(crowd.get_state(id)->status == nav_agent_status::failed || crowd.get_state(id)->follow_key == 0,
          "a target that is gone stops its follower");
    check(!crowd.get_state(id)->reason.empty(), "and says why");

    // An agent its mover holds in place makes no progress: stuck after three seconds.
    const auto held = crowd.add(math::vec3(4.0f, 0.0f, 4.0f), params);
    crowd.set_destination(held, math::vec3(28.0f, 0.0f, 4.0f));
    step_crowd_until(crowd,
                     *world,
                     4.0f,
                     [&]
                     {
                         crowd.sync_position(held, math::vec3(4.0f, 0.0f, 4.0f));
                         return crowd.get_state(held)->status == nav_agent_status::stuck;
                     });
    check(crowd.get_state(held)->status == nav_agent_status::stuck, "an agent held in place is stuck");
    check(!crowd.get_state(held)->reason.empty(), "and says why");
    check(crowd.get_state(held)->stuck_seconds >= 3.0f, "after three seconds without progress");
}

void test_far_agents_step_less_often()
{
    auto world = make_crowd_world();
    build_crowd_tiles(*world, make_open_ground(), 2, 1);
    nav_crowd crowd;
    nav_agent_params params;
    const auto near_id = crowd.add(math::vec3(4.0f, 0.0f, 4.0f), params);
    const auto far_id = crowd.add(math::vec3(4.0f, 0.0f, 12.0f), params);
    crowd.set_destination(near_id, math::vec3(8.0f, 0.0f, 4.0f));
    crowd.set_destination(far_id, math::vec3(28.0f, 0.0f, 12.0f));
    nav_crowd_settings settings;
    settings.detail_distance = 6.0f;
    settings.views.push_back(math::vec3(4.0f, 0.0f, 2.0f));
    size_t steps = 0;
    size_t stepped = 0;
    step_crowd_until(
        crowd,
        *world,
        30.0f,
        [&]
        {
            ++steps;
            stepped += crowd.get_stats().stepped;
            return crowd.get_state(far_id)->status == nav_agent_status::arrived;
        },
        settings);
    check(crowd.get_state(far_id)->is_far, "the agent past the detail distance is far");
    check(!crowd.get_state(near_id)->is_far, "the one by the view is not");
    check(stepped < steps * 2 - steps / 2, "far agents skip most steps");
    check(crowd.get_state(far_id)->status == nav_agent_status::arrived, "and still arrive");
    check(is_on_crowd_mesh(*world, crowd.get_state(far_id)->position), "on the mesh");
}

/// A scene entity with a Nav Agent at @p position.
auto make_agent_entity(scene& scn, const char* name, const math::vec3& position, nav_moved_by moved_by) -> entt::handle
{
    auto entity = scene::create_entity(*scn.registry, name);
    (void)entity.get_or_emplace<active_component>();
    entity.get<transform_component>().set_position_global(position);
    auto& agent = entity.emplace<nav_agent_component>();
    agent.moved_by = moved_by;
    return entity;
}

void test_agents_move_their_entities()
{
    auto world = make_crowd_world();
    build_crowd_tiles(*world, make_open_ground(), 2, 1);
    scene scn("navigation crowd");
    nav_agent_system system;

    auto walker = make_agent_entity(scn, "walker", math::vec3(4.0f, 0.0f, 4.0f), nav_moved_by::agent);
    auto driven = make_agent_entity(scn, "driven", math::vec3(4.0f, 0.0f, 12.0f), nav_moved_by::character_controller);
    auto& controller = driven.emplace<character_controller_component>();
    controller.set_interpolate(true);
    auto scripted = make_agent_entity(scn, "scripted", math::vec3(10.0f, 0.0f, 8.0f), nav_moved_by::script);

    const auto walker_id = system.ensure_agent(walker);
    require(walker_id.is_valid(), "a script's command makes the agent join the crowd before its first step");
    system.get_crowd().set_destination(walker_id, math::vec3(28.0f, 0.0f, 4.0f));
    system.update(*scn.registry, *world, crowd_dt, {});
    const auto driven_id = driven.get<nav_agent_component>().get_crowd_id();
    const auto scripted_id = scripted.get<nav_agent_component>().get_crowd_id();
    require(system.get_crowd().is_alive(driven_id) && system.get_crowd().is_alive(scripted_id),
            "every Nav Agent joins the crowd at the first step");
    check(system.find_entity(walker_id) == walker.entity(), "the crowd member names its entity");
    system.get_crowd().set_destination(driven_id, math::vec3(28.0f, 0.0f, 12.0f));
    system.get_crowd().set_destination(scripted_id, math::vec3(20.0f, 0.0f, 8.0f));

    // The controller moves half of what it is given, as on a slope that slows it.
    math::vec3 handed(0.0f);
    for(int frame = 0; frame < 60 * 2; ++frame)
    {
        system.update(*scn.registry, *world, crowd_dt, {});
        auto& motion = controller.get_motion();
        handed += motion.queued_move;
        auto& transform = driven.get<transform_component>();
        transform.set_position_global(transform.get_position_global() + motion.queued_move * 0.5f);
        motion.queued_move = math::vec3(0.0f);
    }
    const auto* walker_state = system.get_crowd().get_state(walker_id);
    const auto& walker_transform = walker.get<transform_component>();
    check(get_flat_distance(walker_transform.get_position_global(), walker_state->position) < 1e-4f,
          "Agent mode places the entity where its agent is");
    check(walker_transform.get_position_global().x > 8.0f, "and it walked");
    const math::vec3 facing = walker_transform.get_rotation_global() * math::vec3(0.0f, 0.0f, 1.0f);
    check(facing.x > 0.9f, "it faces the way it walks");

    check(handed.x > 5.0f, "Character Controller mode hands the controller the agent's velocity");
    const auto* driven_state = system.get_crowd().get_state(driven_id);
    check(get_flat_distance(driven_state->position, driven.get<transform_component>().get_position_global()) < 0.3f,
          "and the agent follows where the controller went");
    check(driven.get<transform_component>().get_position_global().x < walker_transform.get_position_global().x - 1.0f,
          "which, slowed, is behind the walker");

    check(get_flat_distance(scripted.get<transform_component>().get_position_global(), math::vec3(10.0f, 0.0f, 8.0f)) < 1e-4f,
          "Script mode moves nothing");
    check(math::length(system.get_crowd().get_state(scripted_id)->desired_velocity) > 1.0f,
          "but the agent says where it wants to go");

    // A teleport of an entity its agent moves warps the agent.
    walker.get<transform_component>().set_position_global(math::vec3(20.0f, 0.0f, 12.0f));
    system.update(*scn.registry, *world, crowd_dt, {});
    check(get_flat_distance(walker_state->position, math::vec3(20.0f, 0.0f, 12.0f)) < 0.2f, "a teleport warps the agent");

    // A script's warp moves the entity at once; a script's filter outlasts the component's params.
    check(system.warp_agent(walker, math::vec3(24.0f, 0.0f, 4.0f)), "a script warps an entity's agent");
    check(get_flat_distance(walker.get<transform_component>().get_position_global(), math::vec3(24.0f, 0.0f, 4.0f)) < 1e-4f,
          "the entity stands there at once");
    nav_query_filter avoid;
    avoid.excluded_areas = 1u << 3u;
    avoid.costs[4] = 9.0f;
    system.set_agent_filter(walker, avoid);
    system.update(*scn.registry, *world, crowd_dt, {});
    check(get_flat_distance(walker_state->position, math::vec3(24.0f, 0.0f, 4.0f)) < 0.2f, "the agent stands where it was warped to");
    const auto* walker_params = system.get_crowd().get_params(walker_id);
    check(walker_params != nullptr && walker_params->filter.excluded_areas == avoid.excluded_areas &&
              walker_params->filter.costs[4] == 9.0f,
          "the areas and costs a script gave the agent stay over the component's params");

    // An inactive entity's agent leaves the crowd.
    scripted.remove<active_component>();
    system.update(*scn.registry, *world, crowd_dt, {});
    check(!system.get_crowd().is_alive(scripted_id), "an inactive entity's agent leaves the crowd");
    check(!system.ensure_agent(scripted).is_valid(), "and a command does not bring it back");

    // A copy of an entity carries its original's id: it gets a member of its own.
    auto copy = make_agent_entity(scn, "copy", math::vec3(6.0f, 0.0f, 6.0f), nav_moved_by::agent);
    copy.get<nav_agent_component>().set_crowd_id(walker_id);
    system.update(*scn.registry, *world, crowd_dt, {});
    check(copy.get<nav_agent_component>().get_crowd_id() != walker_id, "a copied agent joins as a member of its own");
    check(walker.get<nav_agent_component>().get_crowd_id() == walker_id, "and the original keeps its member");

    // Play's end drops every agent and group; the agents join again at the next step.
    const uint32_t group = system.create_group(nav_agent_params{}, 8);
    check(system.add_group_member(group, math::vec3(8.0f, 0.0f, 8.0f)) == 0, "a group's first member is number 0");
    system.reset();
    check_eq(system.get_crowd().get_count(), 0, "play's end drops every agent");
    check(system.find_group(group) == nullptr, "and every group");
    const uint32_t next_group = system.create_group(nav_agent_params{}, 8);
    check(next_group != group, "a later group never takes an earlier one's id");
    system.update(*scn.registry, *world, crowd_dt, {});
    check(system.get_crowd().is_alive(walker.get<nav_agent_component>().get_crowd_id()), "the agents join again");
}

void test_groups()
{
    auto world = make_crowd_world();
    build_crowd_tiles(*world, make_open_ground(), 2, 1);
    scene scn("navigation crowd");
    nav_agent_system system;
    const uint32_t group = system.create_group(nav_agent_params{}, 3);
    check(system.add_group_member(group, math::vec3(4.0f, 0.0f, 4.0f)) == 0, "members take numbers from 0");
    check(system.add_group_member(group, math::vec3(4.0f, 0.0f, 6.0f)) == 1, "in order");
    check(system.add_group_member(group, math::vec3(4.0f, 0.0f, 8.0f)) == 2, "up to the capacity");
    check(system.add_group_member(group, math::vec3(4.0f, 0.0f, 10.0f)) == -1, "a full group takes no more");
    system.remove_group_member(group, 1);
    check_eq(system.find_group(group)->get_count(), 2, "a removed member leaves the count");
    check(system.add_group_member(group, math::vec3(4.0f, 0.0f, 12.0f)) == 1, "and its number goes to the next member");

    auto hero = scene::create_entity(*scn.registry, "hero");
    hero.get<transform_component>().set_position_global(math::vec3(24.0f, 0.0f, 8.0f));
    const uint64_t key = nav_agent_system::get_follow_key(hero.entity());
    check(nav_agent_system::get_followed_entity(key) == hero.entity(), "a follow key names its entity");
    for(int32_t member = 0; member < 3; ++member)
    {
        system.get_crowd().follow(system.get_group_member(group, member), key, 1.5f);
    }
    for(int frame = 0; frame < 60 * 10; ++frame)
    {
        system.update(*scn.registry, *world, crowd_dt, {});
    }
    for(int32_t member = 0; member < 3; ++member)
    {
        const auto* state = system.get_crowd().get_state(system.get_group_member(group, member));
        check(state->group == group, "a member knows its group");
        check(get_flat_distance(state->position, math::vec3(24.0f, 0.0f, 8.0f)) < 3.5f,
              "group members follow an entity to where it stands");
    }
    system.destroy_group(group);
    check_eq(system.get_crowd().get_count(), 0, "a destroyed group takes its members out of the crowd");
}

// --- benchmark ---------------------------------------------------------------------------------------------------

/// Rooms of 10 m on a grid over @p size metres, each with a doorway in its east and south walls.
auto make_dungeon(float size) -> std::vector<nav_source>
{
    std::vector<nav_source> sources = {make_crowd_floor(1, math::vec2(0.0f, 0.0f), math::vec2(size, size))};
    uint8_t id = 2;
    for(float x = 10.0f; x < size; x += 10.0f)
    {
        for(float z = 0.0f; z < size; z += 10.0f)
        {
            sources.push_back(make_crowd_block(id++, math::vec3(x - 0.25f, 0.0f, z), math::vec3(x + 0.25f, 3.0f, z + 4.0f)));
            sources.push_back(make_crowd_block(id++, math::vec3(x - 0.25f, 0.0f, z + 6.0f), math::vec3(x + 0.25f, 3.0f, z + 10.0f)));
            sources.push_back(make_crowd_block(id++, math::vec3(z, 0.0f, x - 0.25f), math::vec3(z + 4.0f, 3.0f, x + 0.25f)));
            sources.push_back(make_crowd_block(id++, math::vec3(z + 6.0f, 0.0f, x - 0.25f), math::vec3(z + 10.0f, 3.0f, x + 0.25f)));
        }
    }
    return sources;
}

void print_bench(const char* what, double value, const char* unit, const char* target)
{
    std::printf("%-58s %10.3f %-3s (target %s)\n", what, value, unit, target);
}

template<typename Fn>
auto time_bench_ms(Fn&& fn) -> double
{
    const auto start = std::chrono::steady_clock::now();
    fn();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

/// The median of @p values.
auto get_median(std::vector<double> values) -> double
{
    if(values.empty())
    {
        return 0.0;
    }
    std::nth_element(values.begin(), values.begin() + values.size() / 2, values.end());
    return values[values.size() / 2];
}

void bench_crowd(const nav_world& world, size_t count, bool one_group, const char* what, const char* target)
{
    nav_crowd crowd;
    nav_agent_params params;
    const auto ids = add_crowd_grid(crowd, count, math::vec3(2.0f, 0.0f, 2.0f), 1.2f, 50, params, one_group ? 1 : 0);
    for(size_t i = 0; i < ids.size(); ++i)
    {
        // Split, the agents follow four targets a few metres apart: four searches, and packs that meet.
        crowd.follow(ids[i], one_group ? 1 : 1 + i % 4, 1.5f);
    }
    std::vector<double> times;
    for(int frame = 0; frame < 600; ++frame)
    {
        const math::vec3 target(100.0f + 20.0f * std::sin(float(frame) * 0.01f), 0.0f, 100.0f);
        for(uint64_t key = 1; key <= 4; ++key)
        {
            crowd.set_target(key, target + math::vec3(float(key) * 3.0f, 0.0f, 0.0f));
        }
        const double ms = time_bench_ms(
            [&]
            {
                crowd.step(world, crowd_dt, {});
            });
        if(frame >= 120)
        {
            times.push_back(ms);
        }
        note_progress();
    }
    print_bench(what, get_median(times), "ms", target);
}

/// Every tile of the dungeon of @p size metres for the default agent type, as a volume over it plans them.
auto make_dungeon_plan(const std::vector<nav_source>& dungeon, float size) -> nav_volume_plan
{
    nav_volume_plan plan;
    plan.owner = 1;
    plan.tile_size = NAV_DEFAULT_TILE_SIZE;
    const nav_agent_type type;
    const auto config = make_nav_build_config(type, nav_detail::standard, NAV_DEFAULT_TILE_SIZE);
    plan.agents.push_back({0, type.name, hash_nav_build_config(config)});
    const int32_t tiles = int32_t(size / NAV_DEFAULT_TILE_SIZE);
    for(int32_t z = 0; z < tiles; ++z)
    {
        for(int32_t x = 0; x < tiles; ++x)
        {
            nav_tile_plan tile;
            tile.agent_type = 0;
            tile.coord = {x, z};
            tile.input.config = config;
            tile.input.coord = tile.coord;
            tile.input.min_y = -10.0f;
            tile.input.max_y = 20.0f;
            tile.input.keep_voxel_cache = true;
            const math::bbox reach = config.get_tile_bounds(tile.coord, tile.input.min_y, tile.input.max_y);
            for(const auto& source : dungeon)
            {
                if(source.bounds.intersect(reach))
                {
                    tile.input.sources.push_back(source);
                }
            }
            tile.hash = hash_nav_tile_input(tile.input);
            plan.tiles.push_back(std::move(tile));
        }
    }
    plan.key = 0x5eedu + uint64_t(tiles);
    return plan;
}

/// Corner-to-corner paths across the dungeon in @p data of @p size metres: over the tiles' graphs at the project's
/// search budget, and by the plain search with all the budget it needs and with the project's.
void bench_long_paths(const nav_data& data, float size)
{
    const auto make_world = [&](bool graphs, uint32_t budget)
    {
        auto world = make_crowd_world();
        world->set_path_search_budget(budget);
        for(const auto& tile : data.agent_types.at(0).tiles)
        {
            (void)world->set_tile(0, {tile.x, tile.z}, 1, tile.data, tile.source_hash, nullptr, graphs ? tile.graph : nullptr);
        }
        return world;
    };
    const auto routed_world = make_world(true, 4096);
    const auto plain_world = make_world(false, 65535);
    const auto budget_world = make_world(false, 4096);
    const math::vec3 from(5.0f, 0.0f, 5.0f);
    const math::vec3 to(size - 5.0f, 0.0f, size - 5.0f);
    const auto run = [&](const nav_world& world, nav_path& path)
    {
        std::vector<double> times;
        for(int i = 0; i < 9; ++i)
        {
            path = {};
            times.push_back(time_bench_ms(
                [&]
                {
                    (void)find_nav_path(world, from, to, {}, path);
                }));
        }
        return get_median(times);
    };
    nav_path routed;
    nav_path plain;
    nav_path budgeted;
    const double routed_ms = run(*routed_world, routed);
    const double plain_ms = run(*plain_world, plain);
    (void)run(*budget_world, budgeted);
    require(routed.status == nav_path_status::complete && plain.status == nav_path_status::complete,
            "the bench's long paths are whole");
    // What the graphs add to the mesh, in memory and in the file.
    size_t mesh_bytes = 0;
    size_t graph_bytes = 0;
    for(const auto& tile : data.agent_types.at(0).tiles)
    {
        mesh_bytes += tile.data.size();
        graph_bytes += tile.graph ? tile.graph->get_bytes() : 0;
    }
    print_bench("Tile graphs' bytes over the mesh's", double(graph_bytes) / double(std::max<size_t>(mesh_bytes, 1)), "x", "-");
    print_bench(fmt::format("Path of {:.0f} m over the tiles' graphs ({} polygons looked at)", routed.length, routed.polygons_explored)
                    .c_str(),
                routed_ms,
                "ms",
                "-");
    print_bench(fmt::format("  plain search, unlimited budget ({} polygons looked at)", plain.polygons_explored).c_str(),
                plain_ms,
                "ms",
                "-");
    print_bench("  length over the graphs / plain", double(routed.length / plain.length), "", "<= 1.05");
    print_bench(fmt::format("  plain search at the 4096 budget: {}",
                            budgeted.status == nav_path_status::complete ? "whole" : "stops partway")
                    .c_str(),
                double(budgeted.length),
                "m",
                "-");
    // Shorter paths, where the plain search is cheap: the graphs take over from route_min_tiles tiles apart.
    for(const float across : {64.0f, 96.0f, 160.0f})
    {
        const math::vec3 near_to = from + math::vec3(across, 0.0f, across);
        const auto time_to = [&](const nav_world& world, nav_path& path)
        {
            std::vector<double> times;
            for(int i = 0; i < 21; ++i)
            {
                path = {};
                times.push_back(time_bench_ms(
                    [&]
                    {
                        (void)find_nav_path(world, from, near_to, {}, path);
                    }));
            }
            return get_median(times);
        };
        nav_path near_routed;
        nav_path near_plain;
        const double near_routed_ms = time_to(*routed_world, near_routed);
        const double near_plain_ms = time_to(*plain_world, near_plain);
        print_bench(fmt::format("  {:.0f} m apart: over the graphs, length x{:.3f}", across, near_routed.length / near_plain.length).c_str(),
                    near_routed_ms,
                    "ms",
                    "-");
        print_bench(fmt::format("  {:.0f} m apart: plain", across).c_str(), near_plain_ms, "ms", "-");
    }
}

/// A level of @p size metres built on every core, then its tiles put in at once and through the nav system's budget,
/// as a scene that streams in puts them.
void bench_streaming(float size, const char* build_target)
{
    const auto dungeon = make_dungeon(size);
    const auto plan = make_dungeon_plan(dungeon, size);
    const size_t count = plan.tiles.size();
    std::shared_ptr<const nav_data> data;
    const double build_ms = time_bench_ms(
        [&]
        {
            data = build_nav_volume(plan);
        });
    require(data != nullptr, "the bench's level builds");
    print_bench(fmt::format("Full build, {:.0f} m dungeon ({} tiles), all cores", size, count).c_str(),
                build_ms,
                "ms",
                build_target);
    if(count < 400)
    {
        return;
    }
    bench_long_paths(*data, size);
    {
        auto world = make_crowd_world();
        const auto& tiles = data->agent_types.at(0).tiles;
        const double add_ms = time_bench_ms(
            [&]
            {
                for(const auto& tile : tiles)
                {
                    (void)world->set_tile(0, {tile.x, tile.z}, 1, tile.data, tile.source_hash, nullptr);
                }
            });
        print_bench(fmt::format("Adding {} baked tiles in one frame", count).c_str(), add_ms, "ms", "spread by the budget");
        const double index_ms = time_bench_ms(
            [&]
            {
                (void)world->get_poly_index(0);
            });
        print_bench(fmt::format("Island tables over {} tiles", count).c_str(), index_ms, "ms", "-");
        // An area that moves in play: its overlay makes the index again over the islands the mesh has.
        nav_area_mark gate;
        gate.shape = nav_area_mark::shape_kind::cylinder;
        gate.base = math::vec3(size * 0.5f, -1.0f, size * 0.5f);
        gate.radius = 2.0f;
        gate.height = 4.0f;
        gate.area = nav_area::not_walkable;
        world->set_cost_overlay(1, gate, 1);
        const double overlay_ms = time_bench_ms(
            [&]
            {
                (void)world->get_poly_index(0);
            });
        print_bench(fmt::format("Index again for one overlay over {} tiles", count).c_str(), overlay_ms, "ms", "-");
        const double remove_ms = time_bench_ms(
            [&]
            {
                (void)world->remove_owner(1);
            });
        print_bench(fmt::format("Removing {} tiles (a scene unloads)", count).c_str(), remove_ms, "ms", "-");
    }
    scene scn("bench");
    auto volume = scene::create_entity(*scn.registry, "volume");
    (void)volume.get_or_emplace<active_component>();
    volume.get<transform_component>().set_position_global(math::vec3(size * 0.5f, 5.0f, size * 0.5f));
    auto& component = volume.emplace<nav_mesh_volume_component>();
    component.size = math::vec3(size - 0.1f, 30.0f, size - 0.1f);
    component.set_bake_key(data->key);
    auto world = make_crowd_world();
    nav_system system;
    system.publish(data);
    nav_volume_sync_options options;
    options.max_tiles = 64;
    options.max_time = std::chrono::microseconds(500);
    options.views = {math::vec3(0.0f)};
    std::vector<double> frames;
    while(frames.empty() || system.get_pending_tile_count() > 0)
    {
        frames.push_back(time_bench_ms(
            [&]
            {
                system.sync_volumes(*scn.registry, *world, true, options);
                // A query that frame: the island tables are made again over every tile in.
                (void)world->get_poly_index(0);
            }));
        note_progress();
    }
    std::sort(frames.begin(), frames.end());
    print_bench(fmt::format("Streaming {} tiles at 0.5 ms a frame: frames", count).c_str(), double(frames.size()), "", "-");
    print_bench("  the slowest of those frames, island tables included", frames.back(), "ms", "-");
    print_bench("  the median frame", get_median(frames), "ms", "-");
}

void run_navigation_bench(rtti::context& ctx)
{
    (void)ctx;
    install_nav_library_hooks();
    if(!tests::wants("bench") && !tests::wants("bench-only"))
    {
        skip("The navigation bench runs with --bench or --bench-only.");
    }
    std::printf("\n================================ navigation bench ================================\n");
    constexpr float size = 192.0f;
    const auto dungeon = make_dungeon(size);
    const auto config = make_nav_build_config(nav_agent_type{}, nav_detail::standard, NAV_DEFAULT_TILE_SIZE);
    const int32_t tiles = int32_t(size / NAV_DEFAULT_TILE_SIZE);

    std::vector<double> tile_times;
    auto world = make_crowd_world();
    std::vector<nav_tile_output> outputs;
    const double full_ms = time_bench_ms(
        [&]
        {
            for(int32_t z = 0; z < tiles; ++z)
            {
                for(int32_t x = 0; x < tiles; ++x)
                {
                    nav_tile_input input;
                    input.config = config;
                    input.coord = {x, z};
                    input.min_y = -10.0f;
                    input.max_y = 20.0f;
                    input.sources = dungeon;
                    tile_times.push_back(time_bench_ms(
                        [&]
                        {
                            outputs.push_back(build_nav_tile(std::move(input)));
                        }));
                    note_progress();
                }
            }
        });
    print_bench("Tile build, 16 m dungeon tile, one core (median)", get_median(tile_times), "ms", "<= 5 ms");
    {
        // A door shut in a built tile: the tile rebuilt from its voxel cache with the door's mark.
        nav_tile_input input;
        input.config = config;
        input.coord = {1, 1};
        input.min_y = -10.0f;
        input.max_y = 20.0f;
        input.sources = dungeon;
        input.keep_voxel_cache = true;
        const auto cached = build_nav_tile(std::move(input));
        std::vector<double> rebuild_times;
        for(int i = 0; i < 50; ++i)
        {
            nav_tile_input from_cache;
            from_cache.config = config;
            from_cache.coord = {1, 1};
            from_cache.min_y = -10.0f;
            from_cache.max_y = 20.0f;
            from_cache.voxel_cache = cached.voxel_cache;
            from_cache.keep_voxel_cache = true;
            from_cache.marks = {nav_area_mark::make_box(math::vec3(20.0f, 1.25f, 25.0f + 0.01f * float(i)),
                                                        math::vec3(0.25f, 1.25f, 1.1f),
                                                        0.0f)};
            rebuild_times.push_back(time_bench_ms(
                [&]
                {
                    (void)build_nav_tile(std::move(from_cache));
                }));
            note_progress();
        }
        print_bench("Tile rebuild from its voxel cache, one door (median)", get_median(rebuild_times), "ms", "<= 1 ms");
    }
    print_bench(fmt::format("Full build, {:.0f} m dungeon ({} tiles), one core", size, tiles * tiles).c_str(),
                full_ms,
                "ms",
                "<= 300 ms on all cores");
    std::vector<double> commit_times;
    for(size_t first = 0; first + 16 <= outputs.size(); first += 16)
    {
        commit_times.push_back(time_bench_ms(
            [&]
            {
                for(size_t i = first; i < first + 16; ++i)
                {
                    const int32_t x = int32_t(i) % tiles;
                    const int32_t z = int32_t(i) / tiles;
                    (void)world->set_tile(0, {x, z}, 1, std::move(outputs[i].data), 0, nullptr);
                }
            }));
    }
    print_bench("Commit of 16 finished tiles (median)", get_median(commit_times), "ms", "<= 0.1 ms");

    std::vector<double> path_times;
    nav_path path;
    for(int i = 0; i < 200; ++i)
    {
        const math::vec3 from(5.0f + float(i % 5), 0.0f, 5.0f);
        const math::vec3 to(45.0f + float(i % 5), 0.0f, 35.0f);
        path_times.push_back(time_bench_ms(
            [&]
            {
                (void)find_nav_path(*world, from, to, {}, path);
            }));
    }
    print_bench("Path query, 50 m through rooms (median)", get_median(path_times) * 1000.0, "us", "<= 50 us");
    std::vector<double> click_times;
    for(int i = 0; i < 200; ++i)
    {
        const math::vec3 click(45.0f + float(i % 5), 0.4f, 35.0f);
        click_times.push_back(time_bench_ms(
            [&]
            {
                const auto hit = sample_nav_position(*world, click, NAV_REACH_DISTANCE);
                if(hit && check_nav_reachable(*world, math::vec3(5.0f, 0.0f, 5.0f), hit->position, {}).is_reachable)
                {
                    (void)find_nav_path(*world, math::vec3(5.0f, 0.0f, 5.0f), hit->position, {}, path);
                }
            }));
    }
    print_bench("Hero click: sample, island check, path (median)", get_median(click_times), "ms", "<= 0.2 ms");

    auto open = make_crowd_world();
    std::vector<nav_source> ground = {make_crowd_floor(1, math::vec2(0.0f, 0.0f), math::vec2(size, size))};
    for(uint8_t pillar = 0; pillar < 40; ++pillar)
    {
        const float x = 20.0f + float(pillar % 8) * 18.0f;
        const float z = 20.0f + float(pillar / 8) * 30.0f;
        ground.push_back(make_crowd_block(uint8_t(2 + pillar), math::vec3(x, 0.0f, z), math::vec3(x + 2.0f, 3.0f, z + 2.0f)));
    }
    build_crowd_tiles(*open, ground, tiles, tiles);
    bench_crowd(*open, 500, false, "Crowd step, 500 agents with avoidance (median)", "<= 1.0 ms");
    bench_crowd(*open, 2000, true, "Crowd step, 2000 agents in one group, one shared field (median)", "<= 2.0 ms");

    bench_streaming(208.0f, "<= 300 ms on all cores");
    bench_streaming(368.0f, "-");
}

void run_navigation_crowd_suite(rtti::context& ctx)
{
    (void)ctx;
    install_nav_library_hooks();
    RUN_CASE(test_one_agent_arrives());
    RUN_CASE(test_walks_round_a_wall_end_at_speed());
    RUN_CASE(test_walks_out_of_a_narrow_gap(false, false));
    RUN_CASE(test_walks_out_of_a_narrow_gap(true, false));
    RUN_CASE(test_walks_out_of_a_narrow_gap(true, true));
    RUN_CASE(test_walks_a_turned_terrace_station(false));
    RUN_CASE(test_walks_a_turned_terrace_station(true));
    RUN_CASE(test_walks_off_a_wall_it_stands_on());
    RUN_CASE(test_two_agents_swap_through_a_doorway());
    RUN_CASE(test_steps_aside_from_a_moving_crate());
    RUN_CASE(test_followers_reach_a_target());
    RUN_CASE(test_small_pack_stands_round_its_target());
    RUN_CASE(test_same_positions_on_any_thread_count());
    RUN_CASE(test_replans_when_tiles_change());
    RUN_CASE(test_keeps_off_costly_areas());
    RUN_CASE(test_commands());
    RUN_CASE(test_far_agents_step_less_often());
    RUN_CASE(test_agents_move_their_entities());
    RUN_CASE(test_groups());
}

} // namespace

REGISTER_TEST_SUITE("navigation crowd", run_navigation_crowd_suite)
REGISTER_TEST_SUITE("navigation bench", run_navigation_bench, {.lane = ::unravel::suite_lane::exclusive})
