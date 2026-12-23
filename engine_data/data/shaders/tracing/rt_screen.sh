#ifndef __RT_SCREEN_SH__
#define __RT_SCREEN_SH__

/*
 * Rays through what the view shows: the depth buffer, taken for a surface with some thickness behind it.
 *
 *   rt_make_screen_ray(ray, near_stop)                 a ray of the pass's space, on screen
 *   rt_make_screen_ray_from_pixel(start, view_ray)     a ray that leaves a pixel's surface, given in view space
 *   rt_trace_screen(hiz, ray, options)                 the first surface the ray passes behind, through the depth
 *                                                      pyramid (Hi-Z)
 *   rt_begin_screen_walk, rt_next_screen_sample        equal steps over a depth buffer, whose samples the caller
 *                                                      judges; needs no pyramid, so it runs without compute
 *
 * A screen ray runs in screen uv (xy) and device depth (z), where a projection keeps it straight. The depth buffer
 * knows the nearest surface of each pixel alone, so the screen never answers a ray for good: a trace without a hit
 * says how far the ray is free (rt_screen_hit.position), and another tracer takes it from there.
 *
 * The pyramid holds the nearest depth under each texel, level 0 at full resolution (cs_hiz_downsample.eshader): a ray
 * in front of a texel's depth is in front of everything under it.
 *
 * The includer declares the samplers and passes them in.
 */

#include "tracing/rt_ray.sh"

/// A ray in screen uv (xy) and device depth (z), from start to end.
struct rt_screen_ray
{
	/// False when the ray starts off screen: the screen says nothing about it.
	bool valid;
	vec3 start;
	vec3 end;
	/// Metres from start to end.
	float world_length;
};

/// Screen uv (xy) and device depth (z) of a clip-space position.
vec3 rt_clip_to_screen(vec4 clip)
{
	vec3 ndc = clip.xyz / clip.w;
	return vec3(clipToUv(ndc.xy * 0.5 + 0.5), ndc.z);
}

/// Screen uv and device depth of a position in the pass's space (view_origin.sh).
vec3 rt_world_to_screen(vec3 position)
{
	return rt_clip_to_screen(mul(u_viewProj, vec4(position, 1.0)));
}

/// Screen uv and device depth of a view-space position.
vec3 rt_view_to_screen(vec3 position)
{
	return rt_clip_to_screen(mul(u_proj, vec4(position, 1.0)));
}

/// How far a ray from view depth @p view_depth runs, at most @p max_distance: one toward the camera
/// (@p view_direction_z < 0) ends @p near_stop of the way to the camera plane, behind which nothing projects.
float rt_screen_ray_length(float view_depth, float view_direction_z, float max_distance, float near_stop)
{
	float ray_length = max_distance;
	if(view_direction_z < 0.0)
	{
		ray_length = min(-near_stop * view_depth / view_direction_z, ray_length);
	}
	return ray_length;
}

/// @p ray (in the pass's space) on screen; one toward the camera ends @p near_stop (< 1) of the way to the camera plane.
rt_screen_ray rt_make_screen_ray(rt_ray ray, float near_stop)
{
	vec3 origin = rt_ray_at(ray, ray.t_min);
	rt_screen_ray screen;
	screen.start = rt_world_to_screen(origin);
	screen.end = screen.start;
	screen.world_length = 0.0;
	screen.valid = all(greaterThanEqual(screen.start, vec3_splat(0.0))) &&
	               all(lessThanEqual(screen.start, vec3_splat(1.0)));
	if(!screen.valid)
	{
		return screen;
	}
	screen.world_length = rt_screen_ray_length(mul(u_view, vec4(origin, 1.0)).z, mul(u_view, vec4(ray.direction, 0.0)).z,
	                                           ray.t_max - ray.t_min, near_stop);
	screen.end = rt_world_to_screen(origin + ray.direction * screen.world_length);
	return screen;
}

/// The share of the way to the camera plane a ray from a pixel runs toward it.
#define RT_SCREEN_NEAR_STOP 0.99

/// A ray that leaves a pixel's surface: @p start is the pixel's screen uv and device depth, @p view_ray the ray from
/// there in view space, over [0, t_max].
rt_screen_ray rt_make_screen_ray_from_pixel(vec3 start, rt_ray view_ray)
{
	rt_screen_ray screen;
	screen.valid = true;
	screen.start = start;
	screen.world_length =
	    rt_screen_ray_length(view_ray.origin.z, view_ray.direction.z, view_ray.t_max, RT_SCREEN_NEAR_STOP);
	screen.end = rt_view_to_screen(rt_ray_at(view_ray, screen.world_length));
	return screen;
}

