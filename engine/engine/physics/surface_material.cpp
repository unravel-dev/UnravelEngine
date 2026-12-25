#include "surface_material.h"

#include <engine/physics/ecs/components/destructible_component.h>
#include <engine/physics/ecs/components/physics_component.h>
#include <engine/terrain/ecs/components/terrain_component.h>

namespace unravel
{

auto get_surface_material(entt::handle entity, const math::vec3& point) -> asset_handle<physics_material>
{
    if(!entity)
    {
        return {};
    }
    if(const auto* terrain = entity.try_get<terrain_component>())
    {
        const auto painted = terrain->sample_layer(point);
        return painted ? terrain->get_layer_physics_material(*painted) : terrain->get_physics_material();
    }
    if(const auto* pieces = entity.try_get<destructible_component>())
    {
        return pieces->get_material();
    }
    if(const auto* body = entity.try_get<physics_component>())
    {
        return body->get_material();
    }
    return {};
}

} // namespace unravel
