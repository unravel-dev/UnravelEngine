#ifndef __RT_WORLD_GLOBAL_SDF_SH__
#define __RT_WORLD_GLOBAL_SDF_SH__

/*
 * The world representation of RT_BACKEND_GLOBAL_SDF: a march over the global distance field clipmap. Included by
 * tracing/rt_world.sh.
 *
 * Binds the clipmap at stage 4 (gi/sdf_clipmap.sh), and its coarse mip and coverage at SDF_CLIPMAP_MIP_STAGE and
 * SDF_CLIPMAP_COVERAGE_STAGE when the includer defines them.
 *
 * The surface is thickened by up to GI_GLOBAL_SDF_EXPAND_VOXELS of a voxel, ramping in over
 * GI_GLOBAL_SDF_EXPAND_RAMP_VOXELS of either the ray's travel from its biased start (errs toward occlusion) or, with
 * RT_FLAG_SKIP_START_SURFACES, the largest distance the ray has kept from any surface (no thickening until the ray
 * has left the surfaces around its origin). A sample under the thickening is a hit: the trace stops there, outside
 * the thickened surface, rt_hit.surface_offset reaches the surface estimate and rt_hit.cell_size is the voxel of the
 * level that answered.
 *
 * Each level has a budget of GI_GLOBAL_SDF_MAX_STEPS: a ray that spends it in one level gives up on the rest of that
 * level (rt_hit.unresolved) and continues from where it leaves it; past the last level it is a miss.
 * The march keeps the stretch of the ray one level answers unblended (GiGlobalSdfLevelSpanEnd) and samples that
 * level there without searching for it; the samples are the searched ones exactly, the search and the cross-fade run
 * only at level edges.
 * Where the answering level reads saturated, the ray steps by that level's coarse mip (SDF_CLIPMAP_MIP_STAGE), which
 * holds the level's own objects, so a step never passes one the level shows; an includer without the mip steps by the
 * level alone.
 *
 * Coverage: where only two-sided meshes are near (coverage 0, gi/sdf_clipmap.sh), the thickening shrinks to
 * GI_GLOBAL_SDF_NOT_COVERED_EXPAND_SCALE, the min step grows by GI_GLOBAL_SDF_NOT_COVERED_MIN_STEP_SCALE, and a
 * trace with RT_FLAG_DITHER_COVERAGE hits there only when its per-step and per-trace noise pass
 * GI_GLOBAL_SDF_DITHER_STEP_THRESHOLD and GI_GLOBAL_SDF_DITHER_TRACE_THRESHOLD: foliage and curtains let part of
 * the light through. Without SDF_CLIPMAP_COVERAGE_STAGE everything is covered.
 */

#include "gi/gi_global_sdf.sh"
#include "sampling.sh"

/// Hits lie within the field's voxels.
#define RT_WORLD_EXACT 0

/// How far a march keeps from the surface its ray starts or ends on, in voxel extents (half voxels) of the level answering
/// there: this once at the end and at a start along the normal, up to three times at a grazing start.
#define RT_GLOBAL_SDF_SURFACE_BIAS 1.0

/// The distance below which a sample's coverage can change the march: the largest min step it may take.
#define GI_GLOBAL_SDF_COVERAGE_REACH_VOXELS (GI_GLOBAL_SDF_MIN_STEP_VOXELS * GI_GLOBAL_SDF_NOT_COVERED_MIN_STEP_SCALE)

/// The field's gradient where @p hit stopped, for a hit traced with RT_FLAG_NO_NORMAL.
vec3 rt_world_normal(rt_ray ray, rt_hit hit)
{
	return GiGlobalSdfNormal(rt_ray_at(ray, hit.t), hit.cell_size, -ray.direction);
}

/// The voxel of the level that answers at @p position.
float rt_world_cell_size(vec3 position)
{
	return SdfSampleClipmapLevels(position).voxel_size;
}

/// The uints a found hit takes in an entry of a ray list (tracing/rt_ray_list.sh), for a later pass that lights it.
#define RT_WORLD_HIT_WORDS 3

/// The found @p hit without its normal, which rt_world_normal gives back from these.
uvec3 rt_pack_world_hit(rt_hit hit)
{
	return uvec3(floatBitsToUint(hit.t), floatBitsToUint(hit.surface_offset), floatBitsToUint(hit.cell_size));
}

/// The hit rt_pack_world_hit stored.
rt_hit rt_unpack_world_hit(uvec3 words)
{
	return rt_make_hit_without_normal(uintBitsToFloat(words.x), uintBitsToFloat(words.y), uintBitsToFloat(words.z),
	                                  RT_NO_INSTANCE);
}