/// How far short of the screen's edges and of the far plane a ray cut at them ends, in shares of the screen and of the
/// way there: far enough that rounding never puts a point of it past them, so its texels need no clamp and the far
/// plane, where nothing was drawn, is never a surface it meets.
#define RT_SCREEN_EDGE 1e-6

/// The share t in [0, 1] of @p delta (screen uv and device depth) at which @p start + t delta leaves what the screen
/// shows, at its edges or at the far plane; 1 when it stays inside.
float rt_screen_exit(vec3 start, vec3 delta)
{
	vec2 edge = vec2(delta.x < 0.0 ? RT_SCREEN_EDGE : 1.0 - RT_SCREEN_EDGE,
	                 delta.y < 0.0 ? RT_SCREEN_EDGE : 1.0 - RT_SCREEN_EDGE);
	float t_x = delta.x != 0.0 ? (edge.x - start.x) / delta.x : 1.0;
	float t_y = delta.y != 0.0 ? (edge.y - start.y) / delta.y : 1.0;
	float away = depthAwayDelta(delta.z);
	float t_far = away > 0.0 ? (1.0 - RT_SCREEN_EDGE) * depthInFrontBy(start.z, DEPTH_FAR) / away : 1.0;
	return saturate(min(min(t_x, t_y), t_far));
}

/// The thickness of a trace whose caller judges how deep a ray passes behind the surface (rt_screen_hit_confidence):
/// every surface the ray passes behind is a hit.
#define RT_SCREEN_ANY_THICKNESS 1.0e6

/// How rt_trace_screen runs.
struct rt_screen_options
{
	/// The pyramid: level 0's size in texels and its last level.
	ivec2 hiz_size;
	int last_level;
	/// Texels read at most.
	int max_iterations;
	/// A surface is as thick as thickness metres + relative_thickness times its view depth: a ray that passes behind it
	/// by less meets it, one that passes deeper runs behind it.
	float thickness;
	float relative_thickness;
};

/// A trace through @p hiz, a pyramid of every level down to one texel. A pass that traces several rays asks once: it
/// reads the texture's size.
rt_screen_options rt_make_screen_options(sampler2D hiz, int max_iterations, float thickness, float relative_thickness)
{
	rt_screen_options options;
	options.hiz_size = textureSize(hiz, 0);
	options.last_level = int(floor(log2(float(max(options.hiz_size.x, options.hiz_size.y)))));
	options.max_iterations = max_iterations;
	options.thickness = thickness;
	options.relative_thickness = relative_thickness;
	return options;
}

/// One screen trace's answer. Everything before position is in front of the depth buffer, whatever the ending.
struct rt_screen_hit
{
	/// The ray meets a surface at position.
	bool found;
	/// The trace stopped at position because its iterations ran out.
	bool out_of_iterations;
	/// Screen uv and device depth where the trace stopped: the hit; the ray's end, the screen's edge or the far plane; the
	/// last texel boundary before the ray ran behind a surface; or where the iterations ran out.
	vec3 position;
	/// Where a caller that takes no answer from the trace resumes the ray: position, or for a hit the last texel boundary
	/// before it.
	vec3 last_free;
	/// Found: the depth buffer's device depth at the hit.
	float surface_depth;
};

