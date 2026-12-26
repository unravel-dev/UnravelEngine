#include "light_component.h"

#include <engine/rendering/shadow.h>

namespace unravel
{
namespace
{
/// Whether shadow maps made for @p current suit @p next: as many of them, of the same kind and size.
auto are_shadow_maps_kept(const light& current, const light& next) -> bool
{
    return current.type == next.type && current.shadow_params.type == next.shadow_params.type &&
           current.shadow_params.resolution == next.shadow_params.resolution &&
           current.directional_shadow_params.num_splits == next.directional_shadow_params.num_splits;
}
} // namespace

auto light_component::is_enabled() const -> bool
{
    return enabled_;
}

void light_component::set_enabled(bool enabled)
{
    enabled_ = enabled;
}

const light& light_component::get_light() const
{
    return light_;
}

void light_component::set_light(const light& l)
{
    if(!are_shadow_maps_kept(light_, l))
    {
        // Freed here, in view or not: only a view that draws the light's shadows makes the new ones.
        release_shadowmap_generator();
    }
    light_ = l;
}

auto light_component::get_linear_color() const -> math::vec3
{
    return light_.get_linear_color() * atmosphere_transmittance_;
}

void light_component::set_atmosphere_transmittance(const math::vec3& transmittance)
{
    atmosphere_transmittance_ = transmittance;
}

auto light_component::get_bounds_sphere() const -> math::bsphere
{
    // Local space and direction free: a spot light gets its whole range around the origin.
    if(light_.type == light_type::spot)
    {
        return math::bsphere(math::vec3(0.0f, 0.0f, 0.0f), light_.spot_data.get_range());
    }
    return light_.compute_world_bounds_sphere(math::vec3(0.0f, 0.0f, 0.0f), math::vec3(0.0f, 0.0f, 1.0f));
}

auto light_component::get_light_frame(const math::transform& global) -> math::transform
{
    // A decomposed mirror is a negative scale on every axis with the flip folded into the rotation: a unit scale of
    // the same signs keeps each axis pointing where the global transform sends it. A zero scale counts as positive.
    const auto& scale = global.get_scale();
    const auto unit_sign = [](float value)
    {
        return value < 0.0f ? -1.0f : 1.0f;
    };
    math::transform frame = global;
    frame.set_scale(unit_sign(scale.x), unit_sign(scale.y), unit_sign(scale.z));
    return frame;
}

auto light_component::get_world_bounds_sphere(const math::transform& world_transform) const -> math::bsphere
{
    const auto frame = get_light_frame(world_transform);
    return light_.compute_world_bounds_sphere(frame.get_position(), frame.z_unit_axis());
}

auto light_component::get_bounds() const -> math::bbox
{
    auto sphere = get_bounds_sphere();
    math::bbox result;
    result.from_sphere(sphere.position, sphere.radius);
    return result;
}

int light_component::compute_projected_sphere_rect(irect32_t& rect,
                                                   const math::vec3& light_position,
                                                   const math::vec3& light_direction,
                                                   const math::vec3& view_origin,
                                                   const math::transform& view,
                                                   const math::transform& proj)
{
    if(light_.type == light_type::directional)
    {
        return 1;
    }
    const auto sphere = light_.compute_world_bounds_sphere(light_position, light_direction);
    return math::compute_projected_sphere_rect(rect.left,
                                               rect.right,
                                               rect.top,
                                               rect.bottom,
                                               sphere.position,
                                               sphere.radius,
                                               view_origin,
                                               view,
                                               proj);
}

auto light_component::get_shadowmap_generator() const -> const shadow::shadowmap_generator*
{
    return shadowmap_generator_.get();
}

auto light_component::find_shadow_map() const -> const shadow::shadowmap_generator*
{
    const bool is_readable = light_.draws_shadows() && shadowmap_generator_ && shadowmap_generator_->has_shadow_map();
    return is_readable ? shadowmap_generator_.get() : nullptr;
}

auto light_component::acquire_shadowmap_generator(const std::shared_ptr<shadow::shadow_resources>& resources)
    -> shadow::shadowmap_generator&
{
    if(!shadowmap_generator_)
    {
        shadowmap_generator_ = std::make_shared<shadow::shadowmap_generator>(resources);
    }
    return *shadowmap_generator_;
}

void light_component::release_shadowmap_generator()
{
    shadowmap_generator_.reset();
}

auto skylight_component::get_mode() const noexcept -> const sky_mode&
{
    return mode_;
}
void skylight_component::set_mode(const sky_mode& mode)
{
    mode_ = mode;
}

auto skylight_component::get_atmosphere_sun() const noexcept -> bool
{
    return atmosphere_sun_;
}

void skylight_component::set_atmosphere_sun(bool enabled)
{
    atmosphere_sun_ = enabled;
}

auto skylight_component::get_turbidity() const noexcept -> float
{
    return turbidity_;
}

void skylight_component::set_turbidity(float turbidity)
{
    turbidity_ = math::clamp(turbidity, 1.9f, 10.0f);
}

auto skylight_component::get_cloud_mode() const noexcept -> skylight_component::cloud_mode
{
    return cloud_mode_;
}

void skylight_component::set_cloud_mode(cloud_mode mode)
{
    cloud_mode_ = mode;
}

auto skylight_component::get_cloud_coverage() const noexcept -> float
{
    return cloud_coverage_;
}

void skylight_component::set_cloud_coverage(float coverage)
{
    cloud_coverage_ = math::clamp(coverage, 0.0f, 1.0f);
}

auto skylight_component::get_cloud_base_altitude() const noexcept -> float
{
    return cloud_base_altitude_;
}

void skylight_component::set_cloud_base_altitude(float altitude)
{
    cloud_base_altitude_ = math::max(altitude, 100.0f);
}

auto skylight_component::get_cloud_thickness() const noexcept -> float
{
    return cloud_thickness_;
}

void skylight_component::set_cloud_thickness(float thickness)
{
    cloud_thickness_ = math::clamp(thickness, 100.0f, 100000.0f);
}

auto skylight_component::get_cloud_size() const noexcept -> float
{
    return cloud_size_;
}

void skylight_component::set_cloud_size(float size)
{
    cloud_size_ = math::clamp(size, 100.0f, 1000000.0f);
}

auto skylight_component::get_cloud_softness() const noexcept -> float
{
    return cloud_softness_;
}

void skylight_component::set_cloud_softness(float softness)
{
    cloud_softness_ = math::clamp(softness, 0.01f, 0.8f);
}

auto skylight_component::get_cloud_detail_erode() const noexcept -> float
{
    return cloud_detail_erode_;
}

void skylight_component::set_cloud_detail_erode(float erode)
{
    cloud_detail_erode_ = math::clamp(erode, 0.0f, 2.0f);
}

auto skylight_component::get_cloud_macro_variation() const noexcept -> float
{
    return cloud_macro_variation_;
}

void skylight_component::set_cloud_macro_variation(float variation)
{
    cloud_macro_variation_ = math::clamp(variation, 0.0f, 1.5f);
}

auto skylight_component::get_cloud_speed() const noexcept -> float
{
    return cloud_speed_;
}

void skylight_component::set_cloud_speed(float speed)
{
    cloud_speed_ = math::clamp(speed, 0.0f, 200.0f);
}

auto skylight_component::get_cloud_wind_direction() const noexcept -> float
{
    return cloud_wind_direction_;
}

void skylight_component::set_cloud_wind_direction(float degrees)
{
    cloud_wind_direction_ = math::mod(degrees, 360.0f);
}

auto skylight_component::get_cloud_density() const noexcept -> float
{
    return cloud_density_;
}

void skylight_component::set_cloud_density(float density)
{
    cloud_density_ = math::max(density, 0.0f);
}

auto skylight_component::get_cloud_shadow_strength() const noexcept -> float
{
    return cloud_shadow_strength_;
}

void skylight_component::set_cloud_shadow_strength(float strength)
{
    cloud_shadow_strength_ = math::clamp(strength, 0.02f, 1.0f);
}

auto skylight_component::get_cloud_brightness() const noexcept -> float
{
    return cloud_brightness_;
}

void skylight_component::set_cloud_brightness(float brightness)
{
    cloud_brightness_ = math::clamp(brightness, 0.1f, 4.0f);
}

auto skylight_component::get_cloud_world_space_altitude() const noexcept -> bool
{
    return cloud_world_space_altitude_;
}

void skylight_component::set_cloud_world_space_altitude(bool enabled)
{
    cloud_world_space_altitude_ = enabled;
}

auto skylight_component::get_cloud_shadows() const noexcept -> bool
{
    return cloud_shadows_;
}

void skylight_component::set_cloud_shadows(bool enabled)
{
    cloud_shadows_ = enabled;
}

auto skylight_component::get_cloud_shadow_opacity() const noexcept -> float
{
    return cloud_shadow_opacity_;
}

void skylight_component::set_cloud_shadow_opacity(float opacity)
{
    cloud_shadow_opacity_ = math::clamp(opacity, 0.0f, 1.0f);
}

auto skylight_component::get_irradiance_intensity() const noexcept -> float
{
    return irradiance_intensity_;
}

void skylight_component::set_irradiance_intensity(float intensity)
{
    irradiance_intensity_ = math::max(intensity, 0.0f);
}

auto skylight_component::get_irradiance_tint() const noexcept -> const math::color&
{
    return irradiance_tint_;
}

void skylight_component::set_irradiance_tint(const math::color& color)
{
    irradiance_tint_ = color;
}

auto skylight_component::get_irradiance_quality() const noexcept -> irradiance_quality
{
    return irradiance_quality_;
}

void skylight_component::set_irradiance_quality(irradiance_quality quality)
{
    irradiance_quality_ = quality;
}

auto skylight_component::get_irradiance_use_sky() const noexcept -> bool
{
    return irradiance_use_sky_;
}

void skylight_component::set_irradiance_use_sky(bool use_sky)
{
    irradiance_use_sky_ = use_sky;
}

auto skylight_component::get_sky_brightness() const noexcept -> float
{
    return sky_brightness_;
}

void skylight_component::set_sky_brightness(float brightness)
{
    sky_brightness_ = math::max(brightness, 0.0f);
}

} // namespace unravel
