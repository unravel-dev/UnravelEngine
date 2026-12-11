/*
 * Validation suite for Nav Links: the links a tile build adds, the ones Generate Links makes, and agents crossing them.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "navigation links"
 *
 * What it pins:
 *   - a link across a gap joins two floors: a path crosses it, and an agent crosses it the way its traversal says (a
 *     walk, a jump in an arc, a drop, a climb, a teleport); at a Custom link the agent waits until complete_link;
 *   - a teleport, or a Custom link once completed, carries no speed to where it lands: the agent stands there;
 *   - an agent on a link says where it is in crossing it: approaching its start, then crossing with a progress that
 *     rises from 0 to 1 over the duration its traversal takes;
 *   - the next link on an agent's way is named before the agent takes it, its start on the agent's side, with a
 *     distance that shrinks as the agent walks to it, and no link is named ahead while it is on one;
 *   - a one-way drop joins the upper floor to the lower and not back: reachability, the islands and the path agree;
 *   - followers that share one search take the links on their way: a pack drops off a ledge rather than walk round by
 *     the steps, goes up a link that goes both ways, and never up a drop;
 *   - turning a link off and on changes the mesh in place, with no tile built again, and paths follow it;
 *   - Generate Links makes a drop off a ledge and a jump over a gap within the agent type's Max Drop and Max Jump, and
 *     rejects the ones past them with a reason that says by how much.
 */

#include "../tests.h"

#include <engine/navigation/nav_crowd.h>
#include <engine/navigation/nav_links.h>
#include <engine/navigation/nav_query.h>
#include <engine/navigation/nav_tile_builder.h>
#include <engine/navigation/nav_world.h>
#include <logging/logging.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

using namespace unravel;
using namespace unravel::test;

