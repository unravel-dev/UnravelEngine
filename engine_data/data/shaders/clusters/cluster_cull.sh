/*
 * Picks the clusters a view draws: a group tests the clusters of one chunk. A cluster is drawn where the view sees it, the
 * error of its own triangles does not show and that of the group it was simplified in does. Every cluster of a group reads the
 * same spheres and errors, so they switch together and what is drawn has no cracks. One whose triangles would all be culled for
 * facing away is left out. The error allowed is the view's times what cs_cluster_coarsen.eshader decided.
 *
 * Read by cs_cluster_cull.eshader and, with CLUSTER_OCCLUSION, cs_cluster_occlusion.eshader. CLUSTER_COUNT counts what each
 * error allowance would draw, for cs_cluster_coarsen.eshader, and picks nothing.
 */

#include "../bgfx_compute.sh"
#include "../common.sh"
#include "clusters.sh"

/// cluster_record, CLUSTER_RECORD_ROWS rows each.
BUFFER_RO(s_cluster_records, uvec4, 0);
/// cluster_instance, CLUSTER_INSTANCE_ROWS rows each.
BUFFER_RO(s_cluster_instances, uvec4, 1);
/// cluster_chunk_draw: the draw, the first cluster, the clusters.
BUFFER_RO(s_cluster_chunks, uvec4, 2);
BUFFER_RW(s_cluster_counters, uint, 3);
#if !CLUSTER_COUNT
/// A row a drawn cluster: its first word, its counts, its draw and how many triangles of the draw lie before its own.
BUFFER_WO(s_cluster_drawn, uvec4, 4);
#endif
#if CLUSTER_OCCLUSION && !CLUSTER_COUNT
/// The clusters the first pass put aside, two words each: the first row of its record, and its draw.
BUFFER_RW(s_cluster_hidden, uint, 5);
/// x = the first draw of the pass, y = how many clusters s_cluster_hidden holds, 0 to let go of the hidden ones.
uniform vec4 u_cluster_pass;
#endif

/// 0 - 5 = the planes, 6 = the eye and the error scale, 7 = the near distance, the chunks, the rows of s_cluster_drawn, and how
/// many times larger the error allowance may get (1 where all have room).
uniform vec4 u_cluster_view[8];

#if CLUSTER_OCCLUSION
#include "../occlusion.sh"
#endif

#if CLUSTER_COUNT
/// What the clusters of the chunk add to the words of CLUSTER_COUNTER_STEPS.
SHARED uint g_steps[CLUSTER_COARSENING_STEPS * 2];
#endif

/// How a draw places its mesh in the view: the rows of the matrix, and the largest scale.
struct ClusterPlacement
{
	vec4 row0;
	vec4 row1;
	vec4 row2;
	float scale;
};

ClusterPlacement get_placement(uint _draw)
{
	uint row = _draw * uint(CLUSTER_INSTANCE_ROWS);
	ClusterPlacement placement;
	placement.row0 = uintBitsToFloat(s_cluster_instances[row]);
	placement.row1 = uintBitsToFloat(s_cluster_instances[row + 1u]);
	placement.row2 = uintBitsToFloat(s_cluster_instances[row + 2u]);
	placement.scale = uintBitsToFloat(s_cluster_instances[row + 3u].x);
	return placement;
}

/// A sphere of the mesh in the view.
vec4 place_sphere(ClusterPlacement _placement, vec4 _sphere)
{
	return vec4(ClusterToView(_placement.row0, _placement.row1, _placement.row2, _sphere.xyz), _sphere.w * _placement.scale);
}

bool is_seen(vec3 _center, float _radius)
{
	bool seen = true;
	for(int i = 0; i < 6; ++i)
	{
		seen = seen && dot(u_cluster_view[i].xyz, _center) + u_cluster_view[i].w <= _radius;
	}
	return seen;
}

/// With how many of the error allowances to choose from, which rise from the view's, an error shows that lies within the sphere
/// at @p _center. The one of the view is decided already unless they are counted.
uint count_showing_steps(vec3 _center, float _radius, float _error)
{
	vec4 eye = u_cluster_view[6];
#if CLUSTER_COUNT
	float times_allowed = _error * eye.w / ClusterReach(eye, u_cluster_view[7].x, _center, _radius);
	float steps_a_doubling = float(CLUSTER_COARSENING_STEPS - 1) / log2(u_cluster_view[7].w);
	return uint(clamp(ceil(log2(clamp(times_allowed, 1.0e-30, 1.0e30)) * steps_a_doubling), 0.0, float(CLUSTER_COARSENING_STEPS)));
#else
	if(u_cluster_view[7].w > 1.0)
	{
		eye.w /= uintBitsToFloat(s_cluster_counters[CLUSTER_COUNTER_COARSENING]);
	}
	return ClusterShowsError(eye, u_cluster_view[7].x, _center, _radius, _error) ? 1u : 0u;
#endif
}

#if !CLUSTER_COUNT
/// Draws the cluster at @p _record as a part of draw @p _draw.
void draw_cluster(uint _record, uint _draw)
{
	uint slot;
	atomicFetchAndAdd(s_cluster_counters[CLUSTER_COUNTER_CLUSTERS], 1u, slot);
	if(slot < uint(u_cluster_view[7].z))
	{
		uvec4 counts = s_cluster_records[_record + 3u];
		uint first_triangle;
		atomicFetchAndAdd(s_cluster_counters[uint(CLUSTER_COUNTER_DRAWS) + _draw], ClusterTriangleCount(counts.w), first_triangle);
		s_cluster_drawn[slot] = uvec4(counts.z, counts.w, _draw, first_triangle);
	}
}
#endif

