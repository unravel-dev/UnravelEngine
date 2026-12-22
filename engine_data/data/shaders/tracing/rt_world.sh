#ifndef __RT_WORLD_SH__
#define __RT_WORLD_SH__

/*
 * Rays through the scene's world representation. The includer picks the representation with RT_WORLD_BACKEND and
 * calls the same functions whichever it is:
 *
 *   rt_hit rt_trace_world(rt_ray ray, rt_world_options options)    the first surface along the ray
 *   bool rt_world_occluded(rt_ray ray, rt_world_options options)   whether any surface may block the ray
 *   vec3 rt_world_normal(rt_ray ray, rt_hit hit)                   the normal of a hit traced with RT_FLAG_NO_NORMAL
 *
 * Representations:
 *   RT_BACKEND_GLOBAL_SDF   the global distance field clipmap (tracing/rt_world_global_sdf.sh, which names the
 *                           stages it binds)
 *   RT_BACKEND_MESH_SDF     the placed meshes' own distance fields (tracing/rt_world_mesh_sdf.sh); a hit names its
 *                           instance
 *
 * An option names the representations that read it; the others ignore it. A representation defines rt_world_march
 * (rt_trace_world without the hit's normal) and rt_world_normal; one whose hits a pass stores for a later one also
 * RT_WORLD_HIT_WORDS, rt_pack_world_hit and rt_unpack_world_hit, which keep what its rt_world_normal needs.
 */

#include "tracing/rt_ray.sh"

#define RT_BACKEND_GLOBAL_SDF 1
#define RT_BACKEND_MESH_SDF 2

/// The hit's normal is left out (a distance field saves its gradient taps): rt_world_normal gives it where the
/// hit is shaded.
#define RT_FLAG_NO_NORMAL 1u
/// The surfaces around the ray's start are not hit until the ray has left them: the composed field thickens
/// surfaces only once the ray has kept clear of every surface, in place of thickening them with the distance
/// travelled, and a mesh's own field does not take the surface the ray starts on for a hit. For rays whose start may
/// lie inside a surface's thickening (probes placed in space, rays leaving a surface). An exact representation
/// thickens nothing and ignores it.
#define RT_FLAG_SKIP_START_SURFACES 2u
/// Where the representation is only partly covered (two-sided meshes: foliage, curtains), a share of the rays
/// passes, picked by noise at the options' noise coordinate and frame.
#define RT_FLAG_DITHER_COVERAGE 4u
/// Any surface along the ray answers, not only the first: the trace ends at the first one it meets. rt_world_occluded
/// asks for it. A representation that meets surfaces in the ray's order ignores it.
#define RT_FLAG_ANY_HIT 8u
/// A stretch of the ray the trace gives up on (rt_hit.unresolved) blocks the ray in rt_world_occluded, so a missed
/// surface darkens instead of leaking light. Without it only a surface found blocks.
#define RT_FLAG_UNRESOLVED_BLOCKS 16u

/// How one trace runs.
struct rt_world_options
{
	/// RT_FLAG_* bits.
	uint flags;
	/// RT_BACKEND_GLOBAL_SDF: the march starts this many half voxels of the level where the ray is along it, so a ray
	/// leaving a surface at a grazing angle does not find it again.
	float start_bias;
	/// RT_BACKEND_GLOBAL_SDF: the march ends this many half voxels short of t_max (a shadow ray ending on a light's
	/// surface).
	float end_bias;
	/// RT_BACKEND_GLOBAL_SDF: each step advances this many times the free distance: 1 is exact, more passes thin
	/// features faster, less is safer.
	float step_scale;
	/// RT_BACKEND_MESH_SDF: a surface this near, in cells of its own field, is a hit. Smaller lets a ray pass closer to
	/// fine detail.
	float surface_reach;
	/// RT_BACKEND_MESH_SDF: the ray's footprint, metres of radius per metre travelled: surface_reach grows to it, up to
	/// one cell, so a ray grazing a far surface ends on it instead of spending its steps; 0 for a ray without width.
	float cone_slope;
	/// RT_FLAG_DITHER_COVERAGE: the ray's noise coordinate (a texel position) and a small frame counter (the GI
	/// passes' frame % 8): a marching representation draws a new noise per frame and step from them.
	vec2 noise_coord;
	float noise_frame;
};

/// No flags, no biases, exact steps, a hit within a quarter of a mesh field's cell.
rt_world_options rt_world_default_options()
{
	rt_world_options options;
	options.flags = 0u;
	options.start_bias = 0.0;
	options.end_bias = 0.0;
	options.step_scale = 1.0;
	options.surface_reach = 0.25;
	options.cone_slope = 0.0;
	options.noise_coord = vec2_splat(0.0);
	options.noise_frame = 0.0;
	return options;
}

/// @p options with partly covered space dithered by the noise at @p noise_coord in frame @p noise_frame.
rt_world_options rt_world_dither_coverage(rt_world_options options, vec2 noise_coord, float noise_frame)
{
	options.flags |= RT_FLAG_DITHER_COVERAGE;
	options.noise_coord = noise_coord;
	options.noise_frame = noise_frame;
	return options;
}

#if RT_WORLD_BACKEND == RT_BACKEND_GLOBAL_SDF
#include "tracing/rt_world_global_sdf.sh"
#elif RT_WORLD_BACKEND == RT_BACKEND_MESH_SDF
#include "tracing/rt_world_mesh_sdf.sh"
#else
#error "RT_WORLD_BACKEND names no world representation."
#endif

/// The first surface along @p ray.
rt_hit rt_trace_world(rt_ray ray, rt_world_options options)
{
	rt_hit hit = rt_world_march(ray, options);
	BRANCH
	if(hit.found && (options.flags & RT_FLAG_NO_NORMAL) == 0u)
	{
		// After the march: in its loop, a group of rays would wait on the gradient's taps once per ray that hits.
		hit.normal = rt_world_normal(ray, hit);
	}
	return hit;
}

/// Whether any surface blocks @p ray in [t_min, t_max].
bool rt_world_occluded(rt_ray ray, rt_world_options options)
{
	options.flags |= RT_FLAG_NO_NORMAL | RT_FLAG_ANY_HIT;
	rt_hit hit = rt_trace_world(ray, options);
	bool gave_up = (options.flags & RT_FLAG_UNRESOLVED_BLOCKS) != 0u ? hit.unresolved : false;
	return hit.found || gave_up;
}

#endif // __RT_WORLD_SH__
