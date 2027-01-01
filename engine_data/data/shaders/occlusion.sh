#ifndef OCCLUSION_SH_HEADER_GUARD
#define OCCLUSION_SH_HEADER_GUARD

/*
 * Whether something is hidden behind a view's farthest-depth pyramid (occlusion_pyramid.h, which sets what this reads). For
 * compute shaders; include common.sh first.
 */

#include "farthest_depth.sh"

/// The pyramid, read texel by texel.
SAMPLER2D(s_occlusion_pyramid, 7);

/// 0 - 3 = the rows of the view-projection the pyramid's depth was drawn with, its jitter included, of offsets from the eye
/// it was drawn from. 4 = the lengths of their xyz. 5 = what makes a position tested such an offset. 6 = the pyramid's size and
/// its mips (0 for none: nothing is hidden).
uniform vec4 u_occlusion[7];

/// The most texels of the pyramid read each way. What shows is mostly settled by the first ones, so many cost little, and the
/// finer they are the less of what lies around a thing keeps it from being hidden.
#define OCCLUSION_TEXELS 8

/// Whether what shows from @p _low to @p _high on the screen, in clip space after its division by w, lies behind the pyramid: the
/// nearest depth it may have, @p _nearest, is farther than the farthest depth of the pyramid's texels under that rectangle, read at
/// the finest mip where it spans at most OCCLUSION_TEXELS of them each way. A pixel whose centre lies in the rectangle has its texel
/// among those, with a quarter of a texel to spare, which the projection's rounding stays within. What is wholly off the screen is
/// not hidden: the pyramid knows nothing of it.
bool is_rectangle_occluded(vec2 _low, vec2 _high, float _nearest)
{
	if(any(greaterThanEqual(_low, vec2_splat(1.0))) || any(lessThanEqual(_high, vec2_splat(-1.0))))
	{
		return false;
	}
	// The rectangle in texels of mip 0, x right and y down (clipToUv), cut to the screen: what lies past it shows nowhere.
	vec2 size = u_occlusion[6].xy;
	vec2 texel_low = clamp(vec2(_low.x * 0.5 + 0.5, 0.5 - _high.y * 0.5) * size, vec2_splat(0.0), size);
	vec2 texel_high = clamp(vec2(_high.x * 0.5 + 0.5, 0.5 - _low.y * 0.5) * size, vec2_splat(0.0), size);
	vec2 extent = texel_high - texel_low;
	// A rectangle one texel shorter than that can touch all of them.
	float largest = max(max(extent.x, extent.y) / float(OCCLUSION_TEXELS - 1), 1.0);
	int mip = int(ceil(log2(largest)));
	// log2 can round down just past a power of two.
	mip += largest > float(1 << mip) ? 1 : 0;
	mip = clamp(mip, 0, int(u_occlusion[6].z) - 1);
	ivec2 last_texel = last_pyramid_texel(size, mip);
	float to_mip = 1.0 / float(1 << mip);
	ivec2 first = min(ivec2(texel_low * to_mip), last_texel);
	ivec2 last = min(ivec2(texel_high * to_mip), last_texel);
	return is_behind_texels(s_occlusion_pyramid, first, last, mip, _nearest);
}

/// The clip space of the pyramid's depth: @p _offset is one from the eye that was drawn from with a w of 1, or a step with one of 0.
vec4 get_occlusion_clip(vec4 _offset)
{
	return vec4(dot(u_occlusion[0], _offset), dot(u_occlusion[1], _offset), dot(u_occlusion[2], _offset), dot(u_occlusion[3], _offset));
}

/// Whether the sphere at @p _center of @p _radius lies behind the pyramid wherever it shows. One that reaches behind the eye is not
/// hidden.
bool is_occluded(vec3 _center, float _radius)
{
	// Without a pyramid the rows are 0, and so is every w.
	vec4 clip = get_occlusion_clip(vec4(_center + u_occlusion[5].xyz, 1.0));
	// How far each of the four moves from the centre to the sphere's surface at most.
	vec4 reach = u_occlusion[4] * _radius;
	float near_w = clip.w - reach.w;
	float far_w = clip.w + reach.w;
	if(u_occlusion[6].z < 1.0 || near_w <= 0.0)
	{
		return false;
	}
	vec3 least = clip.xyz - reach.xyz;
	vec3 most = clip.xyz + reach.xyz;
	vec2 low = min(least.xy / near_w, least.xy / far_w);
	vec2 high = max(most.xy / near_w, most.xy / far_w);
	float nearest = nearerDepth(nearerDepth(least.z / near_w, most.z / near_w), nearerDepth(least.z / far_w, most.z / far_w));
	return is_rectangle_occluded(low, high, nearest);
}

/// is_occluded of a box, which may be skewed: @p _halfX, @p _halfY and @p _halfZ lead from @p _center to the middles of its sides.
bool is_box_occluded(vec3 _center, vec3 _halfX, vec3 _halfY, vec3 _halfZ)
{
	vec4 clip = get_occlusion_clip(vec4(_center + u_occlusion[5].xyz, 1.0));
	vec4 x = get_occlusion_clip(vec4(_halfX, 0.0));
	vec4 y = get_occlusion_clip(vec4(_halfY, 0.0));
	vec4 z = get_occlusion_clip(vec4(_halfZ, 0.0));
	if(u_occlusion[6].z < 1.0 || clip.w - abs(x.w) - abs(y.w) - abs(z.w) <= 0.0)
	{
		return false;
	}
	vec2 low = vec2_splat(1.0e30);
	vec2 high = vec2_splat(-1.0e30);
	float nearest = DEPTH_FAR;
	// In front of the eye nothing of a box lies past its corners on the screen, or nearer.
	for(int i = 0; i < 8; ++i)
	{
		vec4 corner = clip + x * ((i & 1) != 0 ? 1.0 : -1.0) + y * ((i & 2) != 0 ? 1.0 : -1.0) + z * ((i & 4) != 0 ? 1.0 : -1.0);
		vec3 seen = corner.xyz / corner.w;
		low = min(low, seen.xy);
		high = max(high, seen.xy);
		nearest = nearerDepth(nearest, seen.z);
	}
	return is_rectangle_occluded(low, high, nearest);
}

#endif // OCCLUSION_SH_HEADER_GUARD