/// The first surface along @p ray, without its normal. The thickening ramps in from where the bias of a start on a surface
/// puts the march (RT_GLOBAL_SDF_SURFACE_BIAS), so a ray leaving a surface at a grazing angle does not find that surface
/// under a full thickening at its first sample. Each step advances step_scale times the distance, at least
/// GI_GLOBAL_SDF_MIN_STEP_VOXELS.
rt_hit rt_world_march(rt_ray ray, rt_world_options options)
{
	float t_min = ray.t_min;
	float t_max = ray.t_max;
	rt_hit result = rt_make_miss(ray);
	if(!u_sdf_clipmap_enabled || t_min >= t_max)
	{
		return result;
	}
	bool expand_by_ray_time = (options.flags & RT_FLAG_SKIP_START_SURFACES) == 0u;
	bool dither_coverage = (options.flags & RT_FLAG_DITHER_COVERAGE) != 0u;
	float start_bias = 0.0;
	if(options.starts_on_surface)
	{
		start_bias = RT_GLOBAL_SDF_SURFACE_BIAS * (1.0 + 2.0 * saturate(1.0 - dot(options.start_normal, ray.direction)));
	}
	float end_bias = options.ends_on_surface ? RT_GLOBAL_SDF_SURFACE_BIAS : 0.0;
	float t = t_min;
	float max_distance = 0.0;
	float trace_noise = InterleavedGradientNoise(options.noise_coord, options.noise_frame);
	bool has_ray_budget = (u_sdf_clipmap_experiments & 2) != 0;
	bool has_level_spans = (u_sdf_clipmap_experiments & 8) == 0;
	vec3 inverse_direction = vec3_splat(1.0) / (sign(ray.direction) * max(abs(ray.direction), vec3_splat(1e-8)) +
	                                            vec3(equal(ray.direction, vec3_splat(0.0))) * 1e-8);
	int level = -1;
	int level_steps = 0;
	// The march only moves forward, so a span holds from the step it is found at to its end.
	int span_level = 0;
	float span_end = -1.0;
	LOOP
	for(int step = 0; step < GI_GLOBAL_SDF_MAX_STEPS * SDF_CLIPMAP_LEVEL_COUNT; ++step)
	{
		if(t > t_max || (has_ray_budget && step >= GI_GLOBAL_SDF_MAX_STEPS))
		{
			return result;
		}
		vec3 p = ray.origin + ray.direction * t;
		SdfClipmapSample field = GiGlobalSdfMarchSample(p, t, span_level, span_end);
		BRANCH
		if(has_level_spans && t > span_end && field.index < SDF_CLIPMAP_LEVEL_COUNT && field.blend <= 0.0)
		{
			span_level = field.index;
			span_end = GiGlobalSdfLevelSpanEnd(field.index, ray.origin, inverse_direction, t);
		}
		if(field.index != level)
		{
			level = field.index;
			level_steps = 0;
		}
		float d = field.distance;
		float voxel = field.voxel_size;
		float ray_bias = start_bias * 0.5 * voxel;
		if(t < ray_bias)
		{
			// The level's biased start; a coarser level there restarts at its own, larger bias.
			t = ray_bias;
			continue;
		}
		if(t > t_max - end_bias * 0.5 * voxel)
		{
			return result;
		}
		max_distance = max(max_distance, d);
		float coverage = 1.0;
		BRANCH
		if(d * options.step_scale < GI_GLOBAL_SDF_COVERAGE_REACH_VOXELS * voxel)
		{
			coverage = GiGlobalSdfCoverage(field, p);
		}
		float expand_progress = expand_by_ray_time ? t - ray_bias : max_distance;
		float expand = GI_GLOBAL_SDF_EXPAND_VOXELS * voxel *
		               saturate(expand_progress / max(GI_GLOBAL_SDF_EXPAND_RAMP_VOXELS * voxel, 1e-4)) *
		               mix(GI_GLOBAL_SDF_NOT_COVERED_EXPAND_SCALE, GI_GLOBAL_SDF_COVERED_EXPAND_SCALE, coverage);
		bool solid = true;
		BRANCH
		if(dither_coverage && coverage < 1.0)
		{
			float step_noise = InterleavedGradientNoise(options.noise_coord,
			                                            options.noise_frame * float(GI_GLOBAL_SDF_MAX_STEPS) +
			                                                float(level_steps));
			solid = step_noise * (1.0 - coverage) <= GI_GLOBAL_SDF_DITHER_STEP_THRESHOLD &&
			        trace_noise * (1.0 - coverage) <= GI_GLOBAL_SDF_DITHER_TRACE_THRESHOLD;
		}
		if(d < expand && solid)
		{
			result.found = true;
			result.t = max(t + d - expand, 0.0);
			result.surface_offset = max(t + d - result.t, 0.0);
			result.cell_size = voxel;
			return result;
		}
		float step_distance = d;
		BRANCH
		if(d >= (u_sdf_clipmap_encode_range - 0.5) * voxel)
		{
			step_distance = GiGlobalSdfEmptySpaceStep(field, p);
		}
		float min_step = GI_GLOBAL_SDF_MIN_STEP_VOXELS * voxel *
		                 mix(GI_GLOBAL_SDF_NOT_COVERED_MIN_STEP_SCALE, 1.0, coverage);
		t += max(step_distance * options.step_scale, min_step);
		++level_steps;
		if(level_steps >= GI_GLOBAL_SDF_MAX_STEPS && level < SDF_CLIPMAP_LEVEL_COUNT)
		{
			// The level's budget is spent: continue where the ray leaves it, in the next level.
			result.unresolved = true;
			t = max(t, SdfClipmapLevelExit(level, ray.origin, inverse_direction) + GI_GLOBAL_SDF_LEVEL_EXIT_VOXELS * voxel);
			level_steps = 0;
		}
	}
	return result;
}

#endif // __RT_WORLD_GLOBAL_SDF_SH__
