#pragma once
#include "inspector.h"

#include <engine/foliage/ecs/components/foliage_component.h>

namespace unravel
{

/**
 * @brief The Foliage component's inspector: its rows as reflected, under a Generate button while it has Generated
 * placement rules, which places their plants over its terrain (foliage_brush_service::generate). Its rules' rows learn
 * the terrain they grow on from it.
 */
struct inspector_foliage_component : public crtp_meta_type<inspector_foliage_component, inspector>
{
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom)
        -> inspect_result override;
};
REFLECT_INSPECTOR_INLINE(inspector_foliage_component, foliage_component)

/**
 * @brief A placement rule's inspector: its rows as reflected, the Layer row naming the terrain layer it grows on, or
 * saying why the rule places nothing (no terrain, a layer the terrain does not have, no type).
 */
struct inspector_foliage_placement_rule : public crtp_meta_type<inspector_foliage_placement_rule, inspector>
{
    auto inspect(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info, const entt::meta_custom& custom)
        -> inspect_result override;
};
REFLECT_INSPECTOR_INLINE(inspector_foliage_placement_rule, foliage_placement_rule)

} // namespace unravel
