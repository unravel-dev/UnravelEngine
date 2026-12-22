#ifndef __GI_SCREEN_TRACE_SH__
#define __GI_SCREEN_TRACE_SH__

/*
 * What the GI's screen traces (tracing/rt_screen.sh) share, the probe gather's and the reflections': the ray's origin
 * lifted off its own depth texel, the distance a trace vouches for to the stage after it, the screen-edge vignette, and
 * the radiance of a hit from last frame's scene colour behind its reprojection and history depth test.
 *
 * The includer declares the samplers and passes them in.
 */

#include "gi/gi_common.sh"
#include "tracing/rt_screen.sh"
#include "../pre_exposure.sh"

/// The GI's screen ray from @p origin along @p direction over @p max_distance.
rt_screen_ray GiMakeScreenRay(vec3 origin, vec3 direction, float max_distance)
{
	return rt_make_screen_ray(rt_make_ray(origin, direction, 0.0, max_distance), GI_SCREEN_TRACE_NEAR_STOP);
}

/// The GI's screen trace of @p ray through the depth pyramid @p hiz: a surface is @p relative_thickness of its view depth
/// thick.
rt_screen_hit GiTraceScreen(sampler2D hiz, rt_screen_ray ray, float relative_thickness)
{
	return rt_trace_screen(hiz, ray, rt_make_screen_options(hiz, GI_SCREEN_TRACE_MAX_ITERATIONS, 0.0, relative_thickness));
}

/// How far from @p position the screen vouches for a ray whose trace stopped at @p end, for the stage that resumes it:
/// GI_SCREEN_TRACE_MISS_OFFSET more where the trace is a miss (@p is_miss: no hit, with iterations to spare).
float GiScreenVouchedDistance(vec3 position, vec3 end, bool is_miss)
{
	float miss_offset = is_miss ? GI_SCREEN_TRACE_MISS_OFFSET : 0.0;
	return min(length(end - position) + miss_offset, u_gi_max_trace_distance);
}

/// Screen-trace origin: @p position lifted along @p normal by GI_SCREEN_TRACE_BIAS_TEXELS times the world
/// size of half a pixel at its depth, out of its own depth texel's reach.
vec3 GiScreenTraceOrigin(vec3 position, vec3 normal, vec2 uv, float depth01)
{
	vec3 corner = GiWorldFromDepth(uv + 0.5 * u_gi_view_texel, depth01);
	return position + GI_SCREEN_TRACE_BIAS_TEXELS * abs(dot(corner - position, normal)) * normal;
}

/// The screen-edge vignette for one screen uv: 1 inside, falling to 0 over the outer tenth of each
/// screen half.
float GiScreenVignette(vec2 uv)
{
	return rt_screen_vignette(uv, GI_SCREEN_TRACE_VIGNETTE_SCALE, GI_SCREEN_TRACE_VIGNETTE_OFFSET);
}

/// Last frame's scene colour at a world point seen at screen @p uv this frame (rgb, in this frame's
/// pre-exposure; a = 1), or a = 0 when it cannot be trusted there: its reprojection is off screen, inside the
/// stochastic vignette band (of this frame or the last, against @p noise), or last frame's device depth at it
/// differs from the point's by @p depth_tolerance x lerp(0.5, 2, noise) or more.
vec4 GiScreenHistoryRadiance(sampler2D prev_color,
                             sampler2D prev_depth,
                             mat4 prev_view_proj,
                             vec3 world,
                             vec2 uv,
                             float noise,
                             float depth_tolerance)
{
	vec4 prev_clip = mul(prev_view_proj, vec4(world, 1.0));
	if(prev_clip.w <= 0.0)
	{
		return vec4_splat(0.0);
	}
	vec3 history = rt_clip_to_screen(prev_clip);
	vec2 history_uv = history.xy;
	if(any(lessThan(history_uv, vec2_splat(0.0))) || any(greaterThan(history_uv, vec2_splat(1.0))))
	{
		return vec4_splat(0.0);
	}
	if(min(GiScreenVignette(uv), GiScreenVignette(history_uv)) < noise)
	{
		return vec4_splat(0.0);
	}
	ivec2 depth_size = textureSize(prev_depth, 0);
	ivec2 depth_texel = min(ivec2(history_uv * vec2(depth_size)), depth_size - ivec2(1, 1));
	float history_depth = texelFetch(prev_depth, depth_texel, 0).x;
	float tolerance = depth_tolerance *
	                  mix(GI_SCREEN_TRACE_HISTORY_NOISE_MIN, GI_SCREEN_TRACE_HISTORY_NOISE_MAX, noise);
	if(abs(history_depth - history.z) >= tolerance)
	{
		return vec4_splat(0.0);
	}
	ivec2 color_size = textureSize(prev_color, 0);
	ivec2 color_texel = min(ivec2(history_uv * vec2(color_size)), color_size - ivec2(1, 1));
	return vec4(texelFetch(prev_color, color_texel, 0).xyz * u_history_pre_exposure_correction, 1.0);
}

#endif // __GI_SCREEN_TRACE_SH__