#if CLUSTER_OCCLUSION
/// Whether the cluster at @p _record is hidden as a part of draw @p _draw.
bool is_hidden(uint _record, uint _draw)
{
	vec4 bounds = place_sphere(get_placement(_draw), uintBitsToFloat(s_cluster_records[_record]));
	return is_occluded(bounds.xyz, bounds.w);
}
#endif

#if CLUSTER_OCCLUSION && !CLUSTER_COUNT && !CLUSTER_REVEALED
/// Puts the cluster at @p _record of draw @p _draw aside for the second pass. False when there is no place left: it is drawn
/// then.
bool put_aside(uint _record, uint _draw)
{
	uint most = uint(u_cluster_pass.y);
	if(most == 0u)
	{
		return true;
	}
	uint slot;
	atomicFetchAndAdd(s_cluster_counters[CLUSTER_COUNTER_HIDDEN], 1u, slot);
	if(slot < most)
	{
		s_cluster_hidden[slot * 2u] = _record;
		s_cluster_hidden[slot * 2u + 1u] = _draw;
	}
	return slot < most;
}
#endif

/// The error allowances with which the view draws the cluster at @p _record as a part of draw @p _draw: those from x
/// on to before y, so none unless x is less.
uvec2 get_drawn_steps(uint _record, uint _draw)
{
	ClusterPlacement placement = get_placement(_draw);
	vec2 errors = uintBitsToFloat(s_cluster_records[_record + 3u].xy);

	// One expression decides both: a cluster and those that replace it have to agree to the last bit. It is drawn once its own
	// error does not show, x, for as long as that of its group does, y.
	uvec2 steps = uvec2(0u, 0u);
	for(uint i = 0u; i < 2u; ++i)
	{
		vec4 group = place_sphere(placement, uintBitsToFloat(s_cluster_records[_record + 1u + i]));
		float error = i == 0u ? errors.x : errors.y;
		steps = uvec2(steps.y, count_showing_steps(group.xyz, group.w, error * placement.scale));
	}
	vec4 bounds = uintBitsToFloat(s_cluster_records[_record]);
	vec4 placed_bounds = place_sphere(placement, bounds);
	vec4 viewpoint = uintBitsToFloat(s_cluster_instances[_draw * uint(CLUSTER_INSTANCE_ROWS) + 4u]);
	if(steps.x < steps.y && (!is_seen(placed_bounds.xyz, placed_bounds.w) ||
	                         ClusterFacesAway(viewpoint, bounds, uintBitsToFloat(s_cluster_records[_record + 4u]))))
	{
		steps = uvec2(0u, 0u);
	}
	return steps;
}

#if CLUSTER_REVEALED
NUM_THREADS(CLUSTER_CHUNK_SIZE, 1, 1)
void main()
{
	// A thread a cluster put aside.
	uint slot = ClusterGroupIndex(gl_WorkGroupID) * uint(CLUSTER_CHUNK_SIZE) + gl_LocalInvocationID.x;
	if(slot >= min(s_cluster_counters[CLUSTER_COUNTER_HIDDEN], uint(u_cluster_pass.y)))
	{
		return;
	}
	uint record = s_cluster_hidden[slot * 2u];
	uint draw = s_cluster_hidden[slot * 2u + 1u];
	if(!is_hidden(record, draw))
	{
		draw_cluster(record, uint(u_cluster_pass.x) + draw);
	}
}
#else
NUM_THREADS(CLUSTER_CHUNK_SIZE, 1, 1)
void main()
{
	uint chunk_index = ClusterGroupIndex(gl_WorkGroupID);
	uvec4 chunk = s_cluster_chunks[min(chunk_index, uint(u_cluster_view[7].y) - 1u)];
	bool has_cluster = chunk_index < uint(u_cluster_view[7].y) && gl_LocalInvocationID.x < chunk.z;
	uint record = (chunk.y + gl_LocalInvocationID.x) * uint(CLUSTER_RECORD_ROWS);
	uvec2 steps = uvec2(0u, 0u);
	if(has_cluster)
	{
		steps = get_drawn_steps(record, chunk.x);
	}
#if CLUSTER_COUNT
	uint word = gl_LocalInvocationID.x;
	if(word < uint(CLUSTER_COARSENING_STEPS * 2))
	{
		g_steps[word] = 0u;
	}
	barrier();
	if(steps.x < steps.y)
	{
		// It adds to the first of its steps and takes away after the last, so the sum up to a step is what that one draws.
		// One that is hidden is counted too, as the second pass may draw it, but its triangles are not.
		uint triangles = ClusterTriangleCount(s_cluster_records[record + 3u].w);
#if CLUSTER_OCCLUSION
		triangles = is_hidden(record, chunk.x) ? 0u : triangles;
#endif
		atomicAdd(g_steps[steps.x * 2u], 1u);
		atomicAdd(g_steps[steps.x * 2u + 1u], triangles);
		if(steps.y < uint(CLUSTER_COARSENING_STEPS))
		{
			atomicAdd(g_steps[steps.y * 2u], 4294967295u);
			atomicAdd(g_steps[steps.y * 2u + 1u], 0u - triangles);
		}
	}
	barrier();
	// The clusters of a chunk are of one level, so most of the words stay 0.
	if(word < uint(CLUSTER_COARSENING_STEPS * 2))
	{
		uint added = g_steps[word];
		if(added != 0u)
		{
			atomicAdd(s_cluster_counters[uint(CLUSTER_COUNTER_STEPS) + word], added);
		}
	}
#else
	if(steps.x >= steps.y)
	{
		return;
	}
#if CLUSTER_OCCLUSION
	// Not one condition: a language may evaluate both of its sides.
	if(is_hidden(record, chunk.x))
	{
		if(put_aside(record, chunk.x))
		{
			return;
		}
	}
#endif
	draw_cluster(record, chunk.x);
#endif
}
#endif
