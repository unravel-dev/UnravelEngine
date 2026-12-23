#ifndef __RT_WORLD_MESH_SDF_SH__
#define __RT_WORLD_MESH_SDF_SH__

/*
 * The world representation of RT_BACKEND_MESH_SDF: the placed meshes' own distance fields, each as fine as its mesh
 * was baked, found through the world grid over the instances. Included by tracing/rt_world.sh.
 *
 * Binds what gi/sdf_common.sh declares: the brick atlas at stage 0 and the tables at stage 1.
 *
 * The ray walks the grid's cells and sphere traces each listed instance over the cell's own stretch of the ray, so
 * the cost follows the instances the ray passes near. An instance is listed in every cell its bounds touch: a hit in
 * one cell is final once the walk leaves the cells before it, and the stretches of all cells cover the whole ray. An
 * instance met again behind a hit costs one bounds test. The walk never skips a repeat on purpose: at a cell boundary
 * that would hang on a rounding, and a skipped instance silently stops occluding.
 *
 * A hit is a point within the acceptance distance of an instance's surface (rt_world_options.surface_reach of the
 * field's voxels, widened with travel by cone_slope up to one voxel); rt_hit.surface_offset is the field's reading
 * there, so t + surface_offset never passes the first surface, and rt_hit.cell_size is the field's voxel. An instance
 * march that spends RT_MESH_SDF_MAX_STEPS in one cell of the grid leaves rt_hit.unresolved set.
 *
 * Without a grid (nothing resident) every instance is tested.
 */

#include "gi/sdf_common.sh"

/// Hits lie within the acceptance distance of a field's surface.
#define RT_WORLD_EXACT 0

/// Steps of one instance's march in one cell of the grid before it gives up. The includer may set its own.
#ifndef RT_MESH_SDF_MAX_STEPS
#define RT_MESH_SDF_MAX_STEPS 64
#endif
/// Farther than any plane of the grid.
#define RT_MESH_SDF_NEVER 1e6
/// Cells a walk may visit. A ray crossing an n-cell grid diagonally touches about 3n: the limit only ends a walk whose
/// direction is degenerate.
#define RT_MESH_SDF_MAX_CELLS 256
/// Steps an instance visit may spend leaving the surface the ray starts on (rt_mesh_sdf_starts_on_surface). A ray
/// grazing that surface may never get clear of it: past these steps the instance does not occlude for the rest of the
/// cell, and the next cell tests it afresh.
#define RT_MESH_SDF_MAX_LEAVE_STEPS 8

/// Whether the ray starts within @p threshold of the instance's surface, so its first samples would hit the surface it
/// leaves. A signed field reading clearly negative is a start inside solid geometry, which does occlude.
bool rt_mesh_sdf_starts_on_surface(SdfInstance inst, SdfHeader header, vec3 origin, vec3 local_origin, float threshold)
{
	if(any(lessThan(origin, inst.world_bounds_min)) || any(greaterThan(origin, inst.world_bounds_max)))
	{
		return false;
	}
	float origin_distance = SdfSampleLocal(header, local_origin) * inst.local_to_world_scale;
	return origin_distance < threshold && (header.two_sided_thickness > 0.0 || origin_distance > -threshold);
}

