#ifndef SKY_RADIANCE_SH_HEADER_GUARD
#define SKY_RADIANCE_SH_HEADER_GUARD

/*
 * The sky's radiance in a direction: what the environment SH is projected from (cs_irradiance_sh.eshader) and what
 * the reference path tracer sees where a ray escapes. The uniforms are set from rendering::sky_radiance
 * (engine/engine/rendering/pipeline/sky_radiance.h). The modes (u_mode.x):
 *   0  uniform: the tint at its intensity, in every direction
 *   1  Perez: the clear sky, sky only (the directional light is the sun), black below the horizon, blended toward an
 *      overcast grey by the cloud cover
 *   2  cubemap: the skybox's cubemap at the tint and intensity
 *   3  cubemap flat: as 2, its projection kept to the constant band
 *   4  tint gradient: the tint, darker toward the ground (no sky)
 *   5  Perez flat: as 1, its projection kept to the constant band
 * The environment cubemap and the cloud shadow map bind at SKY_RADIANCE_ENV_STAGE and SKY_RADIANCE_CLOUD_STAGE, which
 * an includer may define first.
 */

#include "../sampling.sh"

#ifndef SKY_RADIANCE_ENV_STAGE
#define SKY_RADIANCE_ENV_STAGE 1
#endif
#ifndef SKY_RADIANCE_CLOUD_STAGE
#define SKY_RADIANCE_CLOUD_STAGE 2
#endif

#define SKY_RADIANCE_UNIFORM 0
#define SKY_RADIANCE_PEREZ 1
#define SKY_RADIANCE_CUBEMAP 2
#define SKY_RADIANCE_CUBEMAP_FLAT 3
#define SKY_RADIANCE_TINT_GRADIENT 4
#define SKY_RADIANCE_PEREZ_FLAT 5

/// How much darker the tint gradient's ground is than its zenith.
#define SKY_RADIANCE_GROUND_DARKEN 0.5

/// The environment cubemap (modes 2 and 3).
SAMPLERCUBE(s_env, SKY_RADIANCE_ENV_STAGE);
// Cloud shadow map (atmospherics/fs_cloud_shadow.eshader): its lowest mip is the mean sun
// transmittance of the cloud layer, i.e. 1 - sky coverage.
SAMPLER2D(s_cloudShadow, SKY_RADIANCE_CLOUD_STAGE);
// Overcast sky: the clear-sky radiance is blended toward a neutral grey of the sky's mean
// luminance, slightly darker (the cloud base albedo), by the cloud coverage.
#define CLOUD_OVERCAST_ALBEDO 0.85

// x=mode (SKY_RADIANCE_*), y=sun_weight (applied in shader for all modes),
// z=cloud coverage coupling (1 = read the cloud shadow map), w=the Perez sky's mean luminance at unit exposition
// (compute_perez_mean_luminance: the same directions and chain as sample_perez_sky)
uniform vec4 u_mode;
// rgb=irradiance tint, w=intensity. Applied in both modes (uniform: baked into L0; perez: multiplied on top of sky)
uniform vec4 u_irradiance_tint_intensity;
// For Perez: sun direction (points toward sun)
uniform vec4 u_sun_direction;
// Perez: sky luminance XYZ (for Perez formula)
uniform vec4 u_sky_luminance_xyz;
// Perez: exposition factor
uniform vec4 u_exposition;
// Perez coefficients [5] -> 5 * vec4
uniform vec4 u_perez_coeff[5];

// Inlined convertXYZ2RGB - avoids shaderlib (toLinear/toLinearAccurate use pow/mix which fail on cs_5_0)
vec3 irradiance_convertXYZ2RGB(vec3 _xyz)
{
    return vec3(
        dot(vec3( 3.2404542, -1.5371385, -0.4985314), _xyz),
        dot(vec3(-0.9692660,  1.8760108,  0.0415560), _xyz),
        dot(vec3( 0.0556434, -0.2040259,  1.0572252), _xyz)
    );
}

