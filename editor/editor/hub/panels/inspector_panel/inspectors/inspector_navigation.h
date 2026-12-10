#pragma once
#include "inspector.h"

#include <engine/navigation/ecs/components/nav_agent_component.h>
#include <engine/navigation/ecs/components/nav_area_component.h>
#include <engine/navigation/ecs/components/nav_build_around_component.h>
#include <engine/navigation/ecs/components/nav_mesh_volume_component.h>
#include <engine/navigation/ecs/components/nav_link_component.h>
#include <engine/navigation/ecs/components/nav_obstacle_component.h>
#include <engine/navigation/nav_settings.h>

#include <string>

namespace unravel
{

/**
 * @brief The Nav Mesh Volume's inspector: where its mesh stands, Build, Clear and Fit to Scene, its rows as reflected,
 * then the settings its tiles are built with, derived from the project's agent types, under Advanced.
 */
struct inspector_nav_mesh_volume_component : public crtp_meta_type<inspector_nav_mesh_volume_component, inspector>
{
    auto inspect(rtti::context& ctx,
                 entt::meta_any& var,
                 const meta_any_proxy& var_proxy,
                 const var_info& info,
                 const entt::meta_custom& custom) -> inspect_result override;
};

REFLECT_INSPECTOR_INLINE(inspector_nav_mesh_volume_component, nav_mesh_volume_component)

/// The agent types of a mask, picked by the names the project gives them.
struct inspector_nav_agent_type_mask : public crtp_meta_type<inspector_nav_agent_type_mask, inspector>
{
    auto inspect(rtti::context& ctx,
                 entt::meta_any& var,
                 const meta_any_proxy& var_proxy,
                 const var_info& info,
                 const entt::meta_custom& custom) -> inspect_result override;
};

REFLECT_INSPECTOR_INLINE(inspector_nav_agent_type_mask, nav_agent_type_mask)

/// An area, picked by the name the project gives it, with its colour beside it.
struct inspector_nav_area_ref : public crtp_meta_type<inspector_nav_area_ref, inspector>
{
    auto inspect(rtti::context& ctx,
                 entt::meta_any& var,
                 const meta_any_proxy& var_proxy,
                 const var_info& info,
                 const entt::meta_custom& custom) -> inspect_result override;
};

REFLECT_INSPECTOR_INLINE(inspector_nav_area_ref, nav_area_ref)

/// An agent type, picked by the name the project gives it.
struct inspector_nav_agent_type_ref : public crtp_meta_type<inspector_nav_agent_type_ref, inspector>
{
    auto inspect(rtti::context& ctx,
                 entt::meta_any& var,
                 const meta_any_proxy& var_proxy,
                 const var_info& info,
                 const entt::meta_custom& custom) -> inspect_result override;
};

REFLECT_INSPECTOR_INLINE(inspector_nav_agent_type_ref, nav_agent_type_ref)

/**
 * @brief The Nav Agent's inspector: while the game plays, what its walk is doing; then its rows, with a note on a row
 * whose value keeps the agent from walking as it should.
 */
struct inspector_nav_agent_component : public crtp_meta_type<inspector_nav_agent_component, inspector>
{
    auto inspect(rtti::context& ctx,
                 entt::meta_any& var,
                 const meta_any_proxy& var_proxy,
                 const var_info& info,
                 const entt::meta_custom& custom) -> inspect_result override;
};

REFLECT_INSPECTOR_INLINE(inspector_nav_agent_component, nav_agent_component)

/**
 * @brief The Nav Obstacle's inspector: while the game plays, whether it is cut out of the mesh or steered round; then
 * its rows, with a note on a row whose value keeps it from being cut out.
 */
struct inspector_nav_obstacle_component : public crtp_meta_type<inspector_nav_obstacle_component, inspector>
{
    auto inspect(rtti::context& ctx,
                 entt::meta_any& var,
                 const meta_any_proxy& var_proxy,
                 const var_info& info,
                 const entt::meta_custom& custom) -> inspect_result override;
};

REFLECT_INSPECTOR_INLINE(inspector_nav_obstacle_component, nav_obstacle_component)

/**
 * @brief The Nav Build Around's inspector: while the game plays, how many tiles are kept built round the Nav Build
 * Around entities; then its rows, with a note on a row whose value does not do what it says.
 */
struct inspector_nav_build_around_component : public crtp_meta_type<inspector_nav_build_around_component, inspector>
{
    auto inspect(rtti::context& ctx,
                 entt::meta_any& var,
                 const meta_any_proxy& var_proxy,
                 const var_info& info,
                 const entt::meta_custom& custom) -> inspect_result override;
};

REFLECT_INSPECTOR_INLINE(inspector_nav_build_around_component, nav_build_around_component)

/// The Nav Link inspector: notes on the ends that do not reach the mesh.
struct inspector_nav_link_component : public crtp_meta_type<inspector_nav_link_component, inspector>
{
    auto inspect(rtti::context& ctx,
                 entt::meta_any& var,
                 const meta_any_proxy& var_proxy,
                 const var_info& info,
                 const entt::meta_custom& custom) -> inspect_result override;
};

REFLECT_INSPECTOR_INLINE(inspector_nav_link_component, nav_link_component)

/// The agent types of @p mask by the project's names, or All / None.
auto get_nav_agent_type_mask_text(rtti::context& ctx, const nav_agent_type_mask& mask) -> std::string;

} // namespace unravel
