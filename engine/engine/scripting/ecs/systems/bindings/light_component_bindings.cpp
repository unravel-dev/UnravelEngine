#include "script_glue_common.h"
#include "script_bindings.h"

#include "../script_interop.h"

#include <engine/rendering/ecs/components/light_component.h>
#include <engine/rendering/light.h>

namespace unravel
{
namespace
{

void internal_m2n_light_set_color(entt::entity id, const math::color& color)
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        auto l = comp->get_light();
        l.color = color;
        comp->set_light(l);
    }
}

auto internal_m2n_light_get_color(entt::entity id) -> math::color
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        return comp->get_light().color;
    }
    return math::color::white();
}

auto internal_m2n_light_get_type(entt::entity id) -> uint8_t
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        return static_cast<uint8_t>(comp->get_light().type);
    }
    return static_cast<uint8_t>(light_type::directional);
}

void internal_m2n_light_set_type(entt::entity id, uint8_t type)
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        auto l = comp->get_light();
        l.type = static_cast<light_type>(type);
        comp->set_light(l);
    }
}

auto internal_m2n_light_get_intensity(entt::entity id) -> float
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        return comp->get_light().intensity;
    }
    return 0.0f;
}

void internal_m2n_light_set_intensity(entt::entity id, float intensity)
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        auto l = comp->get_light();
        l.intensity = intensity;
        comp->set_light(l);
    }
}

auto internal_m2n_light_get_indirect_intensity(entt::entity id) -> float
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        return comp->get_light().indirect_intensity;
    }
    return 0.0f;
}

void internal_m2n_light_set_indirect_intensity(entt::entity id, float indirect_intensity)
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        auto l = comp->get_light();
        l.indirect_intensity = indirect_intensity;
        comp->set_light(l);
    }
}

auto internal_m2n_light_get_volumetric_intensity(entt::entity id) -> float
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        return comp->get_light().volumetric_intensity;
    }
    return 0.0f;
}

void internal_m2n_light_set_volumetric_intensity(entt::entity id, float volumetric_intensity)
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        auto l = comp->get_light();
        l.volumetric_intensity = volumetric_intensity;
        comp->set_light(l);
    }
}

auto internal_m2n_light_get_enabled(entt::entity id) -> bool
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        return comp->is_enabled();
    }
    return false;
}

void internal_m2n_light_set_enabled(entt::entity id, bool enabled)
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        comp->set_enabled(enabled);
    }
}

auto internal_m2n_light_get_casts_shadows(entt::entity id) -> bool
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        return comp->get_light().casts_shadows;
    }
    return false;
}

void internal_m2n_light_set_casts_shadows(entt::entity id, bool casts_shadows)
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        auto l = comp->get_light();
        l.casts_shadows = casts_shadows;
        comp->set_light(l);
    }
}

auto internal_m2n_light_get_range(entt::entity id) -> float
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        const auto& l = comp->get_light();
        if(l.type == light_type::spot)
        {
            return l.spot_data.get_range();
        }
        return l.point_data.range;
    }
    return 0.0f;
}

void internal_m2n_light_set_range(entt::entity id, float range)
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        auto l = comp->get_light();
        l.spot_data.set_range(range);
        l.point_data.range = range;
        comp->set_light(l);
    }
}

auto internal_m2n_light_get_spot_outer_angle(entt::entity id) -> float
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        return comp->get_light().spot_data.get_outer_angle();
    }
    return 0.0f;
}

void internal_m2n_light_set_spot_outer_angle(entt::entity id, float angle)
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        auto l = comp->get_light();
        l.spot_data.set_outer_angle(angle);
        comp->set_light(l);
    }
}

auto internal_m2n_light_get_spot_inner_angle(entt::entity id) -> float
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        return comp->get_light().spot_data.get_inner_angle();
    }
    return 0.0f;
}

void internal_m2n_light_set_spot_inner_angle(entt::entity id, float angle)
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        auto l = comp->get_light();
        l.spot_data.set_inner_angle(angle);
        comp->set_light(l);
    }
}

auto internal_m2n_light_get_source_radius(entt::entity id) -> float
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        return comp->get_light().source_radius;
    }
    return 0.0f;
}

void internal_m2n_light_set_source_radius(entt::entity id, float radius)
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        auto l = comp->get_light();
        l.source_radius = radius;
        comp->set_light(l);
    }
}

auto internal_m2n_light_get_source_length(entt::entity id) -> float
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        return comp->get_light().source_length;
    }
    return 0.0f;
}

void internal_m2n_light_set_source_length(entt::entity id, float length)
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        auto l = comp->get_light();
        l.source_length = length;
        comp->set_light(l);
    }
}

auto internal_m2n_light_get_use_temperature(entt::entity id) -> bool
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        return comp->get_light().use_temperature;
    }
    return false;
}

void internal_m2n_light_set_use_temperature(entt::entity id, bool use_temperature)
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        auto l = comp->get_light();
        l.use_temperature = use_temperature;
        comp->set_light(l);
    }
}

auto internal_m2n_light_get_temperature(entt::entity id) -> float
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        return comp->get_light().temperature;
    }
    return 0.0f;
}

void internal_m2n_light_set_temperature(entt::entity id, float temperature)
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        auto l = comp->get_light();
        l.temperature = math::clamp(temperature, light::min_temperature, light::max_temperature);
        comp->set_light(l);
    }
}

auto internal_m2n_light_get_shadow_strength(entt::entity id) -> float
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        return comp->get_light().shadow_params.strength;
    }
    return 0.0f;
}

void internal_m2n_light_set_shadow_strength(entt::entity id, float strength)
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        auto l = comp->get_light();
        l.shadow_params.strength = math::clamp(strength, 0.0f, 1.0f);
        comp->set_light(l);
    }
}