// Map Hammersley (u,v) in [0,1]^2 to uniform solid-angle direction on sphere
vec3 HammersleyToSphere(vec2 E)
{
    float phi = 2.0 * 3.14159265 * E.x;
    float cos_theta = 1.0 - 2.0 * E.y;
    float sin_theta = sqrt(max(0.0, 1.0 - cos_theta * cos_theta));
    return vec3(sin_theta * cos(phi), cos_theta, sin_theta * sin(phi));
}

// Map Hammersley (u,v) to uniform solid-angle direction on upper hemisphere (y >= 0).
// Perez sky and skybox have zero/very low radiance below horizon; full-sphere sampling
// wastes half the samples and yields ~2x darker irradiance than uniform/skybox.
vec3 HammersleyToHemisphere(vec2 E)
{
    float phi = 2.0 * 3.14159265 * E.x;
    float cos_theta = 1.0 - E.y;  // zenith (1) to horizon (0)
    float sin_theta = sqrt(max(0.0, 1.0 - cos_theta * cos_theta));
    return vec3(sin_theta * cos(phi), cos_theta, sin_theta * sin(phi));
}

float cloud_sky_coverage()
{
    if(u_mode.z < 0.5)
    {
        return 0.0;
    }
    return saturate(1.0 - texture2DLod(s_cloudShadow, vec2(0.5, 0.5), 16.0).r);
}

/// The Perez sky's @p radiance under the cloud @p coverage: toward a grey of the sky's mean luminance at the
/// exposition, slightly darker.
vec3 cloud_covered_sky(vec3 radiance, float coverage)
{
    return mix(radiance, vec3_splat(u_mode.w * u_exposition.x * CLOUD_OVERCAST_ALBEDO), coverage);
}

vec3 Perez(vec3 A, vec3 B, vec3 C, vec3 D, vec3 E, float costeta, float cosgamma)
{
    float _1_costeta = 1.0 / max(costeta, 0.01);
    float cos2gamma = cosgamma * cosgamma;
    vec3 f = (vec3_splat(1.0) + A * exp(B * _1_costeta))
           * (vec3_splat(1.0) + C * exp(D * acos(cosgamma)) + E * cos2gamma);
    return f;
}

/// What every direction of the Perez sky shares: its value at the zenith, its zenith colour and the sun's direction.
struct SkyPerezFrame
{
    /// 1 / max(P0, 0.0001), P0 the Perez function at the zenith.
    vec3 P0_inv;
    vec3 sky_color_xyY;
    vec3 light_dir;
};

SkyPerezFrame make_sky_perez_frame()
{
    SkyPerezFrame frame;
    frame.light_dir = normalize(u_sun_direction.xyz);
    vec3 sky_dir = vec3(0.0, 1.0, 0.0);
    float cosgammas = clamp(dot(sky_dir, frame.light_dir), -0.9999, 0.9999);
    vec3 P0 = Perez(u_perez_coeff[0].xyz, u_perez_coeff[1].xyz, u_perez_coeff[2].xyz,
                    u_perez_coeff[3].xyz, u_perez_coeff[4].xyz, 1.0, cosgammas);
    frame.P0_inv = vec3_splat(1.0) / max(P0, vec3_splat(0.0001));
    float denom = max(dot(u_sky_luminance_xyz.xyz, vec3_splat(1.0)), 0.0001);
    frame.sky_color_xyY = vec3(u_sky_luminance_xyz.x / denom, u_sky_luminance_xyz.y / denom, u_sky_luminance_xyz.y);
    return frame;
}

