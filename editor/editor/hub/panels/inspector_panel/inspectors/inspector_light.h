#pragma once
#include "inspector.h"

#include <engine/rendering/ecs/components/light_component.h>
#include <engine/rendering/ecs/components/reflection_probe_component.h>

namespace unravel
{

struct inspector_light_component : public crtp_meta_type<inspector_light_component, inspector>
{
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;
};

REFLECT_INSPECTOR_INLINE(inspector_light_component, light_component)

/// A Skylight: its properties, with a note on its Cloud Wind direction in a scene whose Wind sets the way the clouds
/// drift.
struct inspector_skylight_component : public crtp_meta_type<inspector_skylight_component, inspector>
{
    auto inspect(rtti::context& ctx,
                 entt::meta_any& var,
                 const meta_any_proxy& var_proxy,
                 const var_info& info,
                 const entt::meta_custom& custom) -> inspect_result override;
};

REFLECT_INSPECTOR_INLINE(inspector_skylight_component, skylight_component)

} // namespace unravel
