#include "destructible_component.h"

#include <algorithm>
#include <cmath>

namespace unravel
{
// Named, not anonymous: the unity build joins sources and their anonymous namespaces.
namespace destructible_component_detail
{
/// The lightest an object may be, in kilograms: a body needs mass to move.
constexpr float min_object_mass = 0.01f;
/// Damage requests one step keeps; past it a request replaces the weakest one when it is stronger.
constexpr std::size_t max_damage_requests = 256;

auto finite_at_least(float value, float lowest, float fallback) -> float
{
    return std::isfinite(value) ? std::max(value, lowest) : fallback;
}
} // namespace destructible_component_detail

void destructible_component::on_create_component(entt::registry& r, entt::entity e)
{
    entt::handle entity(r, e);
    auto& component = entity.get<destructible_component>();
    component.set_owner(entity);
    component.reset_runtime_state();
}

void destructible_component::on_destroy_component(entt::registry& /*r*/, entt::entity /*e*/)
{
}

void destructible_component::set_asset(const asset_handle<destructible>& asset)
{
    if(asset_ == asset)
    {
        return;
    }
    asset_ = asset;
    settings_dirty_ = true;
}

auto destructible_component::get_asset() const noexcept -> const asset_handle<destructible>&
{
    return asset_;
}

void destructible_component::set_mass(float mass)
{
    using namespace destructible_component_detail;
    mass_ = finite_at_least(mass, min_object_mass, min_object_mass);
    settings_dirty_ = true;
}

auto destructible_component::get_mass() const noexcept -> float
{
    return mass_;
}

void destructible_component::set_material(const asset_handle<physics_material>& material)
{
    material_ = material;
    settings_dirty_ = true;
}

auto destructible_component::get_material() const noexcept -> const asset_handle<physics_material>&
{
    return material_;
}

void destructible_component::set_anchors(destructible_anchors anchors)
{
    anchors_ = anchors <= destructible_anchors::static_contact ? anchors : destructible_anchors::bottom;
    settings_dirty_ = true;
}

auto destructible_component::get_anchors() const noexcept -> destructible_anchors
{
    return anchors_;
}

void destructible_component::set_anchor_height(float height)
{
    using namespace destructible_component_detail;
    anchor_height_ = finite_at_least(height, 0.0f, 0.0f);
}

auto destructible_component::get_anchor_height() const noexcept -> float
{
    return anchor_height_;
}

void destructible_component::set_impact_damage(bool enabled)
{
    impact_damage_ = enabled;
    settings_dirty_ = true;
}

auto destructible_component::get_impact_damage() const noexcept -> bool
{
    return impact_damage_;
}

void destructible_component::set_debris_delay(float seconds)
{
    using namespace destructible_component_detail;
    debris_delay_ = finite_at_least(seconds, 0.0f, 0.0f);
}

auto destructible_component::get_debris_delay() const noexcept -> float
{
    return debris_delay_;
}

void destructible_component::set_debris_lifetime(float seconds)
{
    using namespace destructible_component_detail;
    debris_lifetime_ = finite_at_least(seconds, 0.0f, 0.0f);
}

auto destructible_component::get_debris_lifetime() const noexcept -> float
{
    return debris_lifetime_;
}

void destructible_component::set_debris_shrink_time(float seconds)
{
    using namespace destructible_component_detail;
    debris_shrink_time_ = finite_at_least(seconds, 0.0f, 0.0f);
}

auto destructible_component::get_debris_shrink_time() const noexcept -> float
{
    return debris_shrink_time_;
}

void destructible_component::set_small_debris_volume(float volume)
{
    using namespace destructible_component_detail;
    small_debris_volume_ = finite_at_least(volume, 0.0f, 0.0f);
}

auto destructible_component::get_small_debris_volume() const noexcept -> float
{
    return small_debris_volume_;
}

void destructible_component::set_include_layers(layer_mask mask)
{
    include_layers_ = mask;
    settings_dirty_ = true;
}

auto destructible_component::get_include_layers() const noexcept -> layer_mask
{
    return include_layers_;
}

void destructible_component::set_exclude_layers(layer_mask mask)
{
    exclude_layers_ = mask;
    settings_dirty_ = true;
}

auto destructible_component::get_exclude_layers() const noexcept -> layer_mask
{
    return exclude_layers_;
}

auto destructible_component::get_collision_mask() const noexcept -> layer_mask
{
    return layer_mask{include_layers_.mask & ~exclude_layers_.mask};
}

void destructible_component::set_break_effect(const asset_handle<prefab>& effect)
{
    break_effect_ = effect;
}

auto destructible_component::get_break_effect() const noexcept -> const asset_handle<prefab>&
{
    return break_effect_;
}

void destructible_component::set_break_effect_lifetime(float seconds)
{
    using namespace destructible_component_detail;
    break_effect_lifetime_ = finite_at_least(seconds, 0.0f, 0.0f);
}

auto destructible_component::get_break_effect_lifetime() const noexcept -> float
{
    return break_effect_lifetime_;
}

void destructible_component::set_break_event_min_mass(float mass)
{
    using namespace destructible_component_detail;
    break_event_min_mass_ = finite_at_least(mass, 0.0f, 0.0f);
}

auto destructible_component::get_break_event_min_mass() const noexcept -> float
{
    return break_event_min_mass_;
}

void destructible_component::set_interpolate(bool interpolate)
{
    interpolate_ = interpolate;
}

auto destructible_component::get_interpolate() const noexcept -> bool
{
    return interpolate_;
}

void destructible_component::apply_damage(const math::vec3& point, float impulse, float radius, const math::vec3& push)
{
    destructible_damage_request request;
    request.point = point;
    request.amount = impulse;
    request.radius = radius;
    if(std::isfinite(push.x) && std::isfinite(push.y) && std::isfinite(push.z))
    {
        request.push = push;
    }
    queue_damage(request);
}

void destructible_component::apply_damage_per_area(const math::vec3& point,
                                                   float impulse_per_area,
                                                   float radius,
                                                   float full_radius)
{
    destructible_damage_request request;
    request.point = point;
    request.amount = impulse_per_area;
    request.radius = radius;
    request.full_radius = full_radius;
    request.per_area = true;
    queue_damage(request);
}

void destructible_component::queue_damage(const destructible_damage_request& request)
{
    const bool is_finite = std::isfinite(request.point.x) && std::isfinite(request.point.y) &&
                           std::isfinite(request.point.z) && std::isfinite(request.amount) &&
                           std::isfinite(request.radius) && std::isfinite(request.full_radius) &&
                           std::isfinite(request.push.x) &&
                           std::isfinite(request.push.y) && std::isfinite(request.push.z);
    if(!is_finite || request.amount <= 0.0f)
    {
        return;
    }
    if(damage_requests_.size() < destructible_component_detail::max_damage_requests)
    {
        damage_requests_.push_back(request);
        return;
    }
    auto weakest = std::min_element(damage_requests_.begin(),
                                    damage_requests_.end(),
                                    [](const destructible_damage_request& a, const destructible_damage_request& b)
                                    {
                                        return a.amount < b.amount;
                                    });
    if(weakest->amount < request.amount)
    {
        *weakest = request;
    }
}

void destructible_component::shatter()
{
    shatter_requested_ = true;
}

void destructible_component::repair()
{
    repair_requested_ = true;
    shatter_requested_ = false;
    damage_requests_.clear();
}

auto destructible_component::is_intact() const -> bool
{
    return !runtime_ || runtime_->graph.is_intact();
}

auto destructible_component::get_broken_bond_fraction() const -> float
{
    if(!runtime_ || runtime_->graph.get_bond_count() == 0)
    {
        return 0.0f;
    }
    return float(runtime_->graph.get_broken_bond_count()) / float(runtime_->graph.get_bond_count());
}

auto destructible_component::get_loaded_asset() const -> std::shared_ptr<destructible>
{
    auto loaded = asset_ ? asset_.try_get() : nullptr;
    return loaded && loaded->has_pieces() ? loaded : nullptr;
}

auto destructible_component::get_shown_asset() const -> std::shared_ptr<destructible>
{
    if(runtime_ && runtime_->asset)
    {
        return runtime_->asset;
    }
    return get_loaded_asset();
}

auto destructible_component::get_piece_count() const -> std::uint32_t
{
    const auto shown = get_shown_asset();
    return shown ? std::uint32_t(shown->pieces.size()) : 0u;
}

auto destructible_component::get_detached_piece_count() const -> std::uint32_t
{
    return runtime_ ? runtime_->count_broken_off().pieces : 0u;
}

auto destructible_component::get_runtime() const noexcept -> const std::shared_ptr<destructible_runtime>&
{
    return runtime_;
}

void destructible_component::set_runtime(std::shared_ptr<destructible_runtime> runtime)
{
    runtime_ = std::move(runtime);
}

void destructible_component::take_damage_requests(std::vector<destructible_damage_request>& taken)
{
    taken.clear();
    taken.swap(damage_requests_);
}

auto destructible_component::is_shatter_requested() const noexcept -> bool
{
    return shatter_requested_;
}

void destructible_component::drop_damage_requests() noexcept
{
    damage_requests_.clear();
    shatter_requested_ = false;
}

auto destructible_component::has_damage_requests() const noexcept -> bool
{
    return !damage_requests_.empty();
}

auto destructible_component::take_shatter_request() noexcept -> bool
{
    return std::exchange(shatter_requested_, false);
}

auto destructible_component::take_repair_request() noexcept -> bool
{
    return std::exchange(repair_requested_, false);
}

auto destructible_component::are_settings_dirty() const noexcept -> bool
{
    return settings_dirty_;
}

void destructible_component::set_settings_dirty(bool dirty) noexcept
{
    settings_dirty_ = dirty;
}

void destructible_component::reset_runtime_state()
{
    runtime_.reset();
    damage_requests_.clear();
    shatter_requested_ = false;
    repair_requested_ = false;
    settings_dirty_ = true;
}

} // namespace unravel
