#include "script_glue_common.h"
#include "script_bindings.h"

#include "../script_interop.h"

#include <engine/assets/asset_manager.h>
#include <engine/ecs/prefab.h>
#include <engine/engine.h>
#include <engine/physics/ecs/components/destructible_component.h>

#include <algorithm>
#include <cstdint>
#include <limits>

namespace unravel
{
// Named, not anonymous: the unity build joins sources and their anonymous namespaces.
namespace destructible_bindings
{

/// The asset of type @p T with @p uid; an empty handle for the nil uid, which a C# asset property set to null passes.
template<typename T>
auto get_asset_or_empty(const hpp::uuid& uid) -> asset_handle<T>
{
    return uid.is_nil() ? asset_handle<T>{} : engine::context().get_cached<asset_manager>().get_asset<T>(uid);
}

/// A count as a C# int: a count past its range reads as its largest value.
auto to_script_count(std::uint32_t count) -> int32_t
{
    return int32_t(std::min<std::uint32_t>(count, std::uint32_t(std::numeric_limits<int32_t>::max())));
}

auto internal_m2n_destructible_get_asset(entt::entity id) -> hpp::uuid
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        return comp->get_asset().uid();
    }
    return {};
}

void internal_m2n_destructible_set_asset(entt::entity id, const hpp::uuid& uid)
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        comp->set_asset(get_asset_or_empty<destructible>(uid));
    }
}

auto internal_m2n_destructible_get_mass(entt::entity id) -> float
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        return comp->get_mass();
    }
    return 0.0f;
}

void internal_m2n_destructible_set_mass(entt::entity id, float value)
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        comp->set_mass(value);
    }
}

auto internal_m2n_destructible_get_material(entt::entity id) -> hpp::uuid
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        return comp->get_material().uid();
    }
    return {};
}

void internal_m2n_destructible_set_material(entt::entity id, const hpp::uuid& uid)
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        comp->set_material(get_asset_or_empty<physics_material>(uid));
    }
}

auto internal_m2n_destructible_get_anchors(entt::entity id) -> uint8_t
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        return uint8_t(comp->get_anchors());
    }
    return 0;
}

void internal_m2n_destructible_set_anchors(entt::entity id, uint8_t value)
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        comp->set_anchors(destructible_anchors(value));
    }
}

auto internal_m2n_destructible_get_anchor_height(entt::entity id) -> float
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        return comp->get_anchor_height();
    }
    return 0.0f;
}

void internal_m2n_destructible_set_anchor_height(entt::entity id, float value)
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        comp->set_anchor_height(value);
    }
}

auto internal_m2n_destructible_get_impact_damage(entt::entity id) -> bool
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        return comp->get_impact_damage();
    }
    return false;
}

void internal_m2n_destructible_set_impact_damage(entt::entity id, bool value)
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        comp->set_impact_damage(value);
    }
}

auto internal_m2n_destructible_get_debris_delay(entt::entity id) -> float
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        return comp->get_debris_delay();
    }
    return 0.0f;
}

void internal_m2n_destructible_set_debris_delay(entt::entity id, float value)
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        comp->set_debris_delay(value);
    }
}

auto internal_m2n_destructible_get_debris_lifetime(entt::entity id) -> float
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        return comp->get_debris_lifetime();
    }
    return 0.0f;
}

void internal_m2n_destructible_set_debris_lifetime(entt::entity id, float value)
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        comp->set_debris_lifetime(value);
    }
}

auto internal_m2n_destructible_get_debris_shrink_time(entt::entity id) -> float
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        return comp->get_debris_shrink_time();
    }
    return 0.0f;
}

void internal_m2n_destructible_set_debris_shrink_time(entt::entity id, float value)
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        comp->set_debris_shrink_time(value);
    }
}

auto internal_m2n_destructible_get_small_debris_volume(entt::entity id) -> float
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        return comp->get_small_debris_volume();
    }
    return 0.0f;
}

void internal_m2n_destructible_set_small_debris_volume(entt::entity id, float value)
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        comp->set_small_debris_volume(value);
    }
}

auto internal_m2n_destructible_get_include_layers(entt::entity id) -> layer_mask
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        return comp->get_include_layers();
    }
    return {};
}

void internal_m2n_destructible_set_include_layers(entt::entity id, layer_mask mask)
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        comp->set_include_layers(mask);
    }
}

