#include "script_glue_common.h"
#include "script_bindings.h"

#include "../script_interop.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/navigation/ecs/components/nav_agent_component.h>
#include <engine/navigation/ecs/components/nav_link_component.h>
#include <engine/navigation/ecs/components/nav_build_around_component.h>
#include <engine/navigation/ecs/components/nav_obstacle_component.h>
#include <engine/navigation/ecs/systems/nav_system.h>
#include <engine/navigation/nav_obstacles.h>
#include <engine/navigation/ecs/systems/nav_agent_system.h>
#include <engine/navigation/nav_query.h>
#include <engine/navigation/nav_world.h>
#include <engine/physics/ecs/components/character_controller_component.h>

#include <algorithm>

namespace unravel
{
namespace
{

using managed_vector3 = dotnetpp_backend::managed_interface::vector3;
using managed_nav_link_state = dotnetpp_backend::managed_interface::nav_link_state;
using managed_nav_link_ahead = dotnetpp_backend::managed_interface::nav_link_ahead;

auto to_managed_vector3(const math::vec3& value) -> managed_vector3
{
    return {value.x, value.y, value.z};
}

/// The crowd scripts drive; null before the engine made it.
auto find_script_agent_system() -> nav_agent_system*
{
    auto& ctx = engine::context();
    return ctx.has<nav_agent_system>() ? &ctx.get_cached<nav_agent_system>() : nullptr;
}

/// The crowd member of the Nav Agent of @p id, made now when it has none; invalid without one.
auto find_script_agent(entt::entity id) -> nav_agent_id
{
    auto* system = find_script_agent_system();
    if(system == nullptr || safe_get_component<nav_agent_component>(id) == nullptr)
    {
        return {};
    }
    return system->ensure_agent(resolve_script_entity(id));
}

/// The crowd state of the Nav Agent of @p id; null outside play.
auto find_script_agent_state(entt::entity id) -> const nav_agent_state*
{
    auto* system = find_script_agent_system();
    auto* agent = safe_get_component<nav_agent_component>(id);
    if(system == nullptr || agent == nullptr)
    {
        return nullptr;
    }
    return system->get_crowd().get_state(agent->get_crowd_id());
}

/// Whether a point of @p filter's mesh lies within NAV_REACH_DISTANCE of @p point.
auto has_script_ground_near(const math::vec3& point, const nav_query_filter& filter) -> bool
{
    auto& ctx = engine::context();
    if(!ctx.has<nav_world>())
    {
        return false;
    }
    return sample_nav_position(ctx.get_cached<nav_world>(), point, NAV_REACH_DISTANCE, filter).has_value();
}

/// Gives @p filter the excluded areas and the NAV_MAX_AREAS costs of a script's NavFilter; its agent type stays.
void fill_script_filter(nav_query_filter& filter, uint32_t excluded_areas, const float* costs)
{
    filter.excluded_areas = excluded_areas;
    if(costs != nullptr)
    {
        std::copy_n(costs, NAV_MAX_AREAS, filter.costs.begin());
    }
}

//------------------------------
// Nav Agent Component: settings
//------------------------------

auto internal_m2n_nav_agent_get_agent_type(entt::entity id) -> int
{
    auto* agent = safe_get_component<nav_agent_component>(id);
    return agent != nullptr ? int(agent->agent_type.index) : 0;
}

void internal_m2n_nav_agent_set_agent_type(entt::entity id, int value)
{
    if(auto* agent = safe_get_component<nav_agent_component>(id))
    {
        agent->agent_type.index = uint32_t(std::max(value, 0));
    }
}

#define NAV_AGENT_FLOAT_PROPERTY(field)                                                                                \
    auto internal_m2n_nav_agent_get_##field(entt::entity id) -> float                                                  \
    {                                                                                                                  \
        auto* agent = safe_get_component<nav_agent_component>(id);                                                     \
        return agent != nullptr ? agent->field : 0.0f;                                                                 \
    }                                                                                                                  \
    void internal_m2n_nav_agent_set_##field(entt::entity id, float value)                                              \
    {                                                                                                                  \
        if(auto* agent = safe_get_component<nav_agent_component>(id))                                                  \
        {                                                                                                              \
            agent->field = std::max(value, 0.0f);                                                                      \
        }                                                                                                              \
    }

NAV_AGENT_FLOAT_PROPERTY(radius)
NAV_AGENT_FLOAT_PROPERTY(speed)
NAV_AGENT_FLOAT_PROPERTY(acceleration)
NAV_AGENT_FLOAT_PROPERTY(turn_speed)
NAV_AGENT_FLOAT_PROPERTY(stop_distance)

#undef NAV_AGENT_FLOAT_PROPERTY

auto internal_m2n_nav_agent_get_moved_by(entt::entity id) -> int
{
    auto* agent = safe_get_component<nav_agent_component>(id);
    return agent != nullptr ? int(agent->moved_by) : 0;
}

void internal_m2n_nav_agent_set_moved_by(entt::entity id, int value)
{
    if(auto* agent = safe_get_component<nav_agent_component>(id))
    {
        agent->moved_by = nav_moved_by(std::clamp(value, 0, int(nav_moved_by::script)));
    }
}

auto internal_m2n_nav_agent_get_avoidance(entt::entity id) -> bool
{
    auto* agent = safe_get_component<nav_agent_component>(id);
    return agent != nullptr && agent->avoidance;
}

void internal_m2n_nav_agent_set_avoidance(entt::entity id, bool value)
{
    if(auto* agent = safe_get_component<nav_agent_component>(id))
    {
        agent->avoidance = value;
    }
}

auto internal_m2n_nav_agent_get_priority(entt::entity id) -> int
{
    auto* agent = safe_get_component<nav_agent_component>(id);
    return agent != nullptr ? int(agent->priority) : 0;
}

void internal_m2n_nav_agent_set_priority(entt::entity id, int value)
{
    if(auto* agent = safe_get_component<nav_agent_component>(id))
    {
        agent->priority = nav_agent_priority(std::clamp(value, 0, int(nav_agent_priority::highest)));
    }
}

auto internal_m2n_nav_agent_get_can_be_pushed(entt::entity id) -> bool
{
    auto* agent = safe_get_component<nav_agent_component>(id);
    return agent != nullptr && agent->can_be_pushed;
}

void internal_m2n_nav_agent_set_can_be_pushed(entt::entity id, bool value)
{
    if(auto* agent = safe_get_component<nav_agent_component>(id))
    {
        agent->can_be_pushed = value;
    }
}

//------------------------------
// Nav Agent Component: the walk
//------------------------------

auto internal_m2n_nav_agent_set_destination(entt::entity id, const math::vec3& point) -> bool
{
    const nav_agent_id agent = find_script_agent(id);
    auto* system = find_script_agent_system();
    if(!agent.is_valid() || system == nullptr)
    {
        return false;
    }
    const auto* params = system->get_crowd().get_params(agent);
    if(params == nullptr || !has_script_ground_near(point, params->filter))
    {
        return false;
    }
    system->get_crowd().set_destination(agent, point);
    return true;
}

void internal_m2n_nav_agent_follow(entt::entity id, entt::entity target, float stop_distance)
{
    const nav_agent_id agent = find_script_agent(id);
    auto* system = find_script_agent_system();
    if(!agent.is_valid() || system == nullptr)
    {
        return;
    }
    if(!resolve_script_entity(target))
    {
        raise_invalid_entity_exception();
        return;
    }
    system->get_crowd().follow(agent, nav_agent_system::get_follow_key(target), stop_distance);
}

void internal_m2n_nav_agent_stop(entt::entity id)
{
    const nav_agent_id agent = find_script_agent(id);
    if(auto* system = find_script_agent_system(); system != nullptr && agent.is_valid())
    {
        system->get_crowd().stop(agent);
    }
}

auto internal_m2n_nav_agent_warp(entt::entity id, const math::vec3& point) -> bool
{
    const nav_agent_id agent = find_script_agent(id);
    auto* system = find_script_agent_system();
    if(!agent.is_valid() || system == nullptr)
    {
        return false;
    }
    const auto* params = system->get_crowd().get_params(agent);
    if(params == nullptr || !has_script_ground_near(point, params->filter))
    {
        return false;
    }
    system->get_crowd().warp(agent, point);
    // The entity goes there now, so scripts after this one see it moved; a character controller is teleported too, or
    // the agent would follow it back.
    if(auto e = resolve_script_entity(id))
    {
        if(auto* controller = e.try_get<character_controller_component>())
        {
            controller->warp(point);
        }
        if(auto* transform = e.try_get<transform_component>())
        {
            transform->set_position_global(point);
        }
    }
    return true;
}

void internal_m2n_nav_agent_push(entt::entity id, const math::vec3& displacement)
{
    const nav_agent_id agent = find_script_agent(id);
    if(auto* system = find_script_agent_system(); system != nullptr && agent.is_valid())
    {
        system->get_crowd().push(agent, displacement);
    }
}

void internal_m2n_nav_agent_set_filter(entt::entity id, uint32_t excluded_areas, const float* costs)
{
    const nav_agent_id agent = find_script_agent(id);
    auto* system = find_script_agent_system();
    if(!agent.is_valid() || system == nullptr)
    {
        return;
    }
    if(const auto* current = system->get_crowd().get_params(agent))
    {
        nav_agent_params params = *current;
        fill_script_filter(params.filter, excluded_areas, costs);
        system->get_crowd().set_params(agent, params);
    }
}

//------------------------------
// Nav Agent Component: state
//------------------------------

auto internal_m2n_nav_agent_get_status(entt::entity id) -> int
{
    const auto* state = find_script_agent_state(id);
    return state != nullptr ? int(state->status) : int(nav_agent_status::idle);
}

auto internal_m2n_nav_agent_get_path_status(entt::entity id) -> int
{
    const auto* state = find_script_agent_state(id);
    return state != nullptr ? int(state->path_status) : int(nav_path_status::complete);
}

auto internal_m2n_nav_agent_get_reason(entt::entity id) -> std::string
{
    const auto* state = find_script_agent_state(id);
    return state != nullptr ? state->reason : std::string();
}

auto internal_m2n_nav_agent_get_walk(entt::entity id) -> uint32_t
{
    const auto* state = find_script_agent_state(id);
    return state != nullptr ? state->walk : 0;
}

auto internal_m2n_nav_agent_get_has_destination(entt::entity id) -> bool
{
    const auto* state = find_script_agent_state(id);
    return state != nullptr && state->has_destination;
}

auto internal_m2n_nav_agent_get_remaining_distance(entt::entity id) -> float
{
    const auto* state = find_script_agent_state(id);
    return state != nullptr ? state->remaining_distance : 0.0f;
}

auto internal_m2n_nav_agent_get_stuck_seconds(entt::entity id) -> float
{
    const auto* state = find_script_agent_state(id);
    return state != nullptr ? state->stuck_seconds : 0.0f;
}

auto internal_m2n_nav_agent_get_velocity(entt::entity id) -> math::vec3
{
    const auto* state = find_script_agent_state(id);
    return state != nullptr ? state->velocity : math::vec3(0.0f);
}

auto internal_m2n_nav_agent_get_desired_velocity(entt::entity id) -> math::vec3
{
    const auto* state = find_script_agent_state(id);
    return state != nullptr ? state->desired_velocity : math::vec3(0.0f);
}

auto internal_m2n_nav_agent_get_next_corner(entt::entity id) -> math::vec3
{
    if(const auto* state = find_script_agent_state(id))
    {
        return state->next_corner;
    }
    auto e = resolve_script_entity(id);
    const auto* transform = e ? e.try_get<transform_component>() : nullptr;
    return transform != nullptr ? transform->get_position_global() : math::vec3(0.0f);
}

auto internal_m2n_nav_agent_get_destination(entt::entity id) -> math::vec3
{
    const auto* state = find_script_agent_state(id);
    return state != nullptr ? state->destination : math::vec3(0.0f);
}

auto internal_m2n_nav_agent_copy_corners(entt::entity id, managed_vector3* corners, int capacity) -> int
{
    auto* system = find_script_agent_system();
    auto* agent = safe_get_component<nav_agent_component>(id);
    if(system == nullptr || agent == nullptr || corners == nullptr || capacity <= 0)
    {
        return 0;
    }
    std::vector<math::vec3> found;
    system->get_crowd().get_corners(agent->get_crowd_id(), found);
    const int count = std::min(capacity, int(found.size()));
    for(int i = 0; i < count; ++i)
    {
        corners[i] = {found[size_t(i)].x, found[size_t(i)].y, found[size_t(i)].z};
    }
    return count;
}

//------------------------------
// Nav Group
//------------------------------

auto internal_m2n_nav_group_create(int agent_type, int capacity) -> uint32_t
{
    auto* system = find_script_agent_system();
    if(system == nullptr)
    {
        return 0;
    }
    nav_agent_params params;
    params.filter.agent_type = uint32_t(std::max(agent_type, 0));
    return system->create_group(params, uint32_t(std::clamp(capacity, 0, 1 << 20)));
}

void internal_m2n_nav_group_destroy(uint32_t group)
{
    if(auto* system = find_script_agent_system())
    {
        system->destroy_group(group);
    }
}

auto internal_m2n_nav_group_add(uint32_t group, const math::vec3& position) -> int
{
    auto* system = find_script_agent_system();
    return system != nullptr ? system->add_group_member(group, position) : -1;
}

void internal_m2n_nav_group_remove(uint32_t group, int member)
{
    if(auto* system = find_script_agent_system())
    {
        system->remove_group_member(group, member);
    }
}

auto internal_m2n_nav_group_get_count(uint32_t group) -> int
{
    auto* system = find_script_agent_system();
    const nav_group* item = system != nullptr ? system->find_group(group) : nullptr;
    return item != nullptr ? int(item->count) : 0;
}

auto internal_m2n_nav_group_is_alive(uint32_t group, int member) -> bool
{
    auto* system = find_script_agent_system();
    return system != nullptr && system->get_group_member(group, member).is_valid();
}

/// The group's walk settings, read and written as a whole.
void internal_m2n_nav_group_set_params(uint32_t group,
                                       float radius,
                                       float speed,
                                       float acceleration,
                                       float stop_distance,
                                       bool avoidance,
                                       int priority,
                                       bool can_be_pushed)
{
    auto* system = find_script_agent_system();
    const nav_group* item = system != nullptr ? system->find_group(group) : nullptr;
    if(item == nullptr)
    {
        return;
    }
    nav_agent_params params = item->params;
    params.radius = std::max(radius, 0.01f);
    params.speed = std::max(speed, 0.0f);
    params.acceleration = std::max(acceleration, 0.0f);
    params.stop_distance = std::max(stop_distance, 0.0f);
    params.avoidance = avoidance;
    params.priority = nav_agent_priority(std::clamp(priority, 0, int(nav_agent_priority::highest)));
    params.can_be_pushed = can_be_pushed;
    system->set_group_params(group, params);
}

void internal_m2n_nav_group_set_filter(uint32_t group, uint32_t excluded_areas, const float* costs)
{
    auto* system = find_script_agent_system();
    const nav_group* item = system != nullptr ? system->find_group(group) : nullptr;
    if(item == nullptr)
    {
        return;
    }
    nav_agent_params params = item->params;
    fill_script_filter(params.filter, excluded_areas, costs);
    system->set_group_params(group, params);
}

/// Runs @p fn on the crowd member of @p member of @p group, or on every member for a member of -1.
template<typename Fn>
void for_script_group_members(uint32_t group, int member, Fn&& fn)
{
    auto* system = find_script_agent_system();
    const nav_group* item = system != nullptr ? system->find_group(group) : nullptr;
    if(item == nullptr)
    {
        return;
    }
    if(member >= 0)
    {
        const nav_agent_id id = system->get_group_member(group, member);
        if(id.is_valid())
        {
            fn(system->get_crowd(), id);
        }
        return;
    }
    for(const nav_agent_id id : item->members)
    {
        if(id.is_valid())
        {
            fn(system->get_crowd(), id);
        }
    }
}

auto internal_m2n_nav_group_set_destination(uint32_t group, int member, const math::vec3& point) -> bool
{
    auto* system = find_script_agent_system();
    const nav_group* item = system != nullptr ? system->find_group(group) : nullptr;
    if(item == nullptr || !has_script_ground_near(point, item->params.filter))
    {
        return false;
    }
    for_script_group_members(group,
                             member,
                             [&](nav_crowd& crowd, nav_agent_id id)
                             {
                                 crowd.set_destination(id, point);
                             });
    return true;
}

void internal_m2n_nav_group_follow(uint32_t group, int member, entt::entity target, float stop_distance)
{
    if(!resolve_script_entity(target))
    {
        raise_invalid_entity_exception();
        return;
    }
    const uint64_t key = nav_agent_system::get_follow_key(target);
    for_script_group_members(group,
                             member,
                             [&](nav_crowd& crowd, nav_agent_id id)
                             {
                                 crowd.follow(id, key, stop_distance);
                             });
}

void internal_m2n_nav_group_stop(uint32_t group, int member)
{
    for_script_group_members(group,
                             member,
                             [](nav_crowd& crowd, nav_agent_id id)
                             {
                                 crowd.stop(id);
                             });
}

auto internal_m2n_nav_group_warp(uint32_t group, int member, const math::vec3& point) -> bool
{
    auto* system = find_script_agent_system();
    const nav_group* item = system != nullptr ? system->find_group(group) : nullptr;
    if(item == nullptr || !has_script_ground_near(point, item->params.filter))
    {
        return false;
    }
    for_script_group_members(group,
                             member,
                             [&](nav_crowd& crowd, nav_agent_id id)
                             {
                                 crowd.warp(id, point);
                             });
    return true;
}

void internal_m2n_nav_group_push(uint32_t group, int member, const math::vec3& displacement)
{
    for_script_group_members(group,
                             member,
                             [&](nav_crowd& crowd, nav_agent_id id)
                             {
                                 crowd.push(id, displacement);
                             });
}

auto internal_m2n_nav_group_get_status(uint32_t group, int member) -> int
{
    auto* system = find_script_agent_system();
    if(system == nullptr)
    {
        return int(nav_agent_status::idle);
    }
    const auto* state = system->get_crowd().get_state(system->get_group_member(group, member));
    return state != nullptr ? int(state->status) : int(nav_agent_status::idle);
}

auto internal_m2n_nav_group_get_position(uint32_t group, int member) -> math::vec3
{
    auto* system = find_script_agent_system();
    if(system == nullptr)
    {
        return math::vec3(0.0f);
    }
    const auto* state = system->get_crowd().get_state(system->get_group_member(group, member));
    return state != nullptr ? state->position : math::vec3(0.0f);
}

/// Calls @p write with each member number of @p group below @p capacity that is in use, and the member's state;
/// numbers not in use are skipped. Returns the highest member number in use plus one, up to @p capacity.
template<typename Fn>
auto for_script_group_states(uint32_t group, int capacity, Fn&& write) -> int
{
    auto* system = find_script_agent_system();
    const nav_group* item = system != nullptr ? system->find_group(group) : nullptr;
    if(item == nullptr || capacity <= 0)
    {
        return 0;
    }
    const int count = std::min(capacity, int(item->members.size()));
    int used = 0;
    for(int member = 0; member < count; ++member)
    {
        const auto* state = system->get_crowd().get_state(item->members[size_t(member)]);
        if(state == nullptr)
        {
            continue;
        }
        write(member, *state);
        used = member + 1;
    }
    return used;
}

auto internal_m2n_nav_group_copy_positions(uint32_t group, managed_vector3* out, int capacity) -> int
{
    if(out == nullptr)
    {
        return 0;
    }
    return for_script_group_states(group,
                                   capacity,
                                   [&](int member, const nav_agent_state& state)
                                   {
                                       out[member] = to_managed_vector3(state.position);
                                   });
}

auto internal_m2n_nav_group_copy_velocities(uint32_t group, managed_vector3* out, int capacity) -> int
{
    if(out == nullptr)
    {
        return 0;
    }
    return for_script_group_states(group,
                                   capacity,
                                   [&](int member, const nav_agent_state& state)
                                   {
                                       out[member] = to_managed_vector3(state.velocity);
                                   });
}

/// Where the agent of @p state is in crossing a link, as scripts read it: phase None when it is on no link.
auto to_managed_link_state(const nav_agent_state& state) -> managed_nav_link_state
{
    managed_nav_link_state out{};
    if(state.status != nav_agent_status::on_link)
    {
        return out;
    }
    out.phase = int32_t(state.link.phase);
    out.traversal = int32_t(state.link.traversal);
    out.progress = state.link.progress;
    out.duration = state.link.duration;
    out.start = to_managed_vector3(state.link.start);
    out.end = to_managed_vector3(state.link.end);
    return out;
}

void internal_m2n_nav_group_get_link_state(uint32_t group, int member, managed_nav_link_state* out)
{
    if(out == nullptr)
    {
        return;
    }
    *out = {};
    auto* system = find_script_agent_system();
    if(system == nullptr)
    {
        return;
    }
    if(const auto* state = system->get_crowd().get_state(system->get_group_member(group, member)))
    {
        *out = to_managed_link_state(*state);
    }
}

auto internal_m2n_nav_group_copy_link_states(uint32_t group, managed_nav_link_state* out, int capacity) -> int
{
    if(out == nullptr)
    {
        return 0;
    }
    return for_script_group_states(group,
                                   capacity,
                                   [&](int member, const nav_agent_state& state)
                                   {
                                       out[member] = to_managed_link_state(state);
                                   });
}

auto internal_m2n_nav_group_complete_link(uint32_t group, int member) -> bool
{
    auto* system = find_script_agent_system();
    return system != nullptr && system->get_crowd().complete_link(system->get_group_member(group, member));
}

// --- links on the agent's way ----------------------------------------------------------------------------------------

/// The link the Nav Agent of @p id crosses; null while it is on none.
auto find_script_agent_link(entt::entity id) -> const nav_agent_link*
{
    const auto* state = find_script_agent_state(id);
    return state != nullptr && state->status == nav_agent_status::on_link ? &state->link : nullptr;
}

/// The entity of the Nav Link of @p link_id in the scene of @p agent; null for 0, a link Generate Links made.
auto find_script_link_entity(entt::entity agent, uint32_t link_id) -> entt::entity
{
    auto e = resolve_script_entity(agent);
    if(link_id == 0 || !e)
    {
        return entt::entity(0);
    }
    auto& registry = *e.registry();
    for(const auto entity : registry.view<nav_link_component>())
    {
        if(get_nav_link_id(entt::const_handle(registry, entity)) == link_id)
        {
            return entity;
        }
    }
    return entt::entity(0);
}

auto internal_m2n_nav_agent_get_link_traversal(entt::entity id) -> int
{
    const auto* state = find_script_agent_state(id);
    return state != nullptr && state->status == nav_agent_status::on_link ? int(state->link.traversal) : 0;
}

auto internal_m2n_nav_agent_get_link_start(entt::entity id) -> math::vec3
{
    const auto* state = find_script_agent_state(id);
    return state != nullptr && state->status == nav_agent_status::on_link ? state->link.start : math::vec3(0.0f);
}

auto internal_m2n_nav_agent_get_link_end(entt::entity id) -> math::vec3
{
    const auto* state = find_script_agent_state(id);
    return state != nullptr && state->status == nav_agent_status::on_link ? state->link.end : math::vec3(0.0f);
}

auto internal_m2n_nav_agent_is_waiting_at_link(entt::entity id) -> bool
{
    const auto* link = find_script_agent_link(id);
    return link != nullptr && link->phase == nav_link_phase::waiting;
}

auto internal_m2n_nav_agent_get_link_phase(entt::entity id) -> int
{
    const auto* link = find_script_agent_link(id);
    return int(link != nullptr ? link->phase : nav_link_phase::none);
}

auto internal_m2n_nav_agent_get_link_progress(entt::entity id) -> float
{
    const auto* link = find_script_agent_link(id);
    return link != nullptr ? link->progress : 0.0f;
}

auto internal_m2n_nav_agent_get_link_duration(entt::entity id) -> float
{
    const auto* link = find_script_agent_link(id);
    return link != nullptr ? link->duration : 0.0f;
}

auto internal_m2n_nav_agent_get_link_entity(entt::entity id) -> entt::entity
{
    const auto* link = find_script_agent_link(id);
    return link != nullptr ? find_script_link_entity(id, link->id) : entt::entity(0);
}

auto internal_m2n_nav_agent_get_link_ahead(entt::entity id, managed_nav_link_ahead* out) -> bool
{
    const auto* state = find_script_agent_state(id);
    if(out == nullptr || state == nullptr || !state->has_link_ahead)
    {
        return false;
    }
    const nav_agent_link& ahead = state->link_ahead;
    out->traversal = int32_t(ahead.traversal);
    out->start = to_managed_vector3(ahead.start);
    out->end = to_managed_vector3(ahead.end);
    out->distance = state->link_ahead_distance;
    out->link = find_script_link_entity(id, ahead.id);
    return true;
}

auto internal_m2n_nav_agent_complete_link(entt::entity id) -> bool
{
    const nav_agent_id agent = find_script_agent(id);
    auto* system = find_script_agent_system();
    return system != nullptr && agent.is_valid() && system->get_crowd().complete_link(agent);
}

// --- links -----------------------------------------------------------------------------------------------------------

#define NAV_LINK_PROPERTY(field, type, fallback, store)                                                                \
    auto internal_m2n_nav_link_get_##field(entt::entity id) -> type                                                    \
    {                                                                                                                  \
        const auto* link = safe_get_component<nav_link_component>(id);                                                 \
        return link != nullptr ? type(link->field) : fallback;                                                         \
    }                                                                                                                  \
    void internal_m2n_nav_link_set_##field(entt::entity id, type value)                                                \
    {                                                                                                                  \
        if(auto* link = safe_get_component<nav_link_component>(id))                                                    \
        {                                                                                                              \
            link->field = store;                                                                                       \
        }                                                                                                              \
    }

NAV_LINK_PROPERTY(width, float, 0.0f, std::max(value, 0.0f))
NAV_LINK_PROPERTY(two_way, bool, false, value)
NAV_LINK_PROPERTY(enabled, bool, false, value)

#undef NAV_LINK_PROPERTY

auto internal_m2n_nav_link_get_start(entt::entity id) -> math::vec3
{
    const auto* link = safe_get_component<nav_link_component>(id);
    return link != nullptr ? link->start : math::vec3(0.0f);
}

void internal_m2n_nav_link_set_start(entt::entity id, const math::vec3& value)
{
    if(auto* link = safe_get_component<nav_link_component>(id))
    {
        link->start = value;
    }
}

auto internal_m2n_nav_link_get_end(entt::entity id) -> math::vec3
{
    const auto* link = safe_get_component<nav_link_component>(id);
    return link != nullptr ? link->end : math::vec3(0.0f);
}

void internal_m2n_nav_link_set_end(entt::entity id, const math::vec3& value)
{
    if(auto* link = safe_get_component<nav_link_component>(id))
    {
        link->end = value;
    }
}

auto internal_m2n_nav_link_get_traversal(entt::entity id) -> int
{
    const auto* link = safe_get_component<nav_link_component>(id);
    return link != nullptr ? int(link->traversal) : 0;
}

void internal_m2n_nav_link_set_traversal(entt::entity id, int value)
{
    if(auto* link = safe_get_component<nav_link_component>(id))
    {
        link->traversal = nav_link_traversal(std::clamp(value, 0, int(nav_link_traversal::custom)));
    }
}

auto internal_m2n_nav_link_get_area(entt::entity id) -> int
{
    const auto* link = safe_get_component<nav_link_component>(id);
    return link != nullptr ? int(link->area.index) : 0;
}

void internal_m2n_nav_link_set_area(entt::entity id, int value)
{
    if(auto* link = safe_get_component<nav_link_component>(id))
    {
        link->area.index = uint8_t(std::clamp(value, 0, int(NAV_MAX_AREAS) - 1));
    }
}

// --- obstacles -------------------------------------------------------------------------------------------------------

auto internal_m2n_nav_obstacle_get_shape(entt::entity id) -> int
{
    const auto* obstacle = safe_get_component<nav_obstacle_component>(id);
    return obstacle != nullptr ? int(obstacle->shape) : 0;
}

void internal_m2n_nav_obstacle_set_shape(entt::entity id, int value)
{
    if(auto* obstacle = safe_get_component<nav_obstacle_component>(id))
    {
        obstacle->shape = nav_obstacle_shape(std::clamp(value, 0, int(nav_obstacle_shape::cylinder)));
    }
}

auto internal_m2n_nav_obstacle_get_center(entt::entity id) -> math::vec3
{
    const auto* obstacle = safe_get_component<nav_obstacle_component>(id);
    return obstacle != nullptr ? obstacle->center : math::vec3(0.0f);
}

void internal_m2n_nav_obstacle_set_center(entt::entity id, const math::vec3& value)
{
    if(auto* obstacle = safe_get_component<nav_obstacle_component>(id))
    {
        obstacle->center = value;
    }
}

auto internal_m2n_nav_obstacle_get_size(entt::entity id) -> math::vec3
{
    const auto* obstacle = safe_get_component<nav_obstacle_component>(id);
    return obstacle != nullptr ? obstacle->size : math::vec3(0.0f);
}

void internal_m2n_nav_obstacle_set_size(entt::entity id, const math::vec3& value)
{
    if(auto* obstacle = safe_get_component<nav_obstacle_component>(id))
    {
        obstacle->size = math::max(value, math::vec3(0.01f));
    }
}

auto internal_m2n_nav_obstacle_get_carve_when_still(entt::entity id) -> bool
{
    const auto* obstacle = safe_get_component<nav_obstacle_component>(id);
    return obstacle != nullptr && obstacle->carve_when_still;
}

void internal_m2n_nav_obstacle_set_carve_when_still(entt::entity id, bool value)
{
    if(auto* obstacle = safe_get_component<nav_obstacle_component>(id))
    {
        obstacle->carve_when_still = value;
    }
}

auto internal_m2n_nav_obstacle_get_still_time(entt::entity id) -> float
{
    const auto* obstacle = safe_get_component<nav_obstacle_component>(id);
    return obstacle != nullptr ? obstacle->still_time : 0.0f;
}

void internal_m2n_nav_obstacle_set_still_time(entt::entity id, float value)
{
    if(auto* obstacle = safe_get_component<nav_obstacle_component>(id))
    {
        obstacle->still_time = std::max(value, 0.0f);
    }
}

auto internal_m2n_nav_obstacle_is_carved(entt::entity id) -> bool
{
    auto& ctx = engine::context();
    auto e = resolve_script_entity(id);
    if(!ctx.has<nav_system>() || !e || !e.all_of<nav_obstacle_component, transform_component>())
    {
        return false;
    }
    return ctx.get_cached<nav_system>().get_runtime().is_obstacle_carved(get_nav_obstacle_marks(e).id);
}

// --- build around ----------------------------------------------------------------------------------------------------

auto internal_m2n_nav_build_around_get_build_radius(entt::entity id) -> float
{
    const auto* around = safe_get_component<nav_build_around_component>(id);
    return around != nullptr ? around->build_radius : 0.0f;
}

void internal_m2n_nav_build_around_set_build_radius(entt::entity id, float value)
{
    if(auto* around = safe_get_component<nav_build_around_component>(id))
    {
        around->build_radius = std::max(value, 0.0f);
    }
}

auto internal_m2n_nav_build_around_get_drop_radius(entt::entity id) -> float
{
    const auto* around = safe_get_component<nav_build_around_component>(id);
    return around != nullptr ? around->drop_radius : 0.0f;
}

void internal_m2n_nav_build_around_set_drop_radius(entt::entity id, float value)
{
    if(auto* around = safe_get_component<nav_build_around_component>(id))
    {
        around->drop_radius = std::max(value, 0.0f);
    }
}

} // namespace

void register_nav_agent_script_bindings()
{
    APPLOG_TRACE("{}", __func__);

    {
        auto reg = dotnet::internal_call_registry("Unravel.Core.NavObstacleComponent");
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_obstacle_get_shape);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_obstacle_set_shape);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_obstacle_get_center);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_obstacle_set_center);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_obstacle_get_size);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_obstacle_set_size);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_obstacle_get_carve_when_still);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_obstacle_set_carve_when_still);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_obstacle_get_still_time);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_obstacle_set_still_time);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_obstacle_is_carved);
    }

    {
        auto reg = dotnet::internal_call_registry("Unravel.Core.NavBuildAroundComponent");
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_build_around_get_build_radius);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_build_around_set_build_radius);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_build_around_get_drop_radius);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_build_around_set_drop_radius);
    }

    {
        auto reg = dotnet::internal_call_registry("Unravel.Core.NavLinkComponent");
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_link_get_start);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_link_set_start);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_link_get_end);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_link_set_end);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_link_get_width);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_link_set_width);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_link_get_two_way);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_link_set_two_way);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_link_get_enabled);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_link_set_enabled);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_link_get_traversal);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_link_set_traversal);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_link_get_area);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_link_set_area);
    }

    {
        auto reg = dotnet::internal_call_registry("Unravel.Core.NavAgentComponent");
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_agent_type);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_set_agent_type);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_radius);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_set_radius);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_speed);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_set_speed);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_acceleration);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_set_acceleration);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_turn_speed);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_set_turn_speed);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_stop_distance);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_set_stop_distance);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_moved_by);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_set_moved_by);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_avoidance);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_set_avoidance);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_priority);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_set_priority);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_can_be_pushed);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_set_can_be_pushed);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_set_destination);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_follow);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_stop);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_warp);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_push);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_set_filter);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_status);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_path_status);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_reason);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_walk);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_has_destination);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_remaining_distance);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_stuck_seconds);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_velocity);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_desired_velocity);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_next_corner);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_destination);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_copy_corners);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_link_traversal);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_link_start);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_link_end);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_is_waiting_at_link);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_link_phase);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_link_progress);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_link_duration);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_link_entity);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_get_link_ahead);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_agent_complete_link);
    }
    {
        auto reg = dotnet::internal_call_registry("Unravel.Core.NavGroup");
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_group_create);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_group_destroy);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_group_add);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_group_remove);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_group_get_count);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_group_is_alive);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_group_set_params);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_group_set_filter);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_group_set_destination);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_group_follow);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_group_stop);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_group_warp);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_group_push);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_group_get_status);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_group_get_position);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_group_copy_positions);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_group_copy_velocities);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_group_get_link_state);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_group_copy_link_states);
        UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_nav_group_complete_link);
    }
}

} // namespace unravel
