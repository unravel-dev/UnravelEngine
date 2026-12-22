#ifndef __RT_HIT_RADIANCE_SH__
#define __RT_HIT_RADIANCE_SH__

/*
 * The light a ray takes from the surface it hit, apart from the trace that found it: a pass may ask for it in a later
 * dispatch over stored hits (tracing/rt_ray_list.sh). It reads the surface cache (gi/gi_surface_cache.sh), a store of
 * surfaces, so it asks where the surface lies, not where the trace stopped short of it.
 *
 * The hit's cell_size is how far off its surface may be, and so the tolerance the cards are read with. A hit of an exact
 * representation has none and lies on the surface: it takes RT_EXACT_HIT_TOLERANCE, for what the cards hold of the surface
 * is only as near to it as their texels.
 *
 * The includer includes gi/gi_surface_cache.sh with GI_SURFACE_CACHE_OBJECT_GRID and tracing/rt_world.sh first.
 */

#ifndef RT_WORLD_EXACT
#error "tracing/rt_hit_radiance.sh reads RT_WORLD_EXACT: include tracing/rt_world.sh before it."
#endif

#include "tracing/rt_ray.sh"
#include "gi/gi_pass_constants.sh"

/// The cell size an exact hit's surface is read from the cards with, metres.
#define RT_EXACT_HIT_TOLERANCE 0.1

/// The cell size @p hit's surface is read from the cards with.
float rt_hit_tolerance(rt_hit hit)
{
#if RT_WORLD_EXACT
	return RT_EXACT_HIT_TOLERANCE;
#else
	return hit.cell_size;
#endif
}

/// The surface cache's value at @p hit of @p ray, as the atlas @p values stores it (rgb), facing the hit's normal; a = 1.
/// Zero where no card covers the surface.
vec4 rt_surface_cache_radiance(rt_ray ray, rt_hit hit, sampler2D values)
{
	vec4 cards = GiSampleGlobalSdfHit(rt_hit_position(ray, hit), hit.normal, 0.5 * rt_hit_tolerance(hit), values);
	return cards.w > 0.0 ? vec4(cards.xyz / cards.w, 1.0) : vec4_splat(0.0);
}

/// The share of @p hit's light that counts for a ray leaving a surface: 0 within GI_SDF_SELF_LIGHTING_FADE_START cells of
/// its start, where a distance field may show it the surface it left, 1 from GI_SDF_SELF_LIGHTING_FADE_END on. An exact
/// representation never shows it that surface.
float rt_self_lighting_fade(rt_hit hit)
{
#if RT_WORLD_EXACT
	return 1.0;
#else
	return smoothstep(GI_SDF_SELF_LIGHTING_FADE_START * hit.cell_size, GI_SDF_SELF_LIGHTING_FADE_END * hit.cell_size,
	                  hit.t);
#endif
}

#endif // __RT_HIT_RADIANCE_SH__