auto internal_m2n_destructible_get_exclude_layers(entt::entity id) -> layer_mask
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        return comp->get_exclude_layers();
    }
    return {};
}

void internal_m2n_destructible_set_exclude_layers(entt::entity id, layer_mask mask)
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        comp->set_exclude_layers(mask);
    }
}

auto internal_m2n_destructible_get_break_effect(entt::entity id) -> hpp::uuid
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        return comp->get_break_effect().uid();
    }
    return {};
}

void internal_m2n_destructible_set_break_effect(entt::entity id, const hpp::uuid& uid)
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        comp->set_break_effect(get_asset_or_empty<prefab>(uid));
    }
}

auto internal_m2n_destructible_get_break_effect_lifetime(entt::entity id) -> float
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        return comp->get_break_effect_lifetime();
    }
    return 0.0f;
}

void internal_m2n_destructible_set_break_effect_lifetime(entt::entity id, float value)
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        comp->set_break_effect_lifetime(value);
    }
}

auto internal_m2n_destructible_get_break_event_min_mass(entt::entity id) -> float
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        return comp->get_break_event_min_mass();
    }
    return 0.0f;
}

void internal_m2n_destructible_set_break_event_min_mass(entt::entity id, float value)
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        comp->set_break_event_min_mass(value);
    }
}

auto internal_m2n_destructible_get_interpolate(entt::entity id) -> bool
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        return comp->get_interpolate();
    }
    return false;
}

void internal_m2n_destructible_set_interpolate(entt::entity id, bool value)
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        comp->set_interpolate(value);
    }
}

auto internal_m2n_destructible_is_intact(entt::entity id) -> bool
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        return comp->is_intact();
    }
    return false;
}

auto internal_m2n_destructible_get_broken_bond_fraction(entt::entity id) -> float
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        return comp->get_broken_bond_fraction();
    }
    return 0.0f;
}

auto internal_m2n_destructible_get_piece_count(entt::entity id) -> int32_t
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        return to_script_count(comp->get_piece_count());
    }
    return 0;
}

auto internal_m2n_destructible_get_detached_piece_count(entt::entity id) -> int32_t
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        return to_script_count(comp->get_detached_piece_count());
    }
    return 0;
}

void internal_m2n_destructible_apply_damage(entt::entity id, const math::vec3& point, float impulse, float radius)
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        comp->apply_damage(point, impulse, radius);
    }
}

void internal_m2n_destructible_apply_damage_with_push(entt::entity id,
                                                      const math::vec3& point,
                                                      float impulse,
                                                      float radius,
                                                      const math::vec3& push)
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        comp->apply_damage(point, impulse, radius, push);
    }
}

void internal_m2n_destructible_apply_damage_per_area(entt::entity id,
                                                     const math::vec3& point,
                                                     float impulse_per_area,
                                                     float radius)
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        comp->apply_damage_per_area(point, impulse_per_area, radius);
    }
}

void internal_m2n_destructible_shatter(entt::entity id)
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        comp->shatter();
    }
}

void internal_m2n_destructible_repair(entt::entity id)
{
    if(auto comp = safe_get_component<destructible_component>(id))
    {
        comp->repair();
    }
}

} // namespace destructible_bindings

void register_destructible_component_script_bindings()
{
    APPLOG_TRACE("{}", __func__);
    using namespace destructible_bindings;
    auto reg = dotnet::internal_call_registry("Unravel.Core.DestructibleComponent");
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_get_asset);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_set_asset);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_get_mass);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_set_mass);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_get_material);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_set_material);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_get_anchors);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_set_anchors);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_get_anchor_height);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_set_anchor_height);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_get_impact_damage);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_set_impact_damage);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_get_debris_delay);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_set_debris_delay);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_get_debris_lifetime);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_set_debris_lifetime);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_get_debris_shrink_time);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_set_debris_shrink_time);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_get_small_debris_volume);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_set_small_debris_volume);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_get_include_layers);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_set_include_layers);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_get_exclude_layers);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_set_exclude_layers);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_get_break_effect);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_set_break_effect);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_get_break_effect_lifetime);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_set_break_effect_lifetime);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_get_break_event_min_mass);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_set_break_event_min_mass);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_get_interpolate);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_set_interpolate);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_is_intact);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_get_broken_bond_fraction);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_get_piece_count);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_get_detached_piece_count);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_apply_damage);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_apply_damage_with_push);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_apply_damage_per_area);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_shatter);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_destructible_repair);
}

} // namespace unravel