/// The first surface @p ray passes behind, through the depth pyramid @p hiz. The ray steps out of its start texel
/// untested, so the surface it leaves is never its hit. It then descends the pyramid where it would pass behind a
/// texel's nearest depth and climbs where it skips a whole texel; passing behind a texel of level 0 ends it (a hit taken
/// from a coarser level would snap to that level's texels, which shows as blocks no denoiser removes).
rt_screen_hit rt_trace_screen(sampler2D hiz, rt_screen_ray ray, rt_screen_options options)
{
	rt_screen_hit result;
	result.found = false;
	result.out_of_iterations = false;
	result.position = ray.start;
	result.last_free = ray.start;
	result.surface_depth = ray.start.z;
	vec3 delta = ray.end - ray.start;
	delta *= rt_screen_exit(ray.start, delta);
	if(dot(delta.xy, delta.xy) < 1e-12)
	{
		return result;
	}
	vec3 inv_delta = vec3(delta.x != 0.0 ? 1.0 / delta.x : 1e30, delta.y != 0.0 ? 1.0 / delta.y : 1e30,
	                      delta.z != 0.0 ? 1.0 / delta.z : 1e30);
	// From a texel's lower corner to the boundary ahead of the ray, in texels, and 0.005 texel past it.
	vec2 ahead = vec2(delta.x < 0.0 ? -0.005 : 1.005, delta.y < 0.0 ? -0.005 : 1.005);
	bool runs_away = depthAwayDelta(delta.z) > 0.0;
	vec2 plane0 = (floor(ray.start.xy * vec2(options.hiz_size)) + ahead) / vec2(options.hiz_size);
	vec2 t_xy0 = (plane0 - ray.start.xy) * inv_delta.xy;
	float t = min(t_xy0.x, t_xy0.y);
	// A ray inside its start texel never leaves it: nothing to trace.
	vec3 p = t >= 1.0 ? ray.start : ray.start + t * delta;
	float t_free = 0.0;
	int mip = 0;
	float tile_z = ray.start.z;
	LOOP
	for(int iteration = 0; iteration < options.max_iterations; ++iteration)
	{
		if(mip < 0 || t >= 1.0)
		{
			break;
		}
		// The level's size as the texture has it: asking the texture costs a read.
		ivec2 mip_size = max(options.hiz_size >> mip, ivec2(1, 1));
		vec2 texel_p = p.xy * vec2(mip_size);
		tile_z = texelFetch(hiz, ivec2(texel_p), mip).x;
		vec2 plane = (floor(texel_p) + ahead) / vec2(mip_size);
		vec2 t_xy = (plane - ray.start.xy) * inv_delta.xy;
		float t_z = runs_away ? (tile_z - ray.start.z) * inv_delta.z : 1.0;
		float t_intersect = min(min(t_xy.x, t_xy.y), t_z);
		bool above = isDepthNearer(p.z, tile_z);
		bool skipped = above && t_intersect != t_z;
		if(skipped)
		{
			t_free = t_intersect;
		}
		if(above)
		{
			t = t_intersect;
		}
		p = ray.start + min(t, 1.0) * delta;
		mip = min(mip + (skipped ? 1 : -1), options.last_level);
	}
	result.out_of_iterations = mip >= 0 && t < 1.0;
	result.position = p;
	result.last_free = p;
	if(mip < 0 && t < 1.0)
	{
		// The texel read last is the one the ray stopped in.
		result.surface_depth = tile_z;
		// Through the inverse projection, which holds for an orthographic view too.
		float surface_z = computeViewSpacePosition(p.xy, tile_z).z;
		float ray_z = computeViewSpacePosition(p.xy, p.z).z;
		result.found = (ray_z - surface_z) < options.relative_thickness * max(surface_z, 1e-5) + options.thickness;
		result.last_free = ray.start + t_free * delta;
		if(!result.found)
		{
			result.position = result.last_free;
		}
	}
	return result;
}

/// The share of a value read at screen @p uv that counts: 1 inside, falling to 0 over @p band (shares of the screen)
/// at its edges, so what leaves the screen fades instead of vanishing.
float rt_screen_border_fade(vec2 uv, vec2 band)
{
	vec2 border = smoothstep(vec2_splat(0.0), band, uv) * (1.0 - smoothstep(1.0 - band, vec2_splat(1.0), uv));
	return border.x * border.y;
}

/// The same as a round vignette: 1 while |2 uv - 1| stays below @p offset / @p scale, 0 at the edges (offset = scale - 1).
float rt_screen_vignette(vec2 uv, float scale, float offset)
{
	vec2 v = saturate(scale * abs(uv * 2.0 - 1.0) - offset);
	return saturate(1.0 - dot(v, v));
}

/// How much the view depth of the surface at @p hit changes from its texel to the next, in metres. A ray that meets the
/// surface stops up to that far behind the texel's depth: centimetres close by, metres on a floor or a ceiling seen from
/// afar at a flat angle. Along an axis where both neighbours lie on the same side of the texel (a pole in front of a
/// wall) the texel shows no slope, and the change is 0. @p hiz is the pyramid the ray was traced through.
float rt_screen_depth_step(sampler2D hiz, rt_screen_hit hit)
{
	ivec2 last = textureSize(hiz, 0) - ivec2(1, 1);
	ivec2 texel = ivec2(hit.position.xy * vec2(last + ivec2(1, 1)));
	vec4 neighbours = vec4(texelFetch(hiz, ivec2(max(texel.x - 1, 0), texel.y), 0).x,
	                       texelFetch(hiz, ivec2(texel.x, max(texel.y - 1, 0)), 0).x,
	                       texelFetch(hiz, ivec2(min(texel.x + 1, last.x), texel.y), 0).x,
	                       texelFetch(hiz, ivec2(texel.x, min(texel.y + 1, last.y)), 0).x);
	// View depth from device depth, through the inverse projection, which holds for an orthographic view too.
	vec2 per_depth = mul(u_invProj, vec4(0.0, 0.0, 1.0, 0.0)).zw;
	vec2 at_zero = mul(u_invProj, vec4(0.0, 0.0, 0.0, 1.0)).zw;
	vec4 view_z = (neighbours * per_depth.x + at_zero.x) / (neighbours * per_depth.y + at_zero.y);
	float surface_z = (hit.surface_depth * per_depth.x + at_zero.x) / (hit.surface_depth * per_depth.y + at_zero.y);
	vec2 before = vec2_splat(surface_z) - view_z.xy;
	vec2 after = view_z.zw - vec2_splat(surface_z);
	vec2 change = min(abs(before), abs(after)) * step(vec2_splat(0.0), before * after);
	return change.x + change.y;
}

