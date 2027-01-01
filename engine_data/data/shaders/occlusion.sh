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

/// Whether the sphere at @p _center of @p _radius lies behind the pyramid wherever it shows: the nearest depth the sphere may
/// have is farther than the farthest depth of the pyramid's texels under a rectangle that holds it on the screen, read at the
/// finest mip where that rectangle spans at most OCCLUSION_TEXELS of them each way. A pixel whose centre lies in the rectangle
/// has its texel among those, with a quarter of a texel to spare, which the projection's rounding stays within. A sphere reaching
/// behind the eye, or wholly off the screen, is not hidden: the pyramid knows nothing of it.
bool is_occluded(vec3 _center, float _radius)
{
	// Without a pyramid the rows are 0, and so is every w.
	vec4 offset = vec4(_center + u_occlusion[5].xyz, 1.0);
	vec4 clip = vec4(dot(u_occlusion[0], offset), dot(u_occlusion[1], offset), dot(u_occlusion[2], offset), dot(u_occlusion[3], offset));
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
	if(any(greaterThanEqual(low, vec2_splat(1.0))) || any(lessThanEqual(high, vec2_splat(-1.0))))
	{
		return false;
	}
	// The rectangle in texels of mip 0, x right and y down (clipToUv), cut to the screen: what lies past it shows nowhere.
	vec2 size = u_occlusion[6].xy;
	vec2 texel_low = clamp(vec2(low.x * 0.5 + 0.5, 0.5 - high.y * 0.5) * size, vec2_splat(0.0), size);
	vec2 texel_high = clamp(vec2(high.x * 0.5 + 0.5, 0.5 - low.y * 0.5) * size, vec2_splat(0.0), size);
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
	return is_behind_texels(s_occlusion_pyramid, first, last, mip, nearest);
}

#endif // OCCLUSION_SH_HEADER_GUARD
