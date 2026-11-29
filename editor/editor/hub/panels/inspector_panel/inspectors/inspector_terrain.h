#pragma once
#include "inspector.h"

#include <engine/terrain/ecs/components/terrain_component.h>
#include <engine/terrain/terrain_layers.h>

namespace unravel
{

/**
 * @brief The Terrain component's inspector: its rows as reflected, with the layers' textures read so that each layer's
 * rows can say why it draws flat (inspector_terrain_layer).
 */
struct inspector_terrain_component : public crtp_meta_type<inspector_terrain_component, inspector>
{
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;
};

REFLECT_INSPECTOR_INLINE(inspector_terrain_component, terrain_component)

/**
 * @brief One terrain layer of the Terrain component's Layers: its rows, the Albedo and Normal rows with the problem of
 * their texture when the layer draws a flat stand-in for it (terrain_layer_arrays::get_problem).
 */
struct inspector_terrain_layer : public crtp_meta_type<inspector_terrain_layer, inspector>
{
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;
};

REFLECT_INSPECTOR_INLINE(inspector_terrain_layer, terrain_layer)

} // namespace unravel