// The Perez sky's radiance along @p dir (above the horizon), at the exposition.
vec3 sample_perez_sky(vec3 dir, SkyPerezFrame frame)
{
    vec3 sky_dir = vec3(0.0, 1.0, 0.0);
    vec3 A = u_perez_coeff[0].xyz;
    vec3 B = u_perez_coeff[1].xyz;
    vec3 C = u_perez_coeff[2].xyz;
    vec3 D = u_perez_coeff[3].xyz;
    vec3 E = u_perez_coeff[4].xyz;
    float costeta = max(dot(dir, sky_dir), 0.01);
    float cosgamma = clamp(dot(dir, frame.light_dir), -0.9999, 0.9999);
    vec3 P = Perez(A, B, C, D, E, costeta, cosgamma);
    vec3 ratio = P * frame.P0_inv;
    vec3 Yp = frame.sky_color_xyY * ratio;
    float yp_y_safe = max(Yp.y, 0.0001);
    vec3 sky_color_xyz = vec3(Yp.x * Yp.z / yp_y_safe, Yp.z, (1.0 - Yp.x - Yp.y) * Yp.z / yp_y_safe);
    vec3 sky_color = max(irradiance_convertXYZ2RGB(sky_color_xyz), vec3_splat(0.0));
    // SKY ONLY. The directional light is the sun, so the sun disc is left out: an unshadowed sun on every surface.
    // compute_perez_horizontal_irradiance (the CPU transcription that solves the exposition) integrates exactly
    // this sky-only chain.
    vec3 irradiance = sky_color * u_exposition.x;
    // NON-PHYSICAL art-directed saturation boost: pushes color away from luma to better
    // match the perceived vividness of the visible sky (1.15 at horizon, 1.45 at zenith).
    // This intentionally diverges from true radiometric irradiance.
    float luma = dot(irradiance, vec3(0.2126, 0.7152, 0.0722));
    float zenith_factor = max(dir.y, 0.0);
    float saturation = mix(1.15, 1.45, zenith_factor);
    irradiance = mix(vec3_splat(luma), irradiance, saturation);
    return irradiance;
}

/// The scale every mode but the uniform and tint gradient ones puts on its sky: the tint, the intensity and the sun's
/// day/night weight.
vec3 sky_tint_scale()
{
    return u_irradiance_tint_intensity.xyz * u_irradiance_tint_intensity.w * u_mode.y;
}

/// The flat ambient's radiance (mode 0): the tint at its intensity, the sun's weight and the exposition. Its
/// irradiance is pi times this, which the lit image's 1 / pi takes back: a white wall shows the tint's level.
vec3 sky_uniform_radiance()
{
    return sky_tint_scale() * u_exposition.x;
}

/**
 * The tint gradient's projection (mode 4): its constant band, and in @p c1 its vertical one. Its irradiance is the
 * tint at the zenith and SKY_RADIANCE_GROUND_DARKEN of it at the nadir.
 */
vec3 sky_tint_gradient_bands(out vec3 c1)
{
    vec3 top = sky_uniform_radiance();
    vec3 bottom = top * SKY_RADIANCE_GROUND_DARKEN;
    // ARTIST calibration, same contract as the uniform mode: the composite divides by pi
    // (fs_pbr_lighting.sh energy audit), so the bake targets eval = pi * displayed level -
    // the lobes below are eval_irradiance_sh's constants (L0 = PI*0.282095, vertical
    // L1 = (2*PI/3)*0.488603*N.y) with that pi folded in, and a white wall shows `top`.
    const float LOBE0 = 0.282095;
    const float LOBE1 = (2.0 / 3.0) * 0.488603;
    c1 = (top - bottom) / (2.0 * LOBE1);
    return (top + bottom) / (2.0 * LOBE0);
}

/// The sky's radiance arriving from the unit direction @p dir: what the environment SH's projection integrates.
vec3 sky_radiance(vec3 dir)
{
    int mode = int(u_mode.x);
    vec3 radiance = vec3_splat(0.0);
    if(mode == SKY_RADIANCE_PEREZ || mode == SKY_RADIANCE_PEREZ_FLAT)
    {
        if(dir.y > 0.0)
        {
            radiance = cloud_covered_sky(sample_perez_sky(dir, make_sky_perez_frame()), cloud_sky_coverage());
            radiance *= sky_tint_scale();
        }
    }
    else if(mode == SKY_RADIANCE_CUBEMAP || mode == SKY_RADIANCE_CUBEMAP_FLAT)
    {
        radiance = textureCubeLod(s_env, dir, 0.0).rgb * sky_tint_scale();
    }
    else if(mode == SKY_RADIANCE_TINT_GRADIENT)
    {
        vec3 c1;
        vec3 c0 = sky_tint_gradient_bands(c1);
        radiance = max(c0 * 0.282095 + c1 * (0.488603 * dir.y), vec3_splat(0.0));
    }
    else
    {
        radiance = sky_uniform_radiance();
    }
    return radiance;
}

#endif // SKY_RADIANCE_SH_HEADER_GUARD
