#include "nav_agent_system.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/ecs.h>
#include <engine/events.h>
#include <engine/navigation/ecs/components/nav_agent_component.h>
#include <engine/navigation/ecs/systems/nav_system.h>
#include <engine/navigation/nav_world.h>
#include <engine/physics/ecs/components/character_controller_component.h>
#include <engine/play_mode.h>
#include <engine/profiler/profiler.h>
#include <engine/rendering/ecs/components/camera_component.h>
#include <engine/settings/settings.h>

#include <entt/entity/registry.hpp>

#include <algorithm>
#include <functional>
#include <cmath>

namespace unravel
{

namespace
{
/// A teleport: the entity is farther than this from where its agent placed it.
constexpr float agent_teleport_distance = 1e-3f;

/// The turn about the vertical that faces +z toward @p direction.
auto get_agent_yaw(const math::vec3& direction) -> float
{
    return std::atan2(direction.x, direction.z);
}

/// @p from turned toward @p to by at most @p most radians, the short way round.
auto turn_agent_yaw(float from, float to, float most) -> float
{
    float delta = std::remainder(to - from, 2.0f * math::pi<float>());
    delta = std::clamp(delta, -most, most);
    return from + delta;
}
} // namespace

nav_agent_system::nav_agent_system() = default;
nav_agent_system::~nav_agent_system() = default;

auto nav_agent_system::init(rtti::context& ctx) -> bool
{
    auto& ev = ctx.get_cached<events>();
    ev.on_frame_update.connect(sentinel_, frame_update_priority::navigation_crowd, this, &nav_agent_system::on_frame_update);
    // Before scripts start (-1000), so the groups their OnStart makes are not dropped.
    ev.on_play_begin.connect(sentinel_, 10, this, &nav_agent_system::on_play_change);
    ev.on_play_after_end.connect(sentinel_, this, &nav_agent_system::on_play_change);
    return true;
}

auto nav_agent_system::deinit(rtti::context& ctx) -> bool
{
    (void)ctx;
    reset();
    return true;
}

auto nav_agent_system::get_crowd() -> nav_crowd&
{
    return crowd_;
}

auto nav_agent_system::get_crowd() const -> const nav_crowd&
{
    return crowd_;
}

void nav_agent_system::on_play_change(rtti::context& ctx)
{
    (void)ctx;
    // Nothing play made carries over: the scene is loaded again from before play, with its agents not yet in a crowd.
    reset();
}

void nav_agent_system::reset()
{
    crowd_.clear();
    members_.clear();
    // Group ids keep counting: a script's group from an earlier play never names a new one.
    groups_.clear();
}

auto nav_agent_system::get_follow_key(entt::entity entity) -> uint64_t
{
    return uint64_t(entt::to_integral(entity)) + 1u;
}

auto nav_agent_system::get_followed_entity(uint64_t key) -> entt::entity
{
    return key == 0 ? entt::entity{entt::null} : entt::entity(uint32_t(key - 1u));
}

auto nav_agent_system::make_params(const nav_agent_component& agent) -> nav_agent_params
{
    nav_agent_params params;
    params.filter.agent_type = agent.agent_type.index;
    params.radius = agent.radius;
    params.speed = agent.speed;
    params.acceleration = agent.acceleration;
    params.stop_distance = agent.stop_distance;
    params.avoidance = agent.avoidance;
    params.priority = agent.priority;
    params.can_be_pushed = agent.can_be_pushed;
    return params.clamped();
}

void nav_agent_system::set_agent_filter(entt::handle entity, const nav_query_filter& filter)
{
    const nav_agent_id id = ensure_agent(entity);
    const auto* current = crowd_.get_params(id);
    if(current == nullptr)
    {
        return;
    }
    members_[id.index].script_filter = filter;
    nav_agent_params params = *current;
    params.filter.excluded_areas = filter.excluded_areas;
    params.filter.costs = filter.costs;
    crowd_.set_params(id, params);
}

auto nav_agent_system::warp_agent(entt::handle entity, const math::vec3& point) -> bool
{
    const nav_agent_id id = ensure_agent(entity);
    if(!id.is_valid())
    {
        return false;
    }
    crowd_.warp(id, point);
    if(auto* controller = entity.try_get<character_controller_component>())
    {
        controller->warp(point);
    }
    if(auto* transform = entity.try_get<transform_component>())
    {
        transform->set_position_global(point);
        // Placed by the agent: the next step finds no teleport to warp it again.
        member& item = members_[id.index];
        item.written = transform->get_position_local();
        item.has_written = true;
    }
    return true;
}

auto nav_agent_system::find_entity(nav_agent_id id) const -> entt::entity
{
    if(id.index < members_.size() && members_[id.index].id == id && crowd_.is_alive(id))
    {
        return members_[id.index].entity;
    }
    return entt::null;
}

auto nav_agent_system::add_agent(entt::handle entity, nav_agent_component& agent) -> nav_agent_id
{
    math::vec3 position{0.0f};
    if(const auto* transform = entity.try_get<transform_component>())
    {
        position = transform->get_position_global();
    }
    const nav_agent_id id = crowd_.add(position, make_params(agent));
    agent.set_crowd_id(id);
    if(members_.size() <= id.index)
    {
        members_.resize(id.index + 1);
    }
    members_[id.index] = {entity.entity(), id, position, false, {}};
    return id;
}

auto nav_agent_system::ensure_agent(entt::handle entity) -> nav_agent_id
{
    if(!entity)
    {
        return {};
    }
    auto* agent = entity.try_get<nav_agent_component>();
    if(agent == nullptr || !entity.all_of<active_component>())
    {
        return {};
    }
    const nav_agent_id id = agent->get_crowd_id();
    if(crowd_.is_alive(id) && id.index < members_.size() && members_[id.index].entity == entity.entity())
    {
        return id;
    }
    return add_agent(entity, *agent);
}

void nav_agent_system::take_in_agents(entt::registry& registry)
{
    // Members whose entity or component went, or whose entity is inactive, leave the crowd.
    for(auto& item : members_)
    {
        if(!crowd_.is_alive(item.id))
        {
            item = {};
            continue;
        }
        const bool kept = registry.valid(item.entity) &&
                          registry.all_of<nav_agent_component, active_component>(item.entity) &&
                          registry.get<nav_agent_component>(item.entity).get_crowd_id() == item.id;
        if(!kept)
        {
            crowd_.remove(item.id);
            item = {};
        }
    }
    auto view = registry.view<nav_agent_component, transform_component, active_component>();
    for(const auto entity : view)
    {
        auto& agent = view.get<nav_agent_component>(entity);
        const auto& transform = view.get<transform_component>(entity);
        nav_agent_id id = agent.get_crowd_id();
        // A copy of an entity carries its original's id: it gets a member of its own.
        if(!crowd_.is_alive(id) || id.index >= members_.size() || members_[id.index].entity != entity)
        {
            add_agent(entt::handle(registry, entity), agent);
            continue;
        }
        member& item = members_[id.index];
        // The areas and costs a script gave the agent stay; the component holds the rest.
        nav_agent_params params = make_params(agent);
        params.filter.excluded_areas = item.script_filter.excluded_areas;
        params.filter.costs = item.script_filter.costs;
        crowd_.set_params(id, params);
        const math::vec3& position = transform.get_position_global();
        switch(agent.moved_by)
        {
            case nav_moved_by::agent:
                // Moved by something else since the agent placed it: a teleport.
                if(item.has_written &&
                   math::distance(transform.get_position_local(), item.written) > agent_teleport_distance)
                {
                    crowd_.warp(id, position);
                }
                break;
            case nav_moved_by::character_controller:
                if(const auto* controller = registry.try_get<character_controller_component>(entity))
                {
                    crowd_.sync_position(id, controller->get_position());
                }
                else
                {
                    crowd_.sync_position(id, position);
                }
                break;
            case nav_moved_by::script:
                crowd_.sync_position(id, position);
                break;
        }
    }
}

void nav_agent_system::locate_targets(entt::registry& registry)
{
    for(const uint64_t key : crowd_.get_followed_keys())
    {
        const entt::entity entity = get_followed_entity(key);
        if(!registry.valid(entity))
        {
            continue;
        }
        if(const auto* transform = registry.try_get<transform_component>(entity))
        {
            crowd_.set_target(key, transform->get_position_global());
        }
    }
}

void nav_agent_system::move_entities(entt::registry& registry, float dt)
{
    for(auto& item : members_)
    {
        if(!crowd_.is_alive(item.id) || !registry.valid(item.entity))
        {
            continue;
        }
        const nav_agent_state* state = crowd_.get_state(item.id);
        auto* agent = registry.try_get<nav_agent_component>(item.entity);
        auto* transform = registry.try_get<transform_component>(item.entity);
        if(state == nullptr || agent == nullptr || transform == nullptr || state->status == nav_agent_status::off_mesh)
        {
            continue;
        }
        if(agent->moved_by == nav_moved_by::script)
        {
            continue;
        }
        // Turned toward where it walks, at its turn speed.
        const math::vec3 velocity(state->velocity.x, 0.0f, state->velocity.z);
        if(math::length(velocity) > 0.05f && agent->turn_speed > 0.0f)
        {
            const math::vec3 forward = transform->get_rotation_global() * math::vec3(0.0f, 0.0f, 1.0f);
            const float current = std::abs(forward.x) + std::abs(forward.z) > 1e-4f ? get_agent_yaw(forward) : 0.0f;
            const float most = math::radians(agent->turn_speed) * dt;
            const float yaw = turn_agent_yaw(current, get_agent_yaw(velocity), most);
            transform->set_rotation_global(math::angleAxis(yaw, math::vec3(0.0f, 1.0f, 0.0f)));
        }
        if(agent->moved_by == nav_moved_by::agent)
        {
            transform->set_position_global(state->position);
            item.written = transform->get_position_local();
            item.has_written = true;
        }
        else if(auto* controller = registry.try_get<character_controller_component>(item.entity))
        {
            if(state->is_on_link())
            {
                // A jump or a drop the controller would stop at: the link carries it.
                controller->warp(state->position);
            }
            else
            {
                controller->move(velocity * dt);
            }
        }
    }
}

void nav_agent_system::update(entt::registry& registry, const nav_world& world, float dt, const nav_crowd_settings& settings)
{
    take_in_agents(registry);
    locate_targets(registry);
    crowd_.step(world, dt, settings);
    move_entities(registry, dt);
}

void nav_agent_system::on_frame_update(rtti::context& ctx, const frame_times& times)
{
    if(!ctx.has<play_mode>() || !ctx.get_cached<play_mode>().is_simulation_running() || !ctx.has<nav_world>() ||
       !ctx.has<ecs>())
    {
        return;
    }
    const float dt = times.scaled.count();
    auto& scn = ctx.get_cached<ecs>().get_scene();
    if(!(dt > 0.0f) || !scn.registry)
    {
        return;
    }
    APP_SCOPE_PERF("Navigation/Crowd");
    nav_crowd_settings crowd_settings;
    if(ctx.has<settings>())
    {
        const auto& navigation = ctx.get<settings>().navigation;
        crowd_settings.detail_distance = std::max(navigation.crowd_detail_distance, 0.0f);
        crowd_settings.path_searches = std::max(navigation.crowd_path_searches, 1u);
    }
    auto cameras = scn.registry->view<camera_component, transform_component, active_component>();
    for(const auto entity : cameras)
    {
        crowd_settings.views.push_back(cameras.get<transform_component>(entity).get_position_global());
    }
    // The obstacles that move or are not cut out of the mesh, as the commit point found them this frame.
    if(ctx.has<nav_system>())
    {
        crowd_settings.obstacles = ctx.get_cached<nav_system>().get_runtime().get_avoided_obstacles();
    }
    update(*scn.registry, ctx.get_cached<nav_world>(), dt, crowd_settings);
}

// --- groups ----------------------------------------------------------------------------------------------------------

auto nav_agent_system::create_group(const nav_agent_params& params, uint32_t capacity) -> uint32_t
{
    const uint32_t id = next_group_++;
    nav_group& group = groups_[id];
    group.params = params;
    group.members.assign(capacity, nav_agent_id{});
    group.free.resize(capacity);
    for(uint32_t i = 0; i < capacity; ++i)
    {
        group.free[i] = capacity - 1 - i;
    }
    return id;
}

void nav_agent_system::destroy_group(uint32_t group)
{
    const auto found = groups_.find(group);
    if(found == groups_.end())
    {
        return;
    }
    for(const nav_agent_id id : found->second.members)
    {
        crowd_.remove(id);
    }
    groups_.erase(found);
}

auto nav_agent_system::find_group(uint32_t group) -> nav_group*
{
    const auto found = groups_.find(group);
    return found != groups_.end() ? &found->second : nullptr;
}

auto nav_agent_system::find_group(uint32_t group) const -> const nav_group*
{
    const auto found = groups_.find(group);
    return found != groups_.end() ? &found->second : nullptr;
}

auto nav_agent_system::add_group_member(uint32_t group, const math::vec3& position) -> int32_t
{
    nav_group* item = find_group(group);
    if(item == nullptr || item->free.empty())
    {
        return -1;
    }
    const uint32_t member = item->free.back();
    item->free.pop_back();
    item->members[member] = crowd_.add(position, item->params, group);
    return int32_t(member);
}

void nav_agent_system::remove_group_member(uint32_t group, int32_t member)
{
    nav_group* item = find_group(group);
    if(item == nullptr || member < 0 || size_t(member) >= item->members.size() || !item->members[size_t(member)].is_valid())
    {
        return;
    }
    crowd_.remove(item->members[size_t(member)]);
    item->members[size_t(member)] = {};
    // The lowest free number is used next, so a horde's arrays stay packed at the front: the list stays in falling
    // order.
    item->free.insert(std::upper_bound(item->free.begin(), item->free.end(), uint32_t(member), std::greater<>()),
                      uint32_t(member));
}

auto nav_agent_system::get_group_member(uint32_t group, int32_t member) const -> nav_agent_id
{
    const nav_group* item = find_group(group);
    if(item == nullptr || member < 0 || size_t(member) >= item->members.size())
    {
        return {};
    }
    return item->members[size_t(member)];
}

void nav_agent_system::set_group_params(uint32_t group, const nav_agent_params& params)
{
    nav_group* item = find_group(group);
    if(item == nullptr)
    {
        return;
    }
    item->params = params;
    for(const nav_agent_id id : item->members)
    {
        crowd_.set_params(id, params);
    }
}

} // namespace unravel
