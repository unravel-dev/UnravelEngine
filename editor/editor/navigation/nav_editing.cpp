#include "nav_editing.h"

#include <editor/editing/actions/entity_actions.h>
#include <editor/editing/actions/scene_changes_action.h>
#include <editor/editing/editing_manager.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/ecs.h>
#include <engine/ecs/scene.h>
#include <engine/navigation/ecs/components/nav_link_component.h>
#include <engine/navigation/ecs/components/nav_mesh_volume_component.h>
#include <engine/play_mode.h>
#include <engine/settings/settings.h>

#include <logging/logging.h>

#include <algorithm>

namespace unravel
{

auto get_nav_project_settings(rtti::context& ctx) -> nav_project_settings
{
    nav_project_settings result;
    if(ctx.has<settings>())
    {
        const auto& navigation = ctx.get<settings>().navigation;
        result.agent_types = navigation.agent_types;
        result.tile_size = navigation.tile_size > 0.0f ? navigation.tile_size : NAV_DEFAULT_TILE_SIZE;
        for(const auto& area : navigation.areas)
        {
            result.area_costs.push_back(area.cost);
        }
    }
    if(result.agent_types.empty())
    {
        result.agent_types.emplace_back();
    }
    return result;
}

namespace
{
/// Places @p volume's entity and sizes its box to @p bounds, whatever the entity's scale.
void apply_fit(entt::handle volume, const math::bbox& bounds)
{
    auto& transform = volume.get<transform_component>();
    const math::vec3 center = (bounds.min + bounds.max) * 0.5f;
    transform.set_position_global(center);
    math::vec3 scale = math::abs(transform.get_scale_global());
    scale = math::max(scale, math::vec3(0.0001f));
    volume.get<nav_mesh_volume_component>().size = (bounds.max - bounds.min) / scale;
}

auto describe_fit(const nav_volume_fit& fit) -> std::string
{
    std::string message = fmt::format("The volume covers {} by {} tiles.", fit.tiles_x, fit.tiles_z);
    if(fit.is_clamped)
    {
        message += fmt::format(" The scene reaches farther than {} tiles across, so it holds the middle of it: add "
                               "volumes beside it for the rest.",
                               NAV_FIT_MAX_TILES_ACROSS);
    }
    return message;
}
} // namespace

auto get_nav_fit_headroom(rtti::context& ctx) -> float
{
    float headroom = nav_agent_type{}.height;
    if(ctx.has<settings>())
    {
        for(const auto& type : ctx.get<settings>().navigation.agent_types)
        {
            headroom = std::max(headroom, type.height);
        }
    }
    return headroom;
}

auto fit_nav_volume_to_scene(rtti::context& ctx, entt::handle volume) -> nav_fit_outcome
{
    nav_fit_outcome outcome;
    if(!volume || !volume.all_of<nav_mesh_volume_component, transform_component>())
    {
        outcome.message = "The entity has no Nav Mesh Volume.";
        return outcome;
    }
    if(ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active())
    {
        outcome.message = "A volume is fitted in edit mode only: stop play first.";
        return outcome;
    }
    const auto& component = volume.get<nav_mesh_volume_component>();
    nav_gather_settings gather;
    gather.geometry = component.geometry;
    gather.include_layers = component.include_layers;
    const float tile_size = get_nav_project_settings(ctx).tile_size;
    outcome.fit = fit_nav_volume(*volume.registry(), gather, tile_size, get_nav_fit_headroom(ctx));
    if(!outcome.fit.bounds.is_populated())
    {
        outcome.message = "The scene has no geometry the volume reads: add colliders, a terrain or meshes, or check "
                          "the volume's Geometry and Include Layers.";
        return outcome;
    }
    auto& scn = ctx.get_cached<ecs>().get_scene();
    auto& em = ctx.get_cached<editing_manager>();
    const auto bounds = outcome.fit.bounds;
    auto record = record_scene_changes(scn,
                                       "Fit Nav Mesh Volume",
                                       {volume},
                                       [&]()
                                       {
                                           apply_fit(volume, bounds);
                                       });
    if(!record.is_recorded)
    {
        outcome.message = "Another change is being recorded, so the volume was not fitted.";
        return outcome;
    }
    if(record.action)
    {
        const editing_manager::undo_scope scope(&em);
        em.do_action("Fit Nav Mesh Volume", record.action);
    }
    outcome.is_fitted = true;
    outcome.message = describe_fit(outcome.fit);
    return outcome;
}

auto create_fitted_nav_volume(rtti::context& ctx, scene& scn) -> entt::handle
{
    auto entity = scn.create_entity("Nav Mesh Volume");
    auto& volume = entity.emplace<nav_mesh_volume_component>();
    nav_gather_settings gather;
    gather.geometry = volume.geometry;
    gather.include_layers = volume.include_layers;
    const float tile_size = get_nav_project_settings(ctx).tile_size;
    const auto fit = fit_nav_volume(*scn.registry, gather, tile_size, get_nav_fit_headroom(ctx));
    if(fit.bounds.is_populated())
    {
        apply_fit(entity, fit.bounds);
        APPLOG_INFO("Nav Mesh Volume added. {}", describe_fit(fit));
    }
    return entity;
}

void queue_create_fitted_nav_volume(rtti::context& ctx)
{
    auto& em = ctx.get_cached<editing_manager>();
    em.push_undo_stack_enabled(true);
    em.queue_action<create_entities_action_t>("Create Nav Mesh Volume",
                                              [&ctx]() -> entt::handle
                                              {
                                                  auto& manager = ctx.get_cached<editing_manager>();
                                                  auto* active = manager.get_active_scene(ctx);
                                                  if(active == nullptr)
                                                  {
                                                      return {};
                                                  }
                                                  auto entity = create_fitted_nav_volume(ctx, *active);
                                                  manager.select(entity);
                                                  return entity;
                                              });
    em.pop_undo_stack_enabled();
}

auto guess_nav_link_traversal(const math::vec3& start, const math::vec3& end) -> nav_link_traversal
{
    const float rise = end.y - start.y;
    if(rise < -1.0f)
    {
        return nav_link_traversal::drop;
    }
    if(rise > 1.0f)
    {
        return nav_link_traversal::climb;
    }
    const float across = math::length(math::vec2(end.x - start.x, end.z - start.z));
    return across > 1.0f ? nav_link_traversal::jump : nav_link_traversal::walk;
}

auto create_nav_link(scene& scn, const math::vec3& start, const math::vec3& end) -> entt::handle
{
    auto entity = scn.create_entity("Nav Link");
    entity.get<transform_component>().set_position_global(start);
    auto& link = entity.emplace<nav_link_component>();
    link.start = math::vec3(0.0f);
    link.end = end - start;
    link.traversal = guess_nav_link_traversal(start, end);
    link.two_way = link.traversal != nav_link_traversal::drop;
    return entity;
}

void queue_create_nav_link(rtti::context& ctx, const math::vec3& start, const math::vec3& end)
{
    auto& em = ctx.get_cached<editing_manager>();
    em.push_undo_stack_enabled(true);
    em.queue_action<create_entities_action_t>("Create Nav Link",
                                              [&ctx, start, end]() -> entt::handle
                                              {
                                                  auto& manager = ctx.get_cached<editing_manager>();
                                                  auto* active = manager.get_active_scene(ctx);
                                                  if(active == nullptr)
                                                  {
                                                      return {};
                                                  }
                                                  auto entity = create_nav_link(*active, start, end);
                                                  manager.select(entity);
                                                  return entity;
                                              });
    em.pop_undo_stack_enabled();
}

} // namespace unravel