/// How far a hit can be trusted, in [0, 1], for a caller that takes the image at the hit for what the ray meets:
/// 0 where the surface there faces away from the ray (the image shows its other side) or where the ray passes
/// @p tolerance metres or more behind it, on top of the surface's own depth step (rt_screen_depth_step). Full up to half
/// the tolerance: a ramp from 0 would show a small gap as a hit half taken. The hit comes from a trace with
/// RT_SCREEN_ANY_THICKNESS. @p view_ray is the way from the ray's origin to @p view_hit, the hit in view space,
/// @p view_normal the surface's normal there, @p hiz the pyramid the ray was traced through.
float rt_screen_hit_confidence(sampler2D hiz, rt_screen_hit hit, vec3 view_hit, vec3 view_ray, vec3 view_normal,
                               float tolerance)
{
	if(dot(view_ray, view_normal) > 0.0)
	{
		return 0.0;
	}
	float gap = length(view_hit - computeViewSpacePosition(hit.position.xy, hit.surface_depth));
	BRANCH
	if(gap > 0.5 * tolerance)
	{
		// The gap may be the surface's own slope, which only the texels around the hit tell.
		gap -= rt_screen_depth_step(hiz, hit);
	}
	return 1.0 - smoothstep(0.5 * tolerance, tolerance, gap);
}

/// Equal steps along a screen ray over a depth buffer. The caller's loop judges each sample and ends the walk:
///
///   rt_screen_walk walk = rt_begin_screen_walk(depth_size, start, delta, steps, offset);
///   LOOP while(rt_next_screen_sample(depth, walk)) { if(<the sample is a hit>) { ...; break; } }
struct rt_screen_walk
{
	/// The walk: sample i (from 0) lies at the share (i + 1 + offset) / steps of delta.
	vec3 start;
	vec3 delta;
	float offset;
	float inverse_steps;
	int steps;
	int index;
	/// The depth buffer's size in texels.
	ivec2 depth_size;
	/// The sample: its share of delta, its screen uv and device depth, the texel it falls into and the depth buffer's
	/// device depth there.
	float t;
	vec3 position;
	ivec2 texel;
	float surface_depth;
};

/// A walk of @p steps samples along @p delta from @p start (screen uv and device depth), each moved @p offset steps
/// along it (a dither), over a depth buffer of @p depth_size texels.
rt_screen_walk rt_begin_screen_walk(ivec2 depth_size, vec3 start, vec3 delta, int steps, float offset)
{
	rt_screen_walk walk;
	walk.start = start;
	walk.delta = delta;
	walk.offset = offset;
	walk.inverse_steps = 1.0 / float(steps);
	walk.steps = steps;
	walk.index = 0;
	walk.depth_size = depth_size;
	walk.t = 0.0;
	walk.position = start;
	walk.texel = ivec2(0, 0);
	walk.surface_depth = start.z;
	return walk;
}

/// Moves @p walk to its next sample; false past the last one or off screen.
bool rt_next_screen_sample(sampler2D depth, inout rt_screen_walk walk)
{
	walk.t = (float(walk.index) + 1.0 + walk.offset) * walk.inverse_steps;
	walk.position = walk.start + walk.delta * walk.t;
	bool is_sample = walk.index < walk.steps && all(greaterThanEqual(walk.position.xy, vec2_splat(0.0))) &&
	                 all(lessThanEqual(walk.position.xy, vec2_splat(1.0)));
	++walk.index;
	if(is_sample)
	{
		walk.texel = min(ivec2(walk.position.xy * vec2(walk.depth_size)), walk.depth_size - ivec2(1, 1));
		walk.surface_depth = texelFetch(depth, walk.texel, 0).x;
	}
	return is_sample;
}

#endif // __RT_SCREEN_SH__
