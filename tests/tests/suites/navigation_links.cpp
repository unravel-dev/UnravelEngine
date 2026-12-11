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
 *   - a one-way drop joins the upper floor to the lower and not back: reachability, the islands and the path agree;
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
            if(state->link.is_waiting)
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
    check(state->status == nav_agent_status::on_link && state->link.is_waiting,
          "without complete_link it waits at the start for good: " + describe_link_agent(*state));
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
        if(state->status == nav_agent_status::on_link && state->link.is_waiting)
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

void run_navigation_links_suite(rtti::context& ctx)
{
    (void)ctx;
    install_nav_library_hooks();
    RUN_CASE(test_link_joins_two_floors());
    RUN_CASE(test_agents_cross_each_traversal());
    RUN_CASE(test_custom_link_waits_for_its_script());
    RUN_CASE(test_instant_links_land_standing());
    RUN_CASE(test_one_way_drop_counts_in_reachability());
    RUN_CASE(test_toggle_changes_the_mesh_in_place());
    RUN_CASE(test_generated_drops());
    RUN_CASE(test_generated_jumps());
    RUN_CASE(test_no_links_without_generate_links());
}

} // namespace

REGISTER_TEST_SUITE("navigation links", run_navigation_links_suite)