namespace
{

constexpr float link_dt = 1.0f / 60.0f;
constexpr uint32_t gap_link_id = 7;

auto make_link_uuid(uint8_t index) -> hpp::uuid
{
    std::array<uint8_t, 16> bytes{};
    bytes[15] = index;
    return hpp::uuid(bytes);
}

/// A box source from @p min to @p max.
auto make_link_block(uint8_t id, const math::vec3& min, const math::vec3& max) -> nav_source
{
    nav_source source;
    source.entity = make_link_uuid(id);
    source.kind = nav_source_kind::box;
    source.world = math::translate(math::mat4(1.0f), (min + max) * 0.5f);
    source.size = max - min;
    source.bounds = math::bbox(min, max);
    return source;
}

/// Two floors with their tops at y = 0, x 2..7 and 9..14, z 2..14: a 2 m gap between them, inside tile 0, 0.
auto make_gap_floors(float gap = 2.0f) -> std::vector<nav_source>
{
    return {make_link_block(1, math::vec3(2.0f, -1.0f, 2.0f), math::vec3(7.0f, 0.0f, 14.0f)),
            make_link_block(2, math::vec3(7.0f + gap, -1.0f, 2.0f), math::vec3(12.0f + gap, 0.0f, 14.0f))};
}

/// A ledge 2 m high over x 2..7 beside a floor at y = 0 over x 7..14, z 2..14.
auto make_ledge(float height = 2.0f) -> std::vector<nav_source>
{
    return {make_link_block(1, math::vec3(2.0f, -1.0f, 2.0f), math::vec3(7.0f, height, 14.0f)),
            make_link_block(2, math::vec3(7.0f, -1.0f, 2.0f), math::vec3(14.0f, 0.0f, 14.0f))};
}

/// The link across the gap of make_gap_floors, at z = 8.
auto make_gap_link(nav_link_traversal traversal, bool two_way = true) -> nav_link_source
{
    nav_link_source link;
    link.start = math::vec3(6.5f, 0.0f, 8.0f);
    link.end = math::vec3(9.5f, 0.0f, 8.0f);
    link.two_way = two_way;
    link.traversal = traversal;
    link.area = nav_area::jump;
    link.id = gap_link_id;
    return link;
}

/// Builds tile 0, 0 over @p sources with @p links for @p agent into @p world; returns the build's output.
auto build_link_tile(nav_world& world,
                     const nav_agent_type& agent,
                     const std::vector<nav_source>& sources,
                     const std::vector<nav_link_source>& links,
                     bool capture_stages = false) -> nav_tile_output
{
    nav_tile_input input;
    input.config = make_nav_build_config(agent, nav_detail::standard, NAV_DEFAULT_TILE_SIZE);
    input.coord = {0, 0};
    input.min_y = -10.0f;
    input.max_y = 20.0f;
    input.sources = sources;
    input.links = links;
    input.capture_stages = capture_stages;
    auto output = build_nav_tile(std::move(input));
    require(output.error.empty(), "a test tile builds: " + output.error);
    auto data = output.data;
    const auto commit = world.set_tile(0, {0, 0}, 1, std::move(data), 0, nullptr);
    require(commit == nav_tile_commit::added, "a test tile goes in");
    return output;
}

auto make_link_world(const nav_agent_type& agent = {}) -> std::unique_ptr<nav_world>
{
    auto world = std::make_unique<nav_world>();
    world->configure({agent}, NAV_DEFAULT_TILE_SIZE);
    return world;
}

auto describe_link_agent(const nav_agent_state& state) -> std::string
{
    return fmt::format("status {}, at ({:.2f}, {:.2f}, {:.2f}), reason \"{}\"",
                       int(state.status),
                       state.position.x,
                       state.position.y,
                       state.position.z,
                       state.reason);
}

/// What an agent walking from the left floor to the right one across a link did.
struct link_crossing
{
    bool arrived = false;
    bool was_on_link = false;
    bool waited = false;
    float highest = -1000.0f;
    float seconds_on_link = 0.0f;
    /// The farthest it moved in one step.
    float longest_step = 0.0f;
    nav_link_traversal traversal = nav_link_traversal::walk;
    uint32_t link_id = 0;
    std::string state;
};

/// Walks an agent across the gap's link of @p traversal; a Custom link is completed after @p wait_seconds of waiting.
auto cross_gap_link(nav_link_traversal traversal, float wait_seconds = 0.5f) -> link_crossing
{
    auto world = make_link_world();
    build_link_tile(*world, nav_agent_type{}, make_gap_floors(), {make_gap_link(traversal)});
    nav_crowd crowd;
    nav_agent_params params;
    params.stop_distance = 0.2f;
    const auto id = crowd.add(math::vec3(3.5f, 0.0f, 8.0f), params);
    const math::vec3 goal(12.5f, 0.0f, 8.0f);
    crowd.set_destination(id, goal);
    link_crossing result;
    float waited = 0.0f;
    for(float elapsed = 0.0f; elapsed < 20.0f; elapsed += link_dt)
    {
        const math::vec3 before = crowd.get_state(id)->position;
        crowd.step(*world, link_dt, {});
        const auto* state = crowd.get_state(id);
        result.longest_step = std::max(result.longest_step, math::distance(before, state->position));
        if(state->status == nav_agent_status::on_link)
        {
            result.was_on_link = true;
            result.seconds_on_link += link_dt;
            result.highest = std::max(result.highest, state->position.y);
            result.traversal = state->link.traversal;
            result.link_id = state->link.id;
            if(state->link.phase == nav_link_phase::waiting)
            {
                result.waited = true;
                waited += link_dt;
                if(waited >= wait_seconds)
                {
                    crowd.complete_link(id);
                }
            }
        }
        if(state->status == nav_agent_status::arrived)
        {
            result.arrived = true;
            break;
        }
    }
    result.state = describe_link_agent(*crowd.get_state(id));
    return result;
}

void test_link_joins_two_floors()
{
    auto world = make_link_world();
    build_link_tile(*world, nav_agent_type{}, make_gap_floors(), {});
    nav_path path;
    check(!find_nav_path(*world, math::vec3(3.5f, 0.0f, 8.0f), math::vec3(12.5f, 0.0f, 8.0f), {}, path),
          "without the link the gap parts the floors");

    build_link_tile(*world, nav_agent_type{}, make_gap_floors(), {make_gap_link(nav_link_traversal::jump)});
    path = {};
    check(find_nav_path(*world, math::vec3(3.5f, 0.0f, 8.0f), math::vec3(12.5f, 0.0f, 8.0f), {}, path),
          "with the link a path crosses the gap: " + path.reason);
    path = {};
    check(find_nav_path(*world, math::vec3(12.5f, 0.0f, 8.0f), math::vec3(3.5f, 0.0f, 8.0f), {}, path),
          "a two-way link is crossed back: " + path.reason);
    const auto index = world->get_poly_index(0);
    require(index != nullptr, "the world makes its islands");
    check(index->get_islands().size() == 1, fmt::format("a two-way link makes one island of both floors, not {}",
                                                        index->get_islands().size()));
}

void test_agents_cross_each_traversal()
{
    const auto walk = cross_gap_link(nav_link_traversal::walk);
    check(walk.arrived && walk.was_on_link, "an agent walks across a Walk link and arrives: " + walk.state);
    check(walk.link_id == gap_link_id, "the agent reads the id of the link it crosses");
    check(walk.highest < 0.2f, fmt::format("a walk stays level, not {:.2f} m up", walk.highest));
    // 3 m at 3.5 m/s.
    check(walk.seconds_on_link > 0.6f && walk.seconds_on_link < 1.4f,
          fmt::format("a walk takes the time its length asks at the agent's speed, not {:.2f} s", walk.seconds_on_link));

    const auto jump = cross_gap_link(nav_link_traversal::jump);
    check(jump.arrived && jump.was_on_link, "an agent jumps across a Jump link and arrives: " + jump.state);
    check(jump.traversal == nav_link_traversal::jump, "the agent says it jumps");
    check(jump.highest > 0.3f, fmt::format("a jump rises in an arc, {:.2f} m at its top", jump.highest));

    const auto climb = cross_gap_link(nav_link_traversal::climb);
    check(climb.arrived && climb.was_on_link, "an agent climbs a Climb link and arrives: " + climb.state);
    check(climb.seconds_on_link > walk.seconds_on_link * 1.5f,
          fmt::format("a climb is slower than a walk: {:.2f} s against {:.2f} s", climb.seconds_on_link, walk.seconds_on_link));

    const auto teleport = cross_gap_link(nav_link_traversal::teleport);
    check(teleport.arrived && teleport.was_on_link, "an agent takes a Teleport link and arrives: " + teleport.state);
    check(teleport.longest_step > 2.5f,
          fmt::format("a teleport moves to the end in one step, not {:.2f} m at most", teleport.longest_step));

    const auto custom = cross_gap_link(nav_link_traversal::custom, 0.5f);
    check(custom.waited, "an agent waits at a Custom link for its script");
    check(custom.seconds_on_link >= 0.5f, "it waits until complete_link");
    check(custom.arrived, "after complete_link it goes on and arrives: " + custom.state);
}

void test_custom_link_waits_for_its_script()
{
    auto world = make_link_world();
    build_link_tile(*world, nav_agent_type{}, make_gap_floors(), {make_gap_link(nav_link_traversal::custom)});
    nav_crowd crowd;
    const auto id = crowd.add(math::vec3(3.5f, 0.0f, 8.0f), nav_agent_params{});
    check(!crowd.complete_link(id), "complete_link does nothing for an agent at no link");
    crowd.set_destination(id, math::vec3(12.5f, 0.0f, 8.0f));
    for(float elapsed = 0.0f; elapsed < 10.0f; elapsed += link_dt)
    {
        crowd.step(*world, link_dt, {});
    }
    const auto* state = crowd.get_state(id);
    check(state->status == nav_agent_status::on_link && state->link.phase == nav_link_phase::waiting,
          "without complete_link it waits at the start for good: " + describe_link_agent(*state));
    check(state->link.progress == 0.0f && state->link.duration == 0.0f,
          fmt::format("a Custom link it waits at has no progress ({:.2f}) and no duration ({:.2f})",
                      state->link.progress,
                      state->link.duration));
    check(state->position.x < 7.0f, "it waits on its own side of the gap");
    check(crowd.complete_link(id), "complete_link ends the wait");
    crowd.step(*world, link_dt, {});
    check(crowd.get_state(id)->position.x > 9.0f, "the next step puts it at the link's end");
}

/// Takes an agent over the gap's link of @p traversal to the link's own end and returns how far it stood from that end
/// a second after it landed; a Custom link is completed as soon as the agent waits at it.
auto get_drift_after_instant_link(nav_link_traversal traversal) -> float
{
    auto world = make_link_world();
    build_link_tile(*world, nav_agent_type{}, make_gap_floors(), {make_gap_link(traversal)});
    nav_crowd crowd;
    nav_agent_params params;
    params.stop_distance = 0.2f;
    const auto id = crowd.add(math::vec3(3.5f, 0.0f, 8.0f), params);
    const math::vec3 end(9.5f, 0.0f, 8.0f);
    crowd.set_destination(id, end);
    bool landed = false;
    float after = 0.0f;
    for(float elapsed = 0.0f; elapsed < 20.0f && after < 1.0f; elapsed += link_dt)
    {
        crowd.step(*world, link_dt, {});
        const auto* state = crowd.get_state(id);
        if(state->status == nav_agent_status::on_link && state->link.phase == nav_link_phase::waiting)
        {
            crowd.complete_link(id);
        }
        landed = landed || state->position.x > 8.0f;
        after += landed ? link_dt : 0.0f;
    }
    require(landed, "the agent crosses the link: " + describe_link_agent(*crowd.get_state(id)));
    return math::distance(crowd.get_state(id)->position, end);
}

void test_instant_links_land_standing()
{
    // The link's end is the goal: the agent lands there and has nothing left to walk.
    const float teleport = get_drift_after_instant_link(nav_link_traversal::teleport);
    check(teleport < 0.3f,
          fmt::format("an agent that teleports to its goal stands where it lands, not {:.2f} m away", teleport));
    const float custom = get_drift_after_instant_link(nav_link_traversal::custom);
    check(custom < 0.3f,
          fmt::format("an agent whose Custom link is completed stands where it lands, not {:.2f} m away", custom));
}

/// What an agent said about the gap's link, step by step, while it crossed it.
struct link_phases
{
    int approaching_steps = 0;
    int crossing_steps = 0;
    bool approaches_after_crossing = false;
    bool has_progress_before_crossing = false;
    bool progress_falls = false;
    float first_progress = -1.0f;
    float last_progress = 0.0f;
    float duration = 0.0f;
    bool landed = false;
};

/// Walks an agent across the gap's link of @p traversal and gathers what it said about the link at each step.
auto watch_link_phases(nav_link_traversal traversal) -> link_phases
{
    auto world = make_link_world();
    build_link_tile(*world, nav_agent_type{}, make_gap_floors(), {make_gap_link(traversal)});
    nav_crowd crowd;
    nav_agent_params params;
    params.stop_distance = 0.2f;
    const auto id = crowd.add(math::vec3(3.5f, 0.0f, 8.0f), params);
    crowd.set_destination(id, math::vec3(12.5f, 0.0f, 8.0f));
    link_phases result;
    nav_link_phase previous = nav_link_phase::none;
    for(float elapsed = 0.0f; elapsed < 20.0f && !result.landed; elapsed += link_dt)
    {
        crowd.step(*world, link_dt, {});
        const auto* state = crowd.get_state(id);
        if(state->status != nav_agent_status::on_link)
        {
            result.landed = previous == nav_link_phase::crossing;
            continue;
        }
        const nav_agent_link& link = state->link;
        if(link.phase == nav_link_phase::approaching)
        {
            ++result.approaching_steps;
            result.approaches_after_crossing = result.approaches_after_crossing || result.crossing_steps > 0;
            result.has_progress_before_crossing = result.has_progress_before_crossing || link.progress != 0.0f;
        }
        else if(link.phase == nav_link_phase::crossing)
        {
            if(result.crossing_steps == 0)
            {
                result.first_progress = link.progress;
            }
            result.progress_falls = result.progress_falls || link.progress < result.last_progress;
            result.last_progress = link.progress;
            ++result.crossing_steps;
        }
        result.duration = link.duration;
        previous = link.phase;
    }
    return result;
}

void test_link_progress_follows_the_crossing()
{
    struct expectation
    {
        nav_link_traversal traversal;
        const char* name;
        /// The seconds crossing the gap's 3 m takes at the default speed of 3.5 m/s.
        float duration;
    };
    const expectation cases[] = {
        {nav_link_traversal::walk, "walk", 3.0f / 3.5f},
        {nav_link_traversal::jump, "jump", 3.0f / 3.5f},
        {nav_link_traversal::climb, "climb", 3.0f / 1.75f},
    };
    for(const auto& item : cases)
    {
        const link_phases phases = watch_link_phases(item.traversal);
        require(phases.landed, fmt::format("an agent crosses a {} link and lands", item.name));
        check(phases.approaching_steps >= 1,
              fmt::format("the step it takes a {} link says it approaches the start", item.name));
        check(!phases.approaches_after_crossing && !phases.has_progress_before_crossing,
              fmt::format("on a {} link it approaches only before it crosses, with no progress", item.name));
        check(std::abs(phases.duration - item.duration) < 0.01f,
              fmt::format("a {} link takes {:.3f} s, not {:.3f} s", item.name, item.duration, phases.duration));
        const float crossed = float(phases.crossing_steps) * link_dt;
        check(std::abs(crossed - phases.duration) <= link_dt * 1.5f,
              fmt::format("it crosses a {} link for its duration, {:.3f} s, not {:.3f} s",
                          item.name,
                          phases.duration,
                          crossed));
        const float one_step = link_dt / phases.duration;
        check(phases.first_progress >= 0.0f && phases.first_progress <= one_step * 1.01f,
              fmt::format("a {} crossing starts at a progress of 0, not {:.3f}", item.name, phases.first_progress));
        check(phases.last_progress >= 1.0f - one_step * 1.01f,
              fmt::format("a {} crossing ends at a progress of 1, not {:.3f}", item.name, phases.last_progress));
        check(!phases.progress_falls, fmt::format("progress across a {} link never falls", item.name));
    }
}

/// What an agent named as the link ahead while it walked across the gap from @p from to @p to.
struct link_lookahead
{
    bool is_named = false;
    bool is_named_on_link = false;
    bool is_named_after_landing = false;
    bool distance_grows = false;
    float first_distance = 0.0f;
    float last_distance = 0.0f;
    nav_agent_link ahead;
    bool arrived = false;
};

auto watch_link_ahead(const math::vec3& from, const math::vec3& to) -> link_lookahead
{
    auto world = make_link_world();
    build_link_tile(*world, nav_agent_type{}, make_gap_floors(), {make_gap_link(nav_link_traversal::jump)});
    nav_crowd crowd;
    nav_agent_params params;
    params.stop_distance = 0.2f;
    const auto id = crowd.add(from, params);
    crowd.set_destination(id, to);
    link_lookahead result;
    bool was_on_link = false;
    for(float elapsed = 0.0f; elapsed < 20.0f; elapsed += link_dt)
    {
        crowd.step(*world, link_dt, {});
        const auto* state = crowd.get_state(id);
        if(state->status == nav_agent_status::on_link)
        {
            was_on_link = true;
            result.is_named_on_link = result.is_named_on_link || state->has_link_ahead;
            continue;
        }
        if(state->status == nav_agent_status::arrived)
        {
            result.arrived = true;
            break;
        }
        if(!state->has_link_ahead)
        {
            continue;
        }
        if(was_on_link)
        {
            result.is_named_after_landing = true;
            continue;
        }
        if(!result.is_named)
        {
            result.is_named = true;
            result.first_distance = state->link_ahead_distance;
            result.ahead = state->link_ahead;
        }
        else
        {
            result.distance_grows = result.distance_grows || state->link_ahead_distance > result.last_distance + 0.01f;
        }
        result.last_distance = state->link_ahead_distance;
    }
    return result;
}

void test_link_ahead_is_named_before_it_is_taken()
{
    const math::vec3 left_side(6.5f, 0.0f, 8.0f);
    const math::vec3 right_side(9.5f, 0.0f, 8.0f);
    struct direction
    {
        const char* name;
        math::vec3 from;
        math::vec3 to;
        math::vec3 near_end;
        math::vec3 far_end;
    };
    const direction directions[] = {
        {"left to right", math::vec3(3.5f, 0.0f, 8.0f), math::vec3(12.5f, 0.0f, 8.0f), left_side, right_side},
        {"right to left", math::vec3(12.5f, 0.0f, 8.0f), math::vec3(3.5f, 0.0f, 8.0f), right_side, left_side},
    };
    for(const auto& item : directions)
    {
        const link_lookahead seen = watch_link_ahead(item.from, item.to);
        require(seen.arrived, fmt::format("an agent walks across the gap {}", item.name));
        require(seen.is_named, fmt::format("walking {}, the link is named ahead before the agent takes it", item.name));
        check(seen.ahead.traversal == nav_link_traversal::jump && seen.ahead.id == gap_link_id,
              fmt::format("walking {}, the link ahead is the gap's jump", item.name));
        check(seen.ahead.phase == nav_link_phase::none, "a link ahead has no phase yet");
        check(math::distance(seen.ahead.start, item.near_end) < 0.3f &&
                  math::distance(seen.ahead.end, item.far_end) < 0.3f,
              fmt::format("walking {}, the link ahead starts on the agent's side: ({:.2f}, {:.2f}) to ({:.2f}, {:.2f})",
                          item.name,
                          seen.ahead.start.x,
                          seen.ahead.start.z,
                          seen.ahead.end.x,
                          seen.ahead.end.z));
        check(seen.first_distance > 2.0f,
              fmt::format("walking {}, the link is named from {:.2f} m, over 2 m away",
                          item.name,
                          seen.first_distance));
        check(seen.last_distance < 1.0f,
              fmt::format("walking {}, it is still named {:.2f} m before the agent takes it",
                          item.name,
                          seen.last_distance));
        check(!seen.distance_grows, fmt::format("walking {}, the distance to the link ahead only shrinks", item.name));
        check(!seen.is_named_on_link, fmt::format("walking {}, no link is ahead while it is on one", item.name));
        check(!seen.is_named_after_landing,
              fmt::format("walking {}, past the gap's only link none is named ahead", item.name));
    }
}

void test_one_way_drop_counts_in_reachability()
{
    auto world = make_link_world();
    nav_link_source drop;
    drop.start = math::vec3(6.5f, 2.0f, 8.0f);
    drop.end = math::vec3(7.8f, 0.0f, 8.0f);
    drop.two_way = false;
    drop.traversal = nav_link_traversal::drop;
    drop.id = 9;
    build_link_tile(*world, nav_agent_type{}, make_ledge(), {drop});
    const math::vec3 upper(4.0f, 2.0f, 8.0f);
    const math::vec3 lower(11.0f, 0.0f, 8.0f);
    const auto down = check_nav_reachable(*world, upper, lower);
    const auto up = check_nav_reachable(*world, lower, upper);
    check(down.is_reachable, "the lower floor is reached from the ledge down the drop: " + down.reason);
    check(!up.is_reachable, "the ledge is not reached from below: a drop goes one way");
    check(!up.reason.empty(), "an unreachable point says why");

    const auto index = world->get_poly_index(0);
    require(index != nullptr, "the world makes its islands");
    check(index->get_islands().size() == 2,
          fmt::format("a one-way link leaves two islands, not {}", index->get_islands().size()));
    const auto upper_hit = sample_nav_position(*world, upper, 1.0f);
    const auto lower_hit = sample_nav_position(*world, lower, 1.0f);
    require(upper_hit && lower_hit, "both floors have mesh");
    check(upper_hit->island != lower_hit->island, "the ledge and the floor are islands of their own");
    check(index->can_reach(upper_hit->island, lower_hit->island), "the islands say the ledge reaches the floor");
    check(!index->can_reach(lower_hit->island, upper_hit->island), "and that the floor does not reach the ledge");

    nav_path path;
    check(find_nav_path(*world, upper, lower, {}, path), "a path goes down the drop: " + path.reason);
    path = {};
    check(!find_nav_path(*world, lower, upper, {}, path), "no path climbs back up it");
}

/// A ledge 1 m high over x 2..7, z 2..8, with steps down along z to a floor at y = 0 that runs round it: x 7..14 beside
/// the ledge, and x 2..7 past the steps. A link off the ledge's side at z = 5 is the short way between them.
auto make_ledge_with_steps() -> std::vector<nav_source>
{
    return {make_link_block(1, math::vec3(2.0f, -1.0f, 2.0f), math::vec3(7.0f, 1.0f, 8.0f)),
            make_link_block(2, math::vec3(2.0f, -1.0f, 8.0f), math::vec3(7.0f, 0.75f, 9.0f)),
            make_link_block(3, math::vec3(2.0f, -1.0f, 9.0f), math::vec3(7.0f, 0.5f, 10.0f)),
            make_link_block(4, math::vec3(2.0f, -1.0f, 10.0f), math::vec3(7.0f, 0.25f, 11.0f)),
            make_link_block(5, math::vec3(2.0f, -1.0f, 11.0f), math::vec3(7.0f, 0.0f, 14.0f)),
            make_link_block(6, math::vec3(7.0f, -1.0f, 2.0f), math::vec3(14.0f, 0.0f, 14.0f))};
}

/// The link off the side of make_ledge_with_steps.
auto make_ledge_link(nav_link_traversal traversal, bool two_way) -> nav_link_source
{
    nav_link_source link;
    link.start = math::vec3(6.5f, 1.0f, 5.0f);
    link.end = math::vec3(7.8f, 0.0f, 5.0f);
    link.two_way = two_way;
    link.traversal = traversal;
    link.id = 11;
    return link;
}

/// What a pack that followed one target did.
struct pack_crossing
{
    size_t followers = 0;
    /// The followers that went on the link.
    size_t crossed = 0;
    /// The followers that stand near the target, on its floor.
    size_t reached = 0;
    size_t most_fields = 0;
    nav_link_traversal traversal = nav_link_traversal::walk;
    std::string elsewhere;
};

/// Six agents from @p from follow a target at @p target over make_ledge_with_steps with @p link.
auto follow_pack_across(const nav_link_source& link, const math::vec3& from, const math::vec3& target) -> pack_crossing
{
    auto world = make_link_world();
    build_link_tile(*world, nav_agent_type{}, make_ledge_with_steps(), {link});
    nav_crowd crowd;
    nav_agent_params params;
    constexpr uint64_t key = 3;
    std::vector<nav_agent_id> ids;
    for(int row = 0; row < 2; ++row)
    {
        for(int column = 0; column < 3; ++column)
        {
            ids.push_back(crowd.add(from + math::vec3(float(column), 0.0f, float(row) * 1.5f), params));
            crowd.follow(ids.back(), key, 1.0f);
        }
    }
    pack_crossing result;
    result.followers = ids.size();
    std::vector<bool> crossed(ids.size(), false);
    for(float elapsed = 0.0f; elapsed < 20.0f; elapsed += link_dt)
    {
        crowd.set_target(key, target);
        crowd.step(*world, link_dt, {});
        result.most_fields = std::max(result.most_fields, crowd.get_stats().fields);
        for(size_t i = 0; i < ids.size(); ++i)
        {
            const auto* state = crowd.get_state(ids[i]);
            if(state->status == nav_agent_status::on_link)
            {
                crossed[i] = true;
                result.traversal = state->link.traversal;
            }
        }
    }
    for(size_t i = 0; i < ids.size(); ++i)
    {
        const auto* state = crowd.get_state(ids[i]);
        result.crossed += crossed[i] ? 1 : 0;
        const math::vec2 flat(state->position.x - target.x, state->position.z - target.z);
        const bool is_near = math::length(flat) <= 3.0f && std::abs(state->position.y - target.y) < 0.3f;
        result.reached += is_near ? 1 : 0;
        if(!is_near)
        {
            result.elsewhere += "\n    " + describe_link_agent(*state);
        }
    }
    return result;
}

void test_followers_take_links()
{
    const math::vec3 on_ledge(3.5f, 1.0f, 3.5f);
    const math::vec3 below(10.0f, 0.0f, 3.5f);
    const math::vec3 ledge_target(4.0f, 1.0f, 5.0f);
    const math::vec3 floor_target(11.0f, 0.0f, 5.0f);

    const auto down = follow_pack_across(make_ledge_link(nav_link_traversal::drop, false), on_ledge, floor_target);
    check_eq(down.most_fields, size_t(1), "the six followers share one search");
    check_eq(down.crossed,
             down.followers,
             "every follower on the ledge takes the drop, not the way round by the steps");
    check(down.traversal == nav_link_traversal::drop, "the link they take is the drop");
    check_eq(down.reached, down.followers, "and every one reaches its target below" + down.elsewhere);

    const auto up = follow_pack_across(make_ledge_link(nav_link_traversal::drop, false), below, ledge_target);
    check_eq(up.most_fields, size_t(1), "followers below share one search");
    check_eq(up.crossed, size_t(0), "no follower goes up a drop that goes one way");
    check_eq(up.reached, up.followers, "every one walks up the steps to its target on the ledge" + up.elsewhere);

    const auto jump = follow_pack_across(make_ledge_link(nav_link_traversal::jump, true), below, ledge_target);
    check_eq(jump.most_fields, size_t(1), "followers below the jump share one search");
    check_eq(jump.crossed, jump.followers, "every follower below takes a link that goes both ways from its end");
    check(jump.traversal == nav_link_traversal::jump, "the link they take up is the jump");
    check_eq(jump.reached, jump.followers, "and every one reaches its target on the ledge" + jump.elsewhere);
}

void test_toggle_changes_the_mesh_in_place()
{
    auto world = make_link_world();
    build_link_tile(*world, nav_agent_type{}, make_gap_floors(), {make_gap_link(nav_link_traversal::jump)});
    const auto* tile = world->find_tile(0, {0, 0});
    require(tile != nullptr, "the tile is in the world");
    const uint8_t* data = tile->data.data();
    const size_t size = tile->data.size();
    const uint64_t revision = world->get_revision();

    world->set_link_enabled(gap_link_id, false);
    check(!world->is_link_enabled(gap_link_id), "the link reads as off");
    check(world->get_revision() != revision, "turning a link off changes the revision");
    tile = world->find_tile(0, {0, 0});
    check(tile != nullptr && tile->data.data() == data && tile->data.size() == size,
          "the tile is the same one: nothing was built again");
    nav_path path;
    check(!find_nav_path(*world, math::vec3(3.5f, 0.0f, 8.0f), math::vec3(12.5f, 0.0f, 8.0f), {}, path),
          "with the link off no path crosses the gap");
    const auto off = check_nav_reachable(*world, math::vec3(3.5f, 0.0f, 8.0f), math::vec3(12.5f, 0.0f, 8.0f));
    check(!off.is_reachable, "and the far floor is not reachable");

    const uint64_t off_revision = world->get_revision();
    world->set_link_enabled(gap_link_id, false);
    check(world->get_revision() == off_revision, "turning it off again changes nothing");

    world->set_link_enabled(gap_link_id, true);
    path = {};
    check(find_nav_path(*world, math::vec3(3.5f, 0.0f, 8.0f), math::vec3(12.5f, 0.0f, 8.0f), {}, path),
          "turned on again, a path crosses: " + path.reason);

    // A tile added while the link is off takes its state.
    world->set_link_enabled(gap_link_id, false);
    build_link_tile(*world, nav_agent_type{}, make_gap_floors(), {make_gap_link(nav_link_traversal::jump)});
    path = {};
    check(!find_nav_path(*world, math::vec3(3.5f, 0.0f, 8.0f), math::vec3(12.5f, 0.0f, 8.0f), {}, path),
          "a tile built while the link is off has it off");
}

/// The candidates of a build of @p sources whose traversal is @p traversal.
auto get_candidates(const nav_tile_output& output, nav_link_traversal traversal) -> std::vector<nav_link_candidate>
{
    std::vector<nav_link_candidate> found;
    if(output.stages)
    {
        for(const auto& candidate : output.stages->links)
        {
            if(candidate.traversal == traversal)
            {
                found.push_back(candidate);
            }
        }
    }
    return found;
}

void test_generated_drops()
{
    nav_agent_type agent;
    agent.generate_links = true;
    agent.max_drop = 2.5f;
    auto world = make_link_world(agent);
    const auto output = build_link_tile(*world, agent, make_ledge(2.0f), {}, true);
    const auto drops = get_candidates(output, nav_link_traversal::drop);
    const bool made = std::any_of(drops.begin(),
                                  drops.end(),
                                  [](const nav_link_candidate& candidate)
                                  {
                                      return candidate.is_made && candidate.start.y > 1.5f && candidate.end.y < 0.5f;
                                  });
    check(made, fmt::format("a 2 m ledge under a Max Drop of 2.5 m gets a drop ({} candidates)", drops.size()));
    check(output.stats.generated_link_count > 0, "the build counts the links it made");
    const auto down = check_nav_reachable(*world, math::vec3(4.0f, 2.0f, 8.0f), math::vec3(11.0f, 0.0f, 8.0f));
    const auto up = check_nav_reachable(*world, math::vec3(11.0f, 0.0f, 8.0f), math::vec3(4.0f, 2.0f, 8.0f));
    check(down.is_reachable, "the generated drop reaches the floor: " + down.reason);
    check(!up.is_reachable, "a generated drop goes one way");

    nav_agent_type short_drop = agent;
    short_drop.max_drop = 1.0f;
    auto short_world = make_link_world(short_drop);
    const auto rejected_output = build_link_tile(*short_world, short_drop, make_ledge(2.0f), {}, true);
    const auto rejected = get_candidates(rejected_output, nav_link_traversal::drop);
    const auto reason = std::find_if(rejected.begin(),
                                     rejected.end(),
                                     [](const nav_link_candidate& candidate)
                                     {
                                         return !candidate.is_made && candidate.reason.find("Max Drop") != std::string::npos;
                                     });
    check(reason != rejected.end(), "a ledge higher than Max Drop is rejected with a reason naming Max Drop");
    if(reason != rejected.end())
    {
        check(reason->reason.find("2.0 m below") != std::string::npos,
              "the reason says how far down the landing is: " + reason->reason);
    }
    check(std::none_of(rejected.begin(),
                       rejected.end(),
                       [](const nav_link_candidate& candidate)
                       {
                           return candidate.is_made;
                       }),
          "no drop is made past Max Drop");
}

void test_generated_jumps()
{
    nav_agent_type agent;
    agent.generate_links = true;
    agent.max_jump = 1.5f;
    auto world = make_link_world(agent);
    const auto output = build_link_tile(*world, agent, make_gap_floors(1.0f), {}, true);
    const auto jumps = get_candidates(output, nav_link_traversal::jump);
    check(std::any_of(jumps.begin(),
                      jumps.end(),
                      [](const nav_link_candidate& candidate)
                      {
                          return candidate.is_made;
                      }),
          fmt::format("a 1 m gap under a Max Jump of 1.5 m gets jumps ({} candidates)", jumps.size()));
    const auto across = check_nav_reachable(*world, math::vec3(3.5f, 0.0f, 8.0f), math::vec3(11.5f, 0.0f, 8.0f));
    check(across.is_reachable, "the generated jumps join the floors: " + across.reason);

    auto wide_world = make_link_world(agent);
    const auto wide_output = build_link_tile(*wide_world, agent, make_gap_floors(3.0f), {}, true);
    const auto wide = get_candidates(wide_output, nav_link_traversal::jump);
    const auto reason = std::find_if(wide.begin(),
                                     wide.end(),
                                     [](const nav_link_candidate& candidate)
                                     {
                                         return !candidate.is_made && candidate.reason.find("Max Jump") != std::string::npos;
                                     });
    check(reason != wide.end(),
          fmt::format("a gap wider than Max Jump is rejected with a reason naming Max Jump ({} candidates)", wide.size()));
    check(std::none_of(wide.begin(),
                       wide.end(),
                       [](const nav_link_candidate& candidate)
                       {
                           return candidate.is_made;
                       }),
          "no jump is made past Max Jump");
}

void test_no_links_without_generate_links()
{
    nav_agent_type agent;
    auto world = make_link_world(agent);
    const auto output = build_link_tile(*world, agent, make_ledge(1.0f), {}, true);
    check(output.stages && output.stages->links.empty(), "with Generate Links off the build tries no link");
    check(output.stats.generated_link_count == 0, "and makes none");
}

/// What an agent following a target across the gap's jump did when the target went away while it crossed.
struct lost_target_crossing
{
    bool lost_while_crossing = false;
    bool kept_link = true;
    bool landed = false;
    nav_agent_status after = nav_agent_status::waiting;
    std::string state;
};

auto lose_target_on_link() -> lost_target_crossing
{
    auto world = make_link_world();
    build_link_tile(*world, nav_agent_type{}, make_gap_floors(), {make_gap_link(nav_link_traversal::jump)});
    nav_crowd crowd;
    const auto id = crowd.add(math::vec3(3.5f, 0.0f, 8.0f), nav_agent_params{});
    constexpr uint64_t key = 5;
    crowd.follow(id, key, 1.0f);
    lost_target_crossing result;
    for(float elapsed = 0.0f; elapsed < 20.0f && !result.landed; elapsed += link_dt)
    {
        // The target is given until the agent has started across the jump, then never again.
        if(!result.lost_while_crossing)
        {
            crowd.set_target(key, math::vec3(12.5f, 0.0f, 8.0f));
        }
        crowd.step(*world, link_dt, {});
        const auto* state = crowd.get_state(id);
        if(!result.lost_while_crossing)
        {
            result.lost_while_crossing = state->link.phase == nav_link_phase::crossing && state->link.progress > 0.0f;
            continue;
        }
        if(state->is_on_link())
        {
            result.kept_link = result.kept_link && state->status == nav_agent_status::on_link;
            continue;
        }
        result.landed = true;
        result.after = state->status;
    }
    result.state = describe_link_agent(*crowd.get_state(id));
    return result;
}

void test_link_outlasts_a_lost_target()
{
    const auto result = lose_target_on_link();
    check(result.lost_while_crossing, "the follower was crossing the jump when its target went away: " + result.state);
    check(result.kept_link, "its status stays on_link while its link phase says it crosses");
    check(result.landed, "it lands across the gap: " + result.state);
    check(result.after == nav_agent_status::idle, "and stands idle once it lands: " + result.state);
}

void run_navigation_links_suite(rtti::context& ctx)
{
    (void)ctx;
    install_nav_library_hooks();
    RUN_CASE(test_link_joins_two_floors());
    RUN_CASE(test_agents_cross_each_traversal());
    RUN_CASE(test_custom_link_waits_for_its_script());
    RUN_CASE(test_instant_links_land_standing());
    RUN_CASE(test_link_progress_follows_the_crossing());
    RUN_CASE(test_link_ahead_is_named_before_it_is_taken());
    RUN_CASE(test_one_way_drop_counts_in_reachability());
    RUN_CASE(test_followers_take_links());
    RUN_CASE(test_link_outlasts_a_lost_target());
    RUN_CASE(test_toggle_changes_the_mesh_in_place());
    RUN_CASE(test_generated_drops());
    RUN_CASE(test_generated_jumps());
    RUN_CASE(test_no_links_without_generate_links());
}

} // namespace

REGISTER_TEST_SUITE("navigation links", run_navigation_links_suite)
