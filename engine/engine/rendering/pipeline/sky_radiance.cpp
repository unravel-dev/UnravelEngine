#include "sky_radiance.h"

#include <engine/rendering/default_textures.h>

namespace unravel
{
namespace rendering
{

void sky_radiance_uniforms::cache_uniforms()
{
    cache_uniform(nullptr, u_mode, "u_mode", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_irradiance_tint_intensity, "u_irradiance_tint_intensity", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_sun_direction, "u_sun_direction", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_sky_luminance_xyz, "u_sky_luminance_xyz", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_exposition, "u_exposition", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, u_perez_coeff, "u_perez_coeff", bgfx::UniformType::Vec4, 5);
    cache_uniform(nullptr, s_env, "s_env", bgfx::UniformType::Sampler);
    cache_uniform(nullptr, s_cloudShadow, "s_cloudShadow", bgfx::UniformType::Sampler);
}

void sky_radiance_uniforms::submit(const sky_radiance& sky, uint8_t environment_stage, uint8_t cloud_stage) const
{
    const math::vec4 mode(float(static_cast<int>(sky.mode)),
                          sky.sun_weight,
                          sky.cloud_shadow ? 1.0f : 0.0f,
                          sky.perez_mean_luminance);
    const math::vec4 exposition(sky.exposition, 0.0f, 0.0f, 0.0f);
    gfx::set_uniform(u_mode, mode);
    gfx::set_uniform(u_irradiance_tint_intensity, sky.tint_intensity);
    gfx::set_uniform(u_exposition, exposition);
    gfx::set_uniform(u_sun_direction, sky.sun_direction);
    gfx::set_uniform(u_sky_luminance_xyz, sky.sky_luminance_xyz);
    gfx::set_uniform(u_perez_coeff, &sky.perez_coeff[0][0], uint16_t(sky.perez_coeff.size()));
    // The cubemap is declared whatever the mode, and D3D11 flags an empty sampler slot on every dispatch.
    const auto& defaults = default_textures::get();
    gfx::set_texture(s_env, environment_stage, sky.environment ? sky.environment : defaults.black_cube_texture());
    gfx::set_texture(s_cloudShadow, cloud_stage, sky.cloud_shadow ? sky.cloud_shadow : defaults.white_texture());
}

} // namespace rendering
} // namespace unravel
