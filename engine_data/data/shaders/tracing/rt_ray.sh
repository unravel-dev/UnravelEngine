#ifndef __RT_RAY_SH__
#define __RT_RAY_SH__

/*
 * The types every ray tracer shares: a ray and the answer of a trace.
 *
 * A ray is in the space of the pass that traces it, as view_origin.sh defines it: GI passes are world-locked
 * (origin 0), camera passes trace offsets from u_view_origin. Every representation converts at its own boundary.
 *
 * rt_hit.t is where the trace stopped, and [t_min, t] is free of surfaces, found or not, unless the trace gave up on a
 * stretch of the ray (rt_hit.unresolved). A representation that finds surfaces only to within its cells (a distance
 * field) stops short of the surface it hit, by surface_offset: rt_hit_position adds it back for readers of a surface
 * store. An exact representation stops on the surface (surface_offset 0). A ray that starts inside a distance field's
 * surface stops at or before t_min (0 at the earliest): a caller that must tell it from a surface ahead compares t
 * with t_min.
 */

/// rt_hit.instance of a representation whose surfaces belong to no instance (a field composed of many), and of a miss.
#define RT_NO_INSTANCE 0xffffffffu
/// rt_hit.primitive of a representation without primitives, and of a miss.
#define RT_NO_PRIMITIVE 0xffffffffu

/// A ray from origin along the unit direction, traced over [t_min, t_max].
struct rt_ray
{
	vec3 origin;
	float t_min;
	vec3 direction;
	float t_max;
};

/// One trace's answer.
struct rt_hit
{
	/// A surface lies at t + surface_offset; otherwise nothing was found in [t_min, t_max] and t is t_max.
	bool found;
	/// The trace gave up on a stretch of the ray (a march out of steps): a surface before t may have been missed.
	bool unresolved;
	/// Where the trace stopped: [t_min, t] holds no surface, unless unresolved.
	float t;
	/// Found: how far past t the surface lies (a distance field's thickening); 0 for an exact representation.
	float surface_offset;
	/// Found: the unit normal out of the surface at t (a distance field's gradient), unless the trace was asked
	/// for none (RT_FLAG_NO_NORMAL).
	vec3 normal;
	/// Found: the size of the representation's cell that answered (a distance field level's voxel); 0 for an
	/// exact representation.
	float cell_size;
	/// Found: the instance the surface belongs to, or RT_NO_INSTANCE.
	uint instance;
	/// Found: the triangle hit, or RT_NO_PRIMITIVE.
	uint primitive;
	/// Found: where on the triangle, as the weights of its second and third corner; 0 without one.
	vec2 barycentrics;
};

/// The ray from @p origin along the unit @p direction over [@p t_min, @p t_max].
rt_ray rt_make_ray(vec3 origin, vec3 direction, float t_min, float t_max)
{
	rt_ray ray;
	ray.origin = origin;
	ray.t_min = t_min;
	ray.direction = direction;
	ray.t_max = t_max;
	return ray;
}

/// @p ray without a surface: what a trace starts from.
rt_hit rt_make_miss(rt_ray ray)
{
	rt_hit hit;
	hit.found = false;
	hit.unresolved = false;
	hit.t = ray.t_max;
	hit.surface_offset = 0.0;
	hit.normal = vec3(0.0, 1.0, 0.0);
	hit.cell_size = 0.0;
	hit.instance = RT_NO_INSTANCE;
	hit.primitive = RT_NO_PRIMITIVE;
	hit.barycentrics = vec2_splat(0.0);
	return hit;
}

/// A hit on @p instance that stopped at @p t, @p surface_offset short of its surface, in a cell of @p cell_size,
/// without its normal (as RT_FLAG_NO_NORMAL leaves it): a stored hit read back. rt_world_normal needs the instance
/// where the representation has one.
rt_hit rt_make_hit_without_normal(float t, float surface_offset, float cell_size, uint instance)
{
	rt_hit hit;
	hit.found = true;
	hit.unresolved = false;
	hit.t = t;
	hit.surface_offset = surface_offset;
	hit.normal = vec3(0.0, 1.0, 0.0);
	hit.cell_size = cell_size;
	hit.instance = instance;
	hit.primitive = RT_NO_PRIMITIVE;
	hit.barycentrics = vec2_splat(0.0);
	return hit;
}

/// A hit on triangle @p primitive of @p instance that stopped at @p t, without its normal: a stored hit of an exact
/// representation read back, at no particular point of the triangle.
rt_hit rt_make_triangle_hit(float t, uint instance, uint primitive)
{
	rt_hit hit = rt_make_hit_without_normal(t, 0.0, 0.0, instance);
	hit.primitive = primitive;
	return hit;
}

/**
 * @p p moved just off the surface it lies on, along that surface's unit normal @p n: a few float steps of the position
 * away (Wachter and Binder's offset), so a ray from there never hits the surface it leaves in an exact representation, at any
 * distance from the origin. For a ray stored for a later dispatch; one traced at once says that it starts on a surface
 * (rt_world_leave_surface in tracing/rt_world.sh).
 */
vec3 rt_offset_from_surface(vec3 p, vec3 n)
{
	const float near_origin = 1.0 / 32.0;
	const float float_scale = 1.0 / 65536.0;
	const float int_scale = 256.0;
	ivec3 steps = ivec3(n * int_scale);
	vec3 stepped = vec3(uintBitsToFloat(floatBitsToUint(p.x) + uint(p.x < 0.0 ? -steps.x : steps.x)),
	                    uintBitsToFloat(floatBitsToUint(p.y) + uint(p.y < 0.0 ? -steps.y : steps.y)),
	                    uintBitsToFloat(floatBitsToUint(p.z) + uint(p.z < 0.0 ? -steps.z : steps.z)));
	vec3 nudged = p + n * float_scale;
	return vec3(abs(p.x) < near_origin ? nudged.x : stepped.x,
	            abs(p.y) < near_origin ? nudged.y : stepped.y,
	            abs(p.z) < near_origin ? nudged.z : stepped.z);
}

/// The point of @p ray at distance @p t.
vec3 rt_ray_at(rt_ray ray, float t)
{
	return ray.origin + ray.direction * t;
}

/// The surface @p hit found along @p ray: past the stop by the representation's surface offset.
vec3 rt_hit_position(rt_ray ray, rt_hit hit)
{
	return rt_ray_at(ray, hit.t + hit.surface_offset);
}

#endif // __RT_RAY_SH__
