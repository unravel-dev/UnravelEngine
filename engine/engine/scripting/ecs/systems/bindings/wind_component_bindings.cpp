#include "script_glue_common.h"
#include "script_bindings.h"

#include "../script_interop.h"

#include <engine/rendering/ecs/components/wind_component.h>

namespace unravel
{
namespace
{

/// The value of @p Field of the Wind on @p id; 0 without one.
template<float wind_component::*Field>
auto internal_m2n_wind_get(entt::entity id) -> float
{
    if(auto comp = safe_get_component<wind_component>(id))
    {
        return comp->*Field;
    }
    return 0.0f;
}

/// Sets @p Field of the Wind on @p id; the renderer keeps each value in its range as it reads it.
template<float wind_component::*Field>
void internal_m2n_wind_set(entt::entity id, float value)
{
    if(auto comp = safe_get_component<wind_component>(id))
    {
        comp->*Field = value;
    }
}

} // namespace

void register_wind_component_script_bindings()
{
    auto reg = dotnet::internal_call_registry("Unravel.Core.WindComponent");
    reg.add_internal_call("internal_m2n_wind_get_direction", script_internal_call(internal_m2n_wind_get<&wind_component::direction>));
    reg.add_internal_call("internal_m2n_wind_set_direction", script_internal_call(internal_m2n_wind_set<&wind_component::direction>));
    reg.add_internal_call("internal_m2n_wind_get_speed", script_internal_call(internal_m2n_wind_get<&wind_component::speed>));
    reg.add_internal_call("internal_m2n_wind_set_speed", script_internal_call(internal_m2n_wind_set<&wind_component::speed>));
    reg.add_internal_call("internal_m2n_wind_get_gust_strength", script_internal_call(internal_m2n_wind_get<&wind_component::gust_strength>));
    reg.add_internal_call("internal_m2n_wind_set_gust_strength", script_internal_call(internal_m2n_wind_set<&wind_component::gust_strength>));
    reg.add_internal_call("internal_m2n_wind_get_gust_size", script_internal_call(internal_m2n_wind_get<&wind_component::gust_size>));
    reg.add_internal_call("internal_m2n_wind_set_gust_size", script_internal_call(internal_m2n_wind_set<&wind_component::gust_size>));
    reg.add_internal_call("internal_m2n_wind_get_turbulence", script_internal_call(internal_m2n_wind_get<&wind_component::turbulence>));
    reg.add_internal_call("internal_m2n_wind_set_turbulence", script_internal_call(internal_m2n_wind_set<&wind_component::turbulence>));
}

} // namespace unravel
