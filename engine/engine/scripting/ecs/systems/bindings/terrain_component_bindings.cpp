#include "script_glue_common.h"
#include "script_bindings.h"

#include "../script_interop.h"

#include <engine/terrain/ecs/components/terrain_component.h>

namespace unravel
{
namespace
{

/// The surface height under @p position as (height, 1), or (0, 0) where there is none.
auto internal_m2n_terrain_sample_height(entt::entity id, const math::vec3& position) -> math::vec2
{
    if(auto comp = safe_get_component<terrain_component>(id))
    {
        if(const auto height = comp->sample_height(position))
        {
            return {*height, 1.0f};
        }
    }
    return {0.0f, 0.0f};
}

auto internal_m2n_terrain_sample_normal(entt::entity id, const math::vec3& position) -> math::vec3
{
    if(auto comp = safe_get_component<terrain_component>(id))
    {
        return comp->sample_normal(position);
    }
    return {0.0f, 1.0f, 0.0f};
}

/// The layer painted most under @p position, or -1 where there is none.
auto internal_m2n_terrain_sample_layer(entt::entity id, const math::vec3& position) -> int32_t
{
    if(auto comp = safe_get_component<terrain_component>(id))
    {
        if(const auto layer = comp->sample_layer(position))
        {
            return int32_t(*layer);
        }
    }
    return -1;
}

auto internal_m2n_terrain_get_bounds(entt::entity id) -> math::bbox
{
    if(auto comp = safe_get_component<terrain_component>(id))
    {
        return comp->get_world_bounds();
    }
    return math::bbox::empty;
}

auto internal_m2n_terrain_is_baked(entt::entity id) -> bool
{
    if(auto comp = safe_get_component<terrain_component>(id))
    {
        return comp->get_data() != nullptr;
    }
    return false;
}

auto internal_m2n_terrain_get_casts_shadows(entt::entity id) -> bool
{
    if(auto comp = safe_get_component<terrain_component>(id))
    {
        return comp->casts_shadows;
    }
    return false;
}

void internal_m2n_terrain_set_casts_shadows(entt::entity id, bool value)
{
    if(auto comp = safe_get_component<terrain_component>(id))
    {
        comp->casts_shadows = value;
    }
}

} // namespace

void register_terrain_component_script_bindings()
{
    auto reg = dotnet::internal_call_registry("Unravel.Core.TerrainComponent");
    reg.add_internal_call("internal_m2n_terrain_sample_height", script_internal_call(internal_m2n_terrain_sample_height));
    reg.add_internal_call("internal_m2n_terrain_sample_normal", script_internal_call(internal_m2n_terrain_sample_normal));
    reg.add_internal_call("internal_m2n_terrain_sample_layer", script_internal_call(internal_m2n_terrain_sample_layer));
    reg.add_internal_call("internal_m2n_terrain_get_bounds", script_internal_call(internal_m2n_terrain_get_bounds));
    reg.add_internal_call("internal_m2n_terrain_is_baked", script_internal_call(internal_m2n_terrain_is_baked));
    reg.add_internal_call("internal_m2n_terrain_get_casts_shadows", script_internal_call(internal_m2n_terrain_get_casts_shadows));
    reg.add_internal_call("internal_m2n_terrain_set_casts_shadows", script_internal_call(internal_m2n_terrain_set_casts_shadows));
}

} // namespace unravel
