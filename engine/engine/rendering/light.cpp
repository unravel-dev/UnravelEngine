#include "light.h"

#include <algorithm>

namespace unravel
{
namespace
{
/// A directional light has no extent; its bounds only have to swallow any scene.
constexpr float DIRECTIONAL_LIGHT_BOUNDS_RADIUS = 999999999.0f;
/// The bounding sphere of a spot cone is derived for half angles below a right angle.
constexpr float MAX_SPOT_HALF_ANGLE_DEGREES = 89.0f;
/// Keeps the outer cone strictly wider than the inner one.
constexpr float MIN_SPOT_CONE_SPREAD_RADIANS = 0.001f;
/// outer_angle / inner_angle are FULL cone angles (the lighting shaders, the GI light buffer,
/// the shadow projection and the light gizmo all halve them).
constexpr float SPOT_FULL_TO_HALF_ANGLE = 0.5f;
/// PCF filter radius in shadow map texels at PCF offset 1, at least one texel.
constexpr float PCF_RADIUS_TEXELS_PER_OFFSET = 2.0f;
constexpr float PCF_MIN_RADIUS_TEXELS = 1.0f;
/// Point lights pack four tetrahedron faces into one map and filter each at this fraction of the radius.
constexpr float PCF_POINT_FACE_RADIUS_SCALE = 0.25f;
/// A tent of N texels stands in for a filter disk of radius (N - 1) / 2: radii below these pick the 3x3 and the 5x5
/// tent, larger ones the 7x7.
constexpr float PCF_TENT3_MAX_RADIUS_TEXELS = 1.5f;
constexpr float PCF_TENT5_MAX_RADIUS_TEXELS = 2.5f;
/// The disk radius the 3x3 tent stands in for.
constexpr float PCF_TENT3_RADIUS_TEXELS = 1.0f;

/// Shorter fades than this, in metres, switch the light off at its draw distance.
constexpr float MIN_DRAW_DISTANCE_FADE = 1.0e-3f;

/// The color temperature a light is white at: the daylight that the white of a screen stands for.
constexpr float WHITE_TEMPERATURE = 6500.0f;

/**
 * The linear color of a body glowing at @p kelvin: the chromaticity from Krystek's fit of the Planckian locus in
 * CIE 1960 (u, v), which holds from 1000 K to 15000 K. The channel a warm color has outside sRGB's gamut is 0.
 */
auto compute_glow_color(float kelvin) -> math::vec3
{
    const float t = math::clamp(kelvin, light::min_temperature, light::max_temperature);
    const float u = (0.860117757f + 1.54118254e-4f * t + 1.28641212e-7f * t * t) /
                    (1.0f + 8.42420235e-4f * t + 7.08145163e-7f * t * t);
    const float v = (0.317398726f + 4.22806245e-5f * t + 4.20481691e-8f * t * t) /
                    (1.0f - 2.89741816e-5f * t + 1.61456053e-7f * t * t);
    // CIE 1960 (u, v) to xy, then to XYZ of luminance 1.
    const float denominator = 2.0f * u - 8.0f * v + 4.0f;
    const float x = 3.0f * u / denominator;
    const float y = 2.0f * v / denominator;
    const float X = x / y;
    const float Z = (1.0f - x - y) / y;
    const math::vec3 color(3.2404542f * X - 1.5371385f - 0.4985314f * Z,
                           -0.9692660f * X + 1.8760108f + 0.0415560f * Z,
                           0.0556434f * X - 0.2040259f + 1.0572252f * Z);
    return math::max(color, math::vec3(0.0f));
}

/// What a light of @p kelvin multiplies its color by: white at WHITE_TEMPERATURE, and of luminance 1 at every
/// temperature, so the temperature never changes how bright the light is.
auto compute_temperature_color(float kelvin) -> math::vec3
{
    static const math::vec3 white = compute_glow_color(WHITE_TEMPERATURE);
    const math::vec3 color = compute_glow_color(kelvin) / white;
    return color / math::color::get_luminance(color);
}

/// The PCF filter radius in texels per unit of PCF offset on @p l's shadow map faces.
auto get_pcf_radius_texels_per_offset(const light& l) -> float
{
    const float face_scale = l.type == light_type::point ? PCF_POINT_FACE_RADIUS_SCALE : 1.0f;
    return PCF_RADIUS_TEXELS_PER_OFFSET * face_scale;
}
} // namespace

auto light::compute_world_bounds_sphere(const math::vec3& position, const math::vec3& direction) const -> math::bsphere
{
    if(type == light_type::point)
    {
        return math::bsphere(position, point_data.range);
    }
    if(type == light_type::directional)
    {
        return math::bsphere(position, DIRECTIONAL_LIGHT_BOUNDS_RADIUS);
    }
    const float range = spot_data.get_range();
    const float inner_half_angle =
        math::radians(math::clamp(spot_data.get_inner_angle() * SPOT_FULL_TO_HALF_ANGLE, 0.0f, MAX_SPOT_HALF_ANGLE_DEGREES));
    const float outer_half_angle = math::clamp(math::radians(spot_data.get_outer_angle() * SPOT_FULL_TO_HALF_ANGLE),
                                               inner_half_angle + MIN_SPOT_CONE_SPREAD_RADIANS,
                                               math::radians(MAX_SPOT_HALF_ANGLE_DEGREES) + MIN_SPOT_CONE_SPREAD_RADIANS);
    // Centred halfway down the axis; the law of cosines gives the distance from there to the
    // rim of the cone's far cap, the farthest point of the lit volume.
    const float radius = math::sqrt(1.25f * range * range - range * range * math::cos(outer_half_angle));
    return math::bsphere(position + 0.5f * range * direction, radius);
}

auto light::get_linear_color() const -> math::vec3
{
    // The picker's colors are sRGB-encoded.
    const auto linear = color.to_linear();
    const math::vec3 picked(linear.value.r, linear.value.g, linear.value.b);
    return use_temperature ? picked * compute_temperature_color(temperature) : picked;
}

auto light::get_display_color() const -> math::color
{
    const math::vec3 linear = get_linear_color();
    const math::vec3 shown = linear / math::max(1.0f, math::max(linear.x, math::max(linear.y, linear.z)));
    return math::color(shown.x, shown.y, shown.z, color.value.a).to_srgb();
}

auto light::draws_shadows() const -> bool
{
    return casts_shadows && shadow_params.strength > 0.0f;
}

auto light::compute_draw_fade(const math::vec3& position, const math::vec3& eye) const -> float
{
    // Most lights have no draw distance: none of them pays for the distance.
    if(type == light_type::directional || max_draw_distance <= 0.0f)
    {
        return 1.0f;
    }
    const float fade = math::max(draw_distance_fade, MIN_DRAW_DISTANCE_FADE);
    return math::clamp((max_draw_distance - math::distance(position, eye)) / fade, 0.0f, 1.0f);
}

void light::fade_for_camera(const math::vec3& position, const math::vec3& eye)
{
    intensity *= compute_draw_fade(position, eye);
}

auto light::compute_source_axis(const math::vec3& world_y_axis) const -> math::vec3
{
    if(type == light_type::directional)
    {
        return math::vec3(0.0f);
    }
    return world_y_axis * source_length;
}

void light::spot::set_range(float r)
{
    if(r < 0)
        r = 0;

    range = r;
}

void light::spot::set_outer_angle(float angle)
{
    if(angle < inner_angle)
        angle = inner_angle;

    outer_angle = angle;
}

void light::spot::set_inner_angle(float angle)
{
    if(angle > outer_angle)
        angle = outer_angle;

    inner_angle = angle;
}

auto get_pcf_kernel(const light& l) -> pcf_kernel
{
    const float offset = std::max(l.shadow_params.pcf.x_offset, l.shadow_params.pcf.y_offset);
    const float radius_texels = std::max(get_pcf_radius_texels_per_offset(l) * offset, PCF_MIN_RADIUS_TEXELS);
    if(radius_texels < PCF_TENT3_MAX_RADIUS_TEXELS)
    {
        return pcf_kernel::tent3;
    }
    return radius_texels < PCF_TENT5_MAX_RADIUS_TEXELS ? pcf_kernel::tent5 : pcf_kernel::tent7;
}

void narrow_pcf_to_tent3(light& l)
{
    const float max_offset = PCF_TENT3_RADIUS_TEXELS / get_pcf_radius_texels_per_offset(l);
    l.shadow_params.pcf.x_offset = std::min(l.shadow_params.pcf.x_offset, max_offset);
    l.shadow_params.pcf.y_offset = std::min(l.shadow_params.pcf.y_offset, max_offset);
}
} // namespace unravel
