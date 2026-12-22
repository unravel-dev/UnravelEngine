#ifndef __GI_GLOBAL_SDF_SH__
#define __GI_GLOBAL_SDF_SH__

/*
 * Queries of the global distance field clipmap (gi/sdf_clipmap.sh, stage 4 and its uniforms) shared by its march
 * (tracing/rt_world_global_sdf.sh, the world API's RT_BACKEND_GLOBAL_SDF) and by the passes that read the field
 * directly: a hit's normal, a sample's coverage, the stretch of a ray one level answers and the step a saturated
 * sample may take.
 *
 * Needs only the clipmap: every other stage stays free for the includer.
 */

#include "gi/sdf_clipmap.sh"
#include "gi/gi_pass_constants.sh"

/// The margin, in voxels of each box's level, a level span keeps from the box edges it is cut at: far above the
/// rounding of a march position, so every sample inside the span reads the level search's answer.
#define GI_GLOBAL_SDF_SPAN_MARGIN_VOXELS 0.05

/// The coverage at a march sample @p s taken at @p p (1 without the coverage binding).
float GiGlobalSdfCoverage(SdfClipmapSample s, vec3 p)
{
#ifdef SDF_CLIPMAP_COVERAGE_STAGE
	return SdfSampleClipmapCoverageAt(s, p);
#else
	return 1.0;
#endif
}

/// The one level every sample within @p reach of @p p reads, unblended, or SDF_CLIPMAP_LEVEL_COUNT when a sample
/// there could read another level or a cross-fade: @p p's finest level holds it deeper than its cross-fade band plus
/// @p reach, and every finer level's box lies more than @p reach away along some axis. SdfSampleClipmap at those
/// samples is then SdfSampleClipmapLevel of this level, exactly.
int GiGlobalSdfSingleLevel(vec3 p, float reach)
{
	BRANCH
	if((u_sdf_clipmap_experiments & 4) != 0)
	{
		return SDF_CLIPMAP_LEVEL_COUNT;
	}
	SdfClipmapLevelHit found = SdfFindClipmapLevel(p);
	int index = found.index;
	if(index >= SDF_CLIPMAP_LEVEL_COUNT)
	{
		return SDF_CLIPMAP_LEVEL_COUNT;
	}
	float resolution = u_sdf_clipmap_resolution;
	vec4 level = u_sdf_clipmap_levels[index];
	vec3 grid = (p - level.xyz) / level.w;
	vec3 nearest_face = min(grid - vec3_splat(0.5), vec3_splat(resolution - 0.5) - grid);
	float edge_voxels = min(nearest_face.x, min(nearest_face.y, nearest_face.z)) - reach / level.w;
	bool has_next = index + 1 < SDF_CLIPMAP_LEVEL_COUNT;
	if(has_next)
	{
		has_next = u_sdf_clipmap_levels[index + 1].w > 0.0 && u_sdf_clipmap_blend_voxels > 0.0;
	}
	bool is_single = edge_voxels >= (has_next ? u_sdf_clipmap_blend_voxels : 0.0);
	for(int finer = 0; finer < SDF_CLIPMAP_LEVEL_COUNT; ++finer)
	{
		vec4 finer_level = u_sdf_clipmap_levels[finer];
		if(finer < index && finer_level.w > 0.0)
		{
			vec3 low = finer_level.xyz + vec3_splat(0.5 * finer_level.w);
			vec3 high = finer_level.xyz + vec3_splat((resolution - 0.5) * finer_level.w);
			vec3 outside = max(low - p, p - high);
			is_single = is_single && max(outside.x, max(outside.y, outside.z)) > reach;
		}
	}
	return is_single ? index : SDF_CLIPMAP_LEVEL_COUNT;
}

/// The unit field gradient at @p p: central differences half a voxel of @p voxel either side along each axis,
/// @p fallback where the field is flat. A wider stencil blends a floor's and a wall's gradients a voxel or more from
/// their corner, and the tilted normal picks and weighs the cards a hit is shaded from.
vec3 GiGlobalSdfNormal(vec3 p, float voxel, vec3 fallback)
{
	float h = 0.5 * voxel;
	vec3 n;
	int level = GiGlobalSdfSingleLevel(p, h);
	BRANCH
	if(level < SDF_CLIPMAP_LEVEL_COUNT)
	{
		n = vec3(SdfSampleClipmapLevel(level, p + vec3(h, 0.0, 0.0)) - SdfSampleClipmapLevel(level, p - vec3(h, 0.0, 0.0)),
		         SdfSampleClipmapLevel(level, p + vec3(0.0, h, 0.0)) - SdfSampleClipmapLevel(level, p - vec3(0.0, h, 0.0)),
		         SdfSampleClipmapLevel(level, p + vec3(0.0, 0.0, h)) - SdfSampleClipmapLevel(level, p - vec3(0.0, 0.0, h)));
	}
	else
	{
		n = vec3(SdfSampleClipmap(p + vec3(h, 0.0, 0.0)) - SdfSampleClipmap(p - vec3(h, 0.0, 0.0)),
		         SdfSampleClipmap(p + vec3(0.0, h, 0.0)) - SdfSampleClipmap(p - vec3(0.0, h, 0.0)),
		         SdfSampleClipmap(p + vec3(0.0, 0.0, h)) - SdfSampleClipmap(p - vec3(0.0, 0.0, h)));
	}
	float len = length(n);
	return len > GI_GLOBAL_SDF_FLAT_GRADIENT ? n / len : fallback;
}

