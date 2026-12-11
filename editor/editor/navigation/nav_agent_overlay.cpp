#include "nav_agent_overlay.h"

#include <editor/navigation/nav_editing.h>
#include <editor/navigation/nav_overlay.h>

#include <engine/ecs/components/transform_component.h>
#include <engine/navigation/ecs/components/nav_agent_component.h>
#include <engine/navigation/ecs/systems/nav_agent_system.h>
#include <engine/play_mode.h>
#include <engine/rendering/camera.h>
#include <engine/settings/settings.h>

#include <algorithm>
#include <vector>

namespace unravel
{

namespace
{
/// The most agents the overlay draws: past it, the nearest are not picked, the first are.
constexpr size_t nav_overlay_agent_limit = 8192;
/// How far above its feet an agent's ring and lines are drawn, so the mesh does not hide them.
constexpr float nav_overlay_lift = 0.05f;

auto is_crowd_playing(rtti::context& ctx) -> bool
{
    return ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active() && ctx.has<nav_agent_system>();
}

/// A line along @p velocity from @p from, one second of it long.
void draw_overlay_velocity(gfx::dd_raii& dd, const math::vec3& from, const math::vec3& velocity, uint32_t color)
{
    const math::vec3 flat(velocity.x, 0.0f, velocity.z);
    if(math::length(flat) < 0.01f)
    {
        return;
    }
    dd.encoder.setColor(color);
    dd.encoder.moveTo(nav_overlay::to_point(from));
    dd.encoder.lineTo(nav_overlay::to_point(from + flat));
}
} // namespace

auto get_nav_agent_status_abgr(nav_agent_status status) -> uint32_t
{
    switch(status)
    {
        case nav_agent_status::idle:
            return 0xffb0b0b0;
        case nav_agent_status::waiting:
            return 0xff30d0f0;
        case nav_agent_status::moving:
            return 0xff50e050;
        case nav_agent_status::arrived:
            return 0xfff0c040;
        case nav_agent_status::failed:
            return 0xff3030f0;
        case nav_agent_status::stuck:
            return 0xff2090ff;
        case nav_agent_status::off_mesh:
            return 0xfff040f0;
        case nav_agent_status::on_link:
            return 0xff40c0ff;
    }
    return 0xffb0b0b0;
}

void draw_nav_agents(rtti::context& ctx, const camera& cam, gfx::dd_raii& dd)
{
    if(!is_crowd_playing(ctx))
    {
        return;
    }
    float detail_distance = 40.0f;
    if(ctx.has<settings>())
    {
        detail_distance = ctx.get<settings>().navigation.crowd_detail_distance;
    }
    const math::vec3 eye = cam.get_position();
    const auto& crowd = ctx.get_cached<nav_agent_system>().get_crowd();
    DebugDrawEncoderScopePush scope(dd.encoder);
    dd.encoder.setWireframe(true);
    dd.encoder.setLod(2);
    size_t drawn = 0;
    crowd.for_each(
        [&](nav_agent_id id, const nav_agent_state& state, const nav_agent_params& params)
        {
            (void)id;
            if(drawn++ >= nav_overlay_agent_limit)
            {
                return;
            }
            const math::vec3 feet = state.position + math::vec3(0.0f, nav_overlay_lift, 0.0f);
            dd.encoder.setColor(get_nav_agent_status_abgr(state.status));
            dd.encoder.drawCircle(bx::Vec3(0.0f, 1.0f, 0.0f), nav_overlay::to_point(feet), params.radius);
            if(math::distance(eye, state.position) <= detail_distance)
            {
                draw_overlay_velocity(dd, feet, state.velocity, 0xffffffff);
            }
        });
}

void draw_nav_agent(rtti::context& ctx, entt::handle entity, gfx::dd_raii& dd)
{
    const auto* agent = entity.try_get<nav_agent_component>();
    const auto* transform = entity.try_get<transform_component>();
    if(agent == nullptr || transform == nullptr)
    {
        return;
    }
    const auto types = get_nav_project_settings(ctx).agent_types;
    const float height = agent->agent_type.index < types.size() ? types[agent->agent_type.index].height : 1.8f;

    const nav_agent_state* state = nullptr;
    const nav_crowd* crowd = nullptr;
    if(is_crowd_playing(ctx))
    {
        crowd = &ctx.get_cached<nav_agent_system>().get_crowd();
        state = crowd->get_state(agent->get_crowd_id());
    }
    const math::vec3 feet = state != nullptr ? state->position : transform->get_position_global();
    DebugDrawEncoderScopePush scope(dd.encoder);
    dd.encoder.setWireframe(true);
    dd.encoder.setColor(state != nullptr ? get_nav_agent_status_abgr(state->status) : 0xff50e050);
    dd.encoder.drawCylinder(nav_overlay::to_point(feet), nav_overlay::to_point(feet + math::vec3(0.0f, height, 0.0f)), agent->radius);
    if(state == nullptr || crowd == nullptr)
    {
        return;
    }
    const math::vec3 lifted = feet + math::vec3(0.0f, nav_overlay_lift, 0.0f);

    std::vector<math::vec3> corners;
    crowd->get_corners(agent->get_crowd_id(), corners);
    if(!corners.empty())
    {
        dd.encoder.setColor(0xff40d0ff);
        dd.encoder.moveTo(nav_overlay::to_point(lifted));
        for(const math::vec3& corner : corners)
        {
            dd.encoder.lineTo(nav_overlay::to_point(corner + math::vec3(0.0f, nav_overlay_lift, 0.0f)));
        }
        for(const math::vec3& corner : corners)
        {
            dd.encoder.drawCircle(bx::Vec3(0.0f, 1.0f, 0.0f),
                                  nav_overlay::to_point(corner + math::vec3(0.0f, nav_overlay_lift, 0.0f)),
                                  0.1f);
        }
    }
    if(state->has_destination)
    {
        dd.encoder.setColor(0xff40d0ff);
        dd.encoder.drawCircle(bx::Vec3(0.0f, 1.0f, 0.0f),
                              nav_overlay::to_point(state->destination + math::vec3(0.0f, nav_overlay_lift, 0.0f)),
                              std::max(agent->stop_distance, 0.15f));
    }
    draw_overlay_velocity(dd, lifted + math::vec3(0.0f, 0.1f, 0.0f), state->desired_velocity, 0xffffff00);
    draw_overlay_velocity(dd, lifted + math::vec3(0.0f, 0.2f, 0.0f), state->velocity, 0xffffffff);

    std::vector<nav_agent_id> neighbours;
    crowd->get_neighbours(agent->get_crowd_id(), neighbours);
    dd.encoder.setColor(0x80ffffff);
    for(const nav_agent_id neighbour : neighbours)
    {
        if(const nav_agent_state* other = crowd->get_state(neighbour))
        {
            dd.encoder.moveTo(nav_overlay::to_point(lifted));
            dd.encoder.lineTo(nav_overlay::to_point(other->position + math::vec3(0.0f, nav_overlay_lift, 0.0f)));
        }
    }
}

} // namespace unravel
