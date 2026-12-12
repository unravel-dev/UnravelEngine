#pragma once

#include <engine/rendering/gpu_program.h>

#include <graphics/texture.h>
#include <math/math.h>

#include <array>
#include <cstdint>

namespace unravel
{
namespace rendering
{

/**
 * @brief The sky's radiance in every direction, as the environment SH is projected from it
 *        (engine_data/data/shaders/irradiance/sky_radiance.sh): which sky, and the values of its uniforms. The
 *        pipeline's irradiance step fills it each camera run and hands it on in the lit image (lit_image::sky).
 */
struct sky_radiance
{
    /// Which sky: sky_radiance.sh's SKY_RADIANCE_* modes.
    enum class source : int
    {
        /// The tint at its intensity, in every direction.
        uniform = 0,
        /// The clear Perez sky without the sun disc, black below the horizon.
        perez = 1,
        /// The skybox's cubemap.
        cubemap = 2,
        /// The skybox's cubemap, projected to the constant band only.
        cubemap_flat = 3,
        /// The tint, darker toward the ground.
        tint_gradient = 4,
        /// The Perez sky, projected to the constant band only.
        perez_flat = 5,
    };

    source mode = source::uniform;
    /// The sun's day and night weight on the sky.
    float sun_weight = 1.0f;
    /// The tint (linear) and the intensity.
    math::vec4 tint_intensity{0.0f};
    /// The Perez sky's luminance to engine units, and the uniform and gradient skies' scale.
    float exposition = 1.0f;
    /// The Perez sky's sun direction (toward the sun), zenith luminance in XYZ and coefficients.
    math::vec4 sun_direction{0.0f};
    math::vec4 sky_luminance_xyz{0.0f};
    std::array<math::vec4, 5> perez_coeff{};
    /// The Perez sky's mean luminance over its hemisphere at unit exposition (compute_perez_mean_luminance): the
    /// grey an overcast sky turns toward.
    float perez_mean_luminance = 0.0f;
    /// The skybox's cubemap for the cubemap skies, else a black cube.
    gfx::texture::ptr environment;
    /// The cloud shadow map, whose cover turns the Perez sky toward an overcast grey; none for a clear sky.
    gfx::texture::ptr cloud_shadow;

    auto operator==(const sky_radiance& other) const -> bool = default;
};

/// The uniforms of sky_radiance.sh, set from a sky_radiance for the next dispatch.
struct sky_radiance_uniforms : uniforms_cache
{
    /// Creates the uniforms: before any program that reads them.
    void cache_uniforms();

    /// Sets @p sky's uniforms, its cubemap at @p environment_stage and its cloud shadow map at @p cloud_stage.
    void submit(const sky_radiance& sky, uint8_t environment_stage, uint8_t cloud_stage) const;

    gfx::program::uniform_ptr u_mode;
    gfx::program::uniform_ptr u_irradiance_tint_intensity;
    gfx::program::uniform_ptr u_sun_direction;
    gfx::program::uniform_ptr u_sky_luminance_xyz;
    gfx::program::uniform_ptr u_exposition;
    gfx::program::uniform_ptr u_perez_coeff;
    gfx::program::uniform_ptr s_env;
    gfx::program::uniform_ptr s_cloudShadow;
};

} // namespace rendering
} // namespace unravel