/// The ray parameters at which a ray from @p origin along a direction with reciprocal @p inverse_direction enters (x)
/// and leaves (y) the box [@p low, @p high]; x > y where it misses the box.
vec2 GiGlobalSdfBoxInterval(vec3 low, vec3 high, vec3 origin, vec3 inverse_direction)
{
	vec3 to_low = (low - origin) * inverse_direction;
	vec3 to_high = (high - origin) * inverse_direction;
	vec3 near_side = min(to_low, to_high);
	vec3 far_side = max(to_low, to_high);
	return vec2(max(near_side.x, max(near_side.y, near_side.z)), min(far_side.x, min(far_side.y, far_side.z)));
}

/// How far from @p t the ray keeps sampling level @p index alone, unblended: up to where it leaves the level's box less
/// its cross-fade band, or enters a finer level's box, each by GI_GLOBAL_SDF_SPAN_MARGIN_VOXELS. Within that span
/// SdfSampleClipmapLevels answers SdfSampleClipmapLevelCovered(index) with no blend. -1 when @p t is not in such a span.
float GiGlobalSdfLevelSpanEnd(int index, vec3 origin, vec3 inverse_direction, float t)
{
	float resolution = u_sdf_clipmap_resolution;
	vec4 level = u_sdf_clipmap_levels[index];
	bool has_next = index + 1 < SDF_CLIPMAP_LEVEL_COUNT;
	if(has_next)
	{
		has_next = u_sdf_clipmap_levels[index + 1].w > 0.0 && u_sdf_clipmap_blend_voxels > 0.0;
	}
	float inset = 0.5 + (has_next ? u_sdf_clipmap_blend_voxels : 0.0) + GI_GLOBAL_SDF_SPAN_MARGIN_VOXELS;
	vec2 span = GiGlobalSdfBoxInterval(level.xyz + vec3_splat(inset * level.w),
	                                      level.xyz + vec3_splat((resolution - inset) * level.w), origin,
	                                      inverse_direction);
	float outset = 0.5 - GI_GLOBAL_SDF_SPAN_MARGIN_VOXELS;
	for(int finer = 0; finer < SDF_CLIPMAP_LEVEL_COUNT; ++finer)
	{
		vec4 finer_level = u_sdf_clipmap_levels[finer];
		if(finer < index && finer_level.w > 0.0)
		{
			vec2 finer_span = GiGlobalSdfBoxInterval(finer_level.xyz + vec3_splat(outset * finer_level.w),
			                                            finer_level.xyz + vec3_splat((resolution - outset) * finer_level.w),
			                                            origin, inverse_direction);
			if(finer_span.x <= finer_span.y && finer_span.y >= t)
			{
				span.y = min(span.y, finer_span.x);
			}
		}
	}
	return t >= span.x && t <= span.y ? span.y : -1.0;
}

/// The march sample at @p p: level @p span_level's alone while the ray parameter @p t is inside its span (up to
/// @p span_end), else the searched, cross-faded one.
SdfClipmapSample GiGlobalSdfMarchSample(vec3 p, float t, int span_level, float span_end)
{
	SdfClipmapSample field;
	BRANCH
	if(t <= span_end)
	{
		field.distance = SdfSampleClipmapLevelCovered(span_level, p);
		field.voxel_size = u_sdf_clipmap_levels[span_level].w;
		field.index = span_level;
		field.blend = 0.0;
	}
	else
	{
		field = SdfSampleClipmapLevels(p);
	}
	return field;
}

/// The coarsest covering level's distance (the empty-space step of the u_sdf_clipmap_experiments bit 1 A/B: that level
/// leaves out objects the finer ones hold, so the step can pass them).
float GiGlobalSdfCoarseDistance(vec3 p, float fine_distance)
{
	float step_distance = fine_distance;
	for(int coarse_index = SDF_CLIPMAP_LEVEL_COUNT - 1; coarse_index >= 0; --coarse_index)
	{
		float coarse_distance = SdfSampleClipmapLevel(coarse_index, p);
		if(coarse_distance < SDF_CLIPMAP_OUTSIDE)
		{
			step_distance = max(step_distance, coarse_distance);
			break;
		}
	}
	return step_distance;
}

/// The distance a march sample at @p p may step when its level (@p field) reads saturated. Outside every level the
/// sample's own distance (SDF_CLIPMAP_OUTSIDE) already ends the ray, and there is no level mip to read.
float GiGlobalSdfEmptySpaceStep(SdfClipmapSample field, vec3 p)
{
	BRANCH
	if(field.index >= SDF_CLIPMAP_LEVEL_COUNT)
	{
		return field.distance;
	}
	if((u_sdf_clipmap_experiments & 1) != 0)
	{
		return GiGlobalSdfCoarseDistance(p, field.distance);
	}
#ifdef SDF_CLIPMAP_MIP_STAGE
	return max(field.distance, SdfSampleClipmapMip(field.index, p));
#else
	return field.distance;
#endif
}

#endif // __GI_GLOBAL_SDF_SH__