/// Sphere traces instance @p index over [@p t_min, @p t_max] of @p ray and keeps its hit in @p result when it is the
/// nearest so far. The hit's normal is left to rt_world_normal, so a hit a nearer instance replaces never pays for it.
void rt_mesh_sdf_test_instance(int index, rt_ray ray, rt_world_options options, vec3 inverse_direction, float t_min,
                               float t_max, inout rt_hit result)
{
	// The bounds first, and only the bounds: most candidates of a dense cell end here, for two of the record's rows.
	vec3 bounds_min;
	vec3 bounds_max;
	SdfLoadInstanceBounds(index, bounds_min, bounds_max);
	float t_near;
	float t_far;
	if(!SdfIntersectBounds(ray.origin, inverse_direction, bounds_min, bounds_max, min(result.t, t_max), t_near, t_far))
	{
		return;
	}
	t_near = max(t_near, t_min);
	if(t_near > t_far)
	{
		return;
	}
	SdfInstance inst = SdfLoadInstance(index);
	SdfHeader header = SdfLoadHeader(inst.header_index);
	vec3 local_origin = SdfTransformPoint(inst.world_to_local_rows, ray.origin);
	// Not normalized: local_origin + local_direction * t is the local image of the world point at t.
	vec3 local_direction = SdfTransformDirection(inst.world_to_local_rows, ray.direction);
	// The acceptance is in the field's own voxels, since a field resolves nothing finer, and never above one voxel: a
	// field saturates, and a wider acceptance would make its whole bounding box a surface and keep a grazing ray caught
	// on the wall it started from.
	float reach = max(options.surface_reach * header.voxel_size * inst.local_to_world_scale, 1e-6);
	float voxel = header.voxel_size * inst.local_to_world_scale;
	bool leaving = false;
	float leave_best = -1e8;
	int leave_steps = 0;
	if((options.flags & RT_FLAG_SKIP_START_SURFACES) != 0u || options.starts_on_surface)
	{
		leaving = rt_mesh_sdf_starts_on_surface(inst, header, ray.origin, local_origin, reach);
	}
	float t = t_near;
	bool resolved = false;
	// LOOP: fxc would unroll a march whose step limit is a constant.
	LOOP
	for(int step_index = 0; step_index < RT_MESH_SDF_MAX_STEPS; ++step_index)
	{
		if(t > t_far)
		{
			resolved = true;
			break;
		}
		float distance = SdfSampleLocal(header, local_origin + local_direction * t) * inst.local_to_world_scale;
		float accept = min(max(reach, t * options.cone_slope), voxel);
		if(leaving)
		{
			// Clear of the surface. The way out rises steadily, so a reading that falls again by a voxel is another
			// fold of the same field, which the hit test below takes.
			if(distance >= accept || distance < leave_best - voxel)
			{
				leaving = false;
			}
			else if(header.two_sided_thickness > 0.0 || distance > -reach)
			{
				++leave_steps;
				if(leave_steps > RT_MESH_SDF_MAX_LEAVE_STEPS)
				{
					resolved = true;
					break;
				}
				leave_best = max(leave_best, distance);
				t += max(abs(distance), reach);
				continue;
			}
		}
		if(distance < accept)
		{
			if(t < result.t || !result.found)
			{
				result.found = true;
				result.t = t;
				result.surface_offset = max(distance, 0.0);
				result.cell_size = voxel;
				result.instance = uint(index);
			}
			resolved = true;
			break;
		}
		// The true distance, never more: a longer step could pass through the surface. The acceptance only keeps a
		// zero reading from stalling.
		t += max(distance, reach);
	}
	result.unresolved = result.unresolved || !resolved;
}

/// The gradient of the field of the instance @p hit found, where the trace stopped, in world space.
vec3 rt_world_normal(rt_ray ray, rt_hit hit)
{
	SdfInstance inst = SdfLoadInstance(int(hit.instance));
	SdfHeader header = SdfLoadHeader(inst.header_index);
	vec3 local_origin = SdfTransformPoint(inst.world_to_local_rows, ray.origin);
	vec3 local_direction = SdfTransformDirection(inst.world_to_local_rows, ray.direction);
	vec3 local_normal = SdfGradientLocal(header, local_origin + local_direction * hit.t);
	return normalize(SdfTransformNormal(inst.world_to_local_rows, local_normal));
}

/// Whether @p result settles an RT_FLAG_ANY_HIT trace before its walk ends: any hit does, and so does a march that gave
/// up where that blocks the ray (RT_FLAG_UNRESOLVED_BLOCKS).
bool rt_mesh_sdf_is_settled(rt_world_options options, rt_hit result)
{
	bool gave_up = (options.flags & RT_FLAG_UNRESOLVED_BLOCKS) != 0u ? result.unresolved : false;
	return (options.flags & RT_FLAG_ANY_HIT) != 0u && (result.found || gave_up);
}

