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
 *   RT_BACKEND_TRIANGLES    the scene's own triangles (tracing/rt_world_triangles.sh); a hit is exact and names its
 *                           instance, its triangle and the place on it
 *
 * RT_WORLD_EXACT is 1 where the representation's hits lie on the scene's triangles, 0 where they lie within its cells.
 * Only an exact one has
 *   rt_hit rt_trace_world_past(rt_ray ray, rt_world_options options, rt_hit passed)
 *                                                                  the first surface after the hit @p passed
 * and only one whose cells have one size at a place, or none, has
 *   float rt_world_cell_size(vec3 position)                        the cell_size a hit at @p position has
 *
 * An option names the representations that read it; the others ignore it. A representation defines rt_world_march
 * (rt_trace_world without the hit's normal), an exact one rt_world_march_past, and rt_world_normal; one whose hits a pass
 * stores for a later one in a ray list also RT_WORLD_HIT_WORDS, rt_pack_world_hit and rt_unpack_world_hit, which keep what
 * its rt_world_normal needs.
 */

#include "tracing/rt_ray.sh"

#define RT_BACKEND_GLOBAL_SDF 1
#define RT_BACKEND_MESH_SDF 2
#define RT_BACKEND_TRIANGLES 3

/// The hit's normal is left out (a distance field saves its gradient taps): rt_world_normal gives it where the
/// hit is shaded.
#define RT_FLAG_NO_NORMAL 1u
/// The surfaces around the ray's start are not hit until the ray has left them: the composed field thickens
/// surfaces only once the ray has kept clear of every surface, in place of thickening them with the distance
/// travelled, and a mesh's own field does not take a surface the ray starts on for a hit. For rays whose start may lie
/// inside the thickening of a surface they know nothing of (probes placed in space). An exact representation thickens
/// nothing and ignores it.
#define RT_FLAG_SKIP_START_SURFACES 2u
/// Where the representation is only partly covered (two-sided meshes: foliage, curtains), a share of the rays
/// passes, picked by noise at the options' noise coordinate and frame.
#define RT_FLAG_DITHER_COVERAGE 4u
/// Any surface along the ray answers, not only the first: the trace ends at the first one it meets. rt_world_occluded
/// asks for it. A representation that meets surfaces in the ray's order ignores it.
/// In an exact representation a surface whose material decides point by point whether it is there (a mask, a dither, an
/// opacity) does not end the trace: the nearest of those is the answer when nothing nearer was found. The caller asks its
/// material, then goes on from there with rt_trace_world_past. One that asks no material, as rt_world_occluded, takes
/// such a surface as solid.
#define RT_FLAG_ANY_HIT 8u
/// A stretch of the ray the trace gives up on (rt_hit.unresolved) blocks the ray in rt_world_occluded, so a missed
/// surface darkens instead of leaking light. Without it only a surface found blocks.
#define RT_FLAG_UNRESOLVED_BLOCKS 16u
/// The ray meets surfaces from both sides, whatever their materials cull: matter stops light whichever way it faces.
/// RT_BACKEND_TRIANGLES; a distance field has no sides.
#define RT_FLAG_BOTH_SIDES 32u

/// The categories of instances a ray may meet (rt_world_options.mask), eight bits: an instance is in one of them.
#define RT_MASK_SHADOW_CASTER 1u
/// Its material casts no shadow.
#define RT_MASK_SHADOWLESS 2u
#define RT_MASK_ALL 0xffu

/// How one trace runs.
struct rt_world_options
{
	/// RT_FLAG_* bits.
	uint flags;
	/// RT_BACKEND_TRIANGLES: the ray passes the instances of the categories left out (RT_MASK_*).
	uint mask;
	/// The ray starts on a surface, whose unit normal is start_normal, and must not find it again. A representation keeps
	/// them apart by as much as it needs: RT_BACKEND_GLOBAL_SDF starts the march past its voxels, farther at a grazing
	/// angle, RT_BACKEND_MESH_SDF as RT_FLAG_SKIP_START_SURFACES, RT_BACKEND_TRIANGLES starts a few float steps off it.
	/// rt_world_leave_surface sets both.
	bool starts_on_surface;
	vec3 start_normal;
	/// The ray ends on a surface it must not find (a light's own): RT_BACKEND_GLOBAL_SDF ends the march short of it.
	bool ends_on_surface;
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

/// No flags, every instance, a ray through free space, exact steps, a hit within a quarter of a mesh field's cell.
rt_world_options rt_world_default_options()
{
	rt_world_options options;
	options.flags = 0u;
	options.mask = RT_MASK_ALL;
	options.starts_on_surface = false;
	options.start_normal = vec3_splat(0.0);
	options.ends_on_surface = false;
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

/// @p options for a ray that starts on a surface whose unit normal is @p normal.
rt_world_options rt_world_leave_surface(rt_world_options options, vec3 normal)
{
	options.starts_on_surface = true;
	options.start_normal = normal;
	return options;
}

#if RT_WORLD_BACKEND == RT_BACKEND_GLOBAL_SDF
#include "tracing/rt_world_global_sdf.sh"
#elif RT_WORLD_BACKEND == RT_BACKEND_MESH_SDF
#include "tracing/rt_world_mesh_sdf.sh"
#elif RT_WORLD_BACKEND == RT_BACKEND_TRIANGLES
#include "tracing/rt_world_triangles.sh"
#else
#error "RT_WORLD_BACKEND names no world representation."
#endif

/// @p hit, which a march of @p ray found or not, with its normal unless @p options ask for none.
rt_hit rt_world_add_normal(rt_ray ray, rt_world_options options, rt_hit hit)
{
	BRANCH
	if(hit.found && (options.flags & RT_FLAG_NO_NORMAL) == 0u)
	{
		// After the march: in its loop, a group of rays would wait on the normal's reads once per ray that hits.
		hit.normal = rt_world_normal(ray, hit);
	}
	return hit;
}

/// The first surface along @p ray.
rt_hit rt_trace_world(rt_ray ray, rt_world_options options)
{
	return rt_world_add_normal(ray, options, rt_world_march(ray, options));
}

#if RT_WORLD_EXACT
/// The first surface along @p ray after @p passed, a hit of the same ray: for a ray that goes on through a surface. Every
/// surface comes up once, the two sheets of a two-sided plane included, in the same order on every graphics API.
rt_hit rt_trace_world_past(rt_ray ray, rt_world_options options, rt_hit passed)
{
	return rt_world_add_normal(ray, options, rt_world_march_past(ray, options, passed));
}
#endif

/// Whether any surface blocks @p ray in [t_min, t_max].
bool rt_world_occluded(rt_ray ray, rt_world_options options)
{
	options.flags |= RT_FLAG_NO_NORMAL | RT_FLAG_ANY_HIT;
	rt_hit hit = rt_trace_world(ray, options);
	bool gave_up = (options.flags & RT_FLAG_UNRESOLVED_BLOCKS) != 0u ? hit.unresolved : false;
	return hit.found || gave_up;
}

#endif // __RT_WORLD_SH__
