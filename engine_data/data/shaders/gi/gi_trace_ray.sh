#ifndef GI_TRACE_RAY_SH_HEADER_GUARD
#define GI_TRACE_RAY_SH_HEADER_GUARD

/*
 * One ray through the GI's global distance field, lit by what it finds: the surface cache's final lighting where it
 * hits (through the object grid, facing the field's normal; black where no card covers the hit, the surface cache is
 * unlit or the ray starts inside geometry), the sky where it leaves the field, dimmed by the canopy on the way.
 *
 * The includer declares s_gi_env_sh (the environment SH, 9 texels, absolute radiance), s_gi_card_final and
 * u_gi_hit_lighting (x > 0.5 while the surface cache is lit) and defines GI_SURFACE_CACHE_OBJECT_GRID, and includes
 * lighting.sh, gi/gi_global_sdf.sh, gi/gi_canopy.sh and gi/gi_surface_cache.sh first.
 */

#include "gi/gi_constants.sh"

/// The cached-lighting radiance (GI_CACHED_LIGHTING_PRE_EXPOSURE) one ray from @p origin along the unit @p direction
/// brings back, and its hit distance (GI_RADIANCE_CACHE_NO_HIT on a miss). The march starts @p t_min along it.
vec4 GiTraceRay(vec3 origin, vec3 direction, float t_min, GiSdfDither dither)
{
	GiSdfHit hit =
	    GiTraceGlobalSdfDithered(origin, direction, t_min, u_gi_max_trace_distance, false, 0.0, 0.0, 1.0, dither);
	float canopy_jitter = GiCanopyJitter(dither.coord, dither.frame_mod);
	if(!hit.hit)
	{
		vec3 sky = eval_radiance_sh(s_gi_env_sh, direction) * GI_CACHED_LIGHTING_PRE_EXPOSURE *
		           GiCanopyTransmittance(origin, direction, t_min, u_gi_max_trace_distance, canopy_jitter);
		return vec4(sky, GI_RADIANCE_CACHE_NO_HIT);
	}
	vec3 radiance = vec3_splat(0.0);
	if(hit.t > t_min)
	{
		// The march stops short of the surface by its expansion; the surface cache is a surface store.
		vec3 surface = origin + direction * (hit.t + hit.hit_field);
		BRANCH
		if(u_gi_hit_lighting.x > 0.5)
		{
			vec4 cards = GiSampleGlobalSdfHit(surface, hit.normal, 0.5 * hit.voxel, s_gi_card_final);
			if(cards.w > 0.0)
			{
				radiance = cards.xyz / cards.w * GiCanopyTransmittance(origin, direction, t_min, hit.t, canopy_jitter);
			}
		}
	}
	return vec4(radiance, hit.t);
}

#endif // GI_TRACE_RAY_SH_HEADER_GUARD