/// The first surface along @p ray over the instances its cells of the grid list, without its normal; any of its
/// surfaces with RT_FLAG_ANY_HIT.
rt_hit rt_world_march(rt_ray ray, rt_world_options options)
{
	rt_hit result = rt_make_miss(ray);
	vec3 inverse_direction =
	    1.0 / max(abs(ray.direction), vec3_splat(1e-8)) * sign(ray.direction + vec3_splat(1e-20));
	bool settled = false;
	if(!u_sdf_grid_enabled)
	{
		LOOP
		for(int i = 0; i < u_sdf_instance_count && !settled; ++i)
		{
			rt_mesh_sdf_test_instance(i, ray, options, inverse_direction, ray.t_min, ray.t_max, result);
			settled = rt_mesh_sdf_is_settled(options, result);
		}
		return result;
	}
	vec3 grid_min = u_sdf_grid_origin;
	vec3 grid_max = u_sdf_grid_origin + u_sdf_grid_dim * u_sdf_grid_cell_size;
	float t_enter;
	float t_exit;
	if(!SdfIntersectBounds(ray.origin, inverse_direction, grid_min, grid_max, ray.t_max, t_enter, t_exit))
	{
		return result;
	}
	t_enter = max(t_enter, ray.t_min);
	if(t_enter > t_exit)
	{
		return result;
	}
	// Amanatides-Woo, clamped: a ray entering on a cell plane can round to a cell just outside the grid.
	vec3 dim = u_sdf_grid_dim;
	vec3 cell = floor((rt_ray_at(ray, t_enter) - grid_min) / u_sdf_grid_cell_size);
	cell = clamp(cell, vec3_splat(0.0), dim - vec3_splat(1.0));
	vec3 cell_step = sign(ray.direction);
	vec3 t_delta = vec3_splat(u_sdf_grid_cell_size) / max(abs(ray.direction), vec3_splat(1e-8));
	vec3 next_plane = grid_min + (cell + max(cell_step, vec3_splat(0.0))) * u_sdf_grid_cell_size;
	vec3 t_next = (next_plane - ray.origin) * inverse_direction;
	// An axis the ray does not move along never crosses a plane: its t_next would be huge with either sign.
	vec3 moving = step(vec3_splat(1e-7), abs(ray.direction));
	t_next = mix(vec3_splat(RT_MESH_SDF_NEVER), t_next, moving);
	t_delta = mix(vec3_splat(RT_MESH_SDF_NEVER), t_delta, moving);
	float t_cell_enter = t_enter;
	LOOP
	for(int visited = 0; visited < RT_MESH_SDF_MAX_CELLS; ++visited)
	{
		float t_step = min(t_next.x, min(t_next.y, t_next.z));
		float t_cell_min = max(ray.t_min, t_cell_enter);
		float t_cell_max = min(ray.t_max, min(t_step, t_exit));
		int cell_index = int(cell.x + cell.y * dim.x + cell.z * dim.x * dim.y);
		uvec2 entries = SdfLoadGridCell(uint(cell_index));
		LOOP
		for(uint entry = entries.x; entry < entries.y && !settled; ++entry)
		{
			rt_mesh_sdf_test_instance(SdfLoadGridInstance(entry), ray, options, inverse_direction, t_cell_min,
			                          t_cell_max, result);
			settled = rt_mesh_sdf_is_settled(options, result);
		}
		// Past the grid, or past the hit: an instance that could be nearer was listed in the cells before.
		if(settled || t_step > t_exit || (result.found && t_step > result.t))
		{
			break;
		}
		// The mask steps two axes at once where the ray crosses a corner exactly.
		vec3 crossed = step(t_next, vec3_splat(t_step));
		cell += crossed * cell_step;
		t_next += crossed * t_delta;
		t_cell_enter = t_step;
		if(any(lessThan(cell, vec3_splat(0.0))) || any(greaterThan(cell, dim - vec3_splat(1.0))))
		{
			break;
		}
	}
	return result;
}

#endif // __RT_WORLD_MESH_SDF_SH__