auto internal_m2n_light_get_max_draw_distance(entt::entity id) -> float
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        return comp->get_light().max_draw_distance;
    }
    return 0.0f;
}

void internal_m2n_light_set_max_draw_distance(entt::entity id, float distance)
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        auto l = comp->get_light();
        l.max_draw_distance = math::max(distance, 0.0f);
        comp->set_light(l);
    }
}

auto internal_m2n_light_get_draw_distance_fade(entt::entity id) -> float
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        return comp->get_light().draw_distance_fade;
    }
    return 0.0f;
}

void internal_m2n_light_set_draw_distance_fade(entt::entity id, float distance)
{
    if(auto comp = safe_get_component<light_component>(id))
    {
        auto l = comp->get_light();
        l.draw_distance_fade = math::max(distance, 0.0f);
        comp->set_light(l);
    }
}

} // namespace

void register_light_component_script_bindings()
{
    APPLOG_TRACE("{}", __func__);
    auto reg = dotnet::internal_call_registry("Unravel.Core.LightComponent");
    reg.add_internal_call("internal_m2n_light_get_color", script_internal_call(internal_m2n_light_get_color));
    reg.add_internal_call("internal_m2n_light_set_color", script_internal_call(internal_m2n_light_set_color));
    reg.add_internal_call("internal_m2n_light_get_type", script_internal_call(internal_m2n_light_get_type));
    reg.add_internal_call("internal_m2n_light_set_type", script_internal_call(internal_m2n_light_set_type));
    reg.add_internal_call("internal_m2n_light_get_intensity", script_internal_call(internal_m2n_light_get_intensity));
    reg.add_internal_call("internal_m2n_light_set_intensity", script_internal_call(internal_m2n_light_set_intensity));
    reg.add_internal_call("internal_m2n_light_get_indirect_intensity",
                          script_internal_call(internal_m2n_light_get_indirect_intensity));
    reg.add_internal_call("internal_m2n_light_set_indirect_intensity",
                          script_internal_call(internal_m2n_light_set_indirect_intensity));
    reg.add_internal_call("internal_m2n_light_get_volumetric_intensity",
                          script_internal_call(internal_m2n_light_get_volumetric_intensity));
    reg.add_internal_call("internal_m2n_light_set_volumetric_intensity",
                          script_internal_call(internal_m2n_light_set_volumetric_intensity));
    reg.add_internal_call("internal_m2n_light_get_enabled", script_internal_call(internal_m2n_light_get_enabled));
    reg.add_internal_call("internal_m2n_light_set_enabled", script_internal_call(internal_m2n_light_set_enabled));
    reg.add_internal_call("internal_m2n_light_get_casts_shadows",
                          script_internal_call(internal_m2n_light_get_casts_shadows));
    reg.add_internal_call("internal_m2n_light_set_casts_shadows",
                          script_internal_call(internal_m2n_light_set_casts_shadows));
    reg.add_internal_call("internal_m2n_light_get_range", script_internal_call(internal_m2n_light_get_range));
    reg.add_internal_call("internal_m2n_light_set_range", script_internal_call(internal_m2n_light_set_range));
    reg.add_internal_call("internal_m2n_light_get_spot_outer_angle",
                          script_internal_call(internal_m2n_light_get_spot_outer_angle));
    reg.add_internal_call("internal_m2n_light_set_spot_outer_angle",
                          script_internal_call(internal_m2n_light_set_spot_outer_angle));
    reg.add_internal_call("internal_m2n_light_get_spot_inner_angle",
                          script_internal_call(internal_m2n_light_get_spot_inner_angle));
    reg.add_internal_call("internal_m2n_light_set_spot_inner_angle",
                          script_internal_call(internal_m2n_light_set_spot_inner_angle));
    reg.add_internal_call("internal_m2n_light_get_source_radius",
                          script_internal_call(internal_m2n_light_get_source_radius));
    reg.add_internal_call("internal_m2n_light_set_source_radius",
                          script_internal_call(internal_m2n_light_set_source_radius));
    reg.add_internal_call("internal_m2n_light_get_source_length",
                          script_internal_call(internal_m2n_light_get_source_length));
    reg.add_internal_call("internal_m2n_light_set_source_length",
                          script_internal_call(internal_m2n_light_set_source_length));
    reg.add_internal_call("internal_m2n_light_get_use_temperature",
                          script_internal_call(internal_m2n_light_get_use_temperature));
    reg.add_internal_call("internal_m2n_light_set_use_temperature",
                          script_internal_call(internal_m2n_light_set_use_temperature));
    reg.add_internal_call("internal_m2n_light_get_temperature",
                          script_internal_call(internal_m2n_light_get_temperature));
    reg.add_internal_call("internal_m2n_light_set_temperature",
                          script_internal_call(internal_m2n_light_set_temperature));
    reg.add_internal_call("internal_m2n_light_get_shadow_strength",
                          script_internal_call(internal_m2n_light_get_shadow_strength));
    reg.add_internal_call("internal_m2n_light_set_shadow_strength",
                          script_internal_call(internal_m2n_light_set_shadow_strength));
    reg.add_internal_call("internal_m2n_light_get_max_draw_distance",
                          script_internal_call(internal_m2n_light_get_max_draw_distance));
    reg.add_internal_call("internal_m2n_light_set_max_draw_distance",
                          script_internal_call(internal_m2n_light_set_max_draw_distance));
    reg.add_internal_call("internal_m2n_light_get_draw_distance_fade",
                          script_internal_call(internal_m2n_light_get_draw_distance_fade));
    reg.add_internal_call("internal_m2n_light_set_draw_distance_fade",
                          script_internal_call(internal_m2n_light_set_draw_distance_fade));
}

} // namespace unravel
