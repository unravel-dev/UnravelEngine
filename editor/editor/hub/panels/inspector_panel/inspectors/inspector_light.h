#pragma once
#include "inspector.h"

#include <engine/rendering/ecs/components/fog_component.h>
#include <engine/rendering/ecs/components/light_component.h>
#include <engine/rendering/ecs/components/reflection_probe_component.h>

namespace unravel
{

struct inspector_light_component : public crtp_meta_type<inspector_light_component, inspector>
{
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom) -> inspect_result override;
};

REFLECT_INSPECTOR_INLINE(inspector_light_component, light_component)

/**
 * @brief The value of a color temperature's row, a number in Kelvin: a slider over the colors of its range and a menu
 * of known light sources. In a row whose checkbox is off (row_toggle) the slider is dimmed and a click on it turns the
 * temperature on, and so does picking a light source.
 * @param custom The property's attributes: "min" and "max" are the range, above 0, and "format" how the number shows.
 */
auto inspect_color_temperature(float& kelvin, const entt::meta_custom& custom) -> inspect_result;

/**
 * @brief A directional light's cascades: under the section's title, a bar over the light's Shadow Distance split into its
 * cascades in the colors of the light's coverage view, whose boundaries drag the splits and the start of the last
 * cascade's fade (Fade Distance), then the rows.
 */
struct inspector_directional_shadowmap_params
    : public crtp_meta_type<inspector_directional_shadowmap_params, inspector>
{
    /// The rows line up with the light's other rows.
    auto is_block() const -> bool override
    {
        return true;
    }

    /// The bar's row and the reflected rows, by name.
    auto holds_row_name(const entt::meta_any& value, const std::string& lowercase_text) const -> bool override;

    /// The parameters draw their section title as a sub-object does, and no row of their own.
    void before_inspect(const entt::meta_data& prop, const entt::meta_any& object) override;
    void after_inspect(const entt::meta_data& prop, const entt::meta_any& object) override;

    auto inspect(rtti::context& ctx,
                 entt::meta_any& var,
                 const meta_any_proxy& var_proxy,
                 const var_info& info,
                 const entt::meta_custom& custom) -> inspect_result override;

private:
    /// The section title before_inspect found for the property being drawn; empty for none.
    std::string title_;
};

REFLECT_INSPECTOR_INLINE(inspector_directional_shadowmap_params, light::directional_shadowmap_params)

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

/// A Fog: its properties, with a note on its Volumetric row in a scene that runs global illumination while the fog is
/// not volumetric.
struct inspector_fog_component : public crtp_meta_type<inspector_fog_component, inspector>
{
    auto inspect(rtti::context& ctx,
                 entt::meta_any& var,
                 const meta_any_proxy& var_proxy,
                 const var_info& info,
                 const entt::meta_custom& custom) -> inspect_result override;
};

REFLECT_INSPECTOR_INLINE(inspector_fog_component, fog_component)

} // namespace unravel
