/*
 * Picks the clusters a view draws: a group tests the clusters of one chunk that cluster_chunks.sh listed. A cluster is drawn
 * where the view sees it, the error of its own triangles does not show and that of the group it was simplified in does. Every
 * cluster of a group reads the same spheres and errors, so they switch together and what is drawn has no cracks. One whose
 * triangles would all be culled for facing away is left out. The error allowed is the view's; when what that draws finds no room, all of it is picked again, with
 * the view's times what cs_cluster_coarsen.eshader decided.
 *
 * Read by cs_cluster_cull.eshader and, with CLUSTER_OCCLUSION, cs_cluster_occlusion.eshader. CLUSTER_COUNT counts what each
 * error allowance would draw, for cs_cluster_coarsen.eshader, and picks nothing.
 */

#include "../bgfx_compute.sh"
#include "../common.sh"
#include "cluster_tests.sh"

/// cluster_record, CLUSTER_RECORD_ROWS rows each.
BUFFER_RO(s_cluster_records, uvec4, 0);
/// CLUSTER_LISTED_WORDS words for each chunk listed.
BUFFER_RO(s_cluster_listed, uint, 2);
#if !CLUSTER_COUNT
/// CLUSTER_DRAWN_WORDS words for each cluster picked.
BUFFER_WO(s_cluster_drawn, uint, 4);
#endif
/// cluster_group_record, CLUSTER_GROUP_ROWS rows each.
BUFFER_RO(s_cluster_groups, uvec4, 5);
#if CLUSTER_COUNT
/// What the clusters of the chunk add to the words of CLUSTER_COUNTER_STEPS.
SHARED uint g_steps[CLUSTER_COARSENING_STEPS * 2];
#elif CLUSTER_OCCLUSION && !CLUSTER_REVEALED
/// A bit for each cluster of the chunk that is hidden.
SHARED uint g_hidden[CLUSTER_HIDDEN_MASK_WORDS];
#endif

/// With how many of the error allowances to choose from, which rise from the view's, an error shows that is @p _timesAllowed times the
/// view's. The one of the view is decided already unless they are counted.
uint count_showing_steps(float _timesAllowed)
{
#if CLUSTER_COUNT
	float steps_a_doubling = float(CLUSTER_COARSENING_STEPS - 1) / log2(u_cluster_pass[1].w);
	return uint(clamp(ceil(log2(clamp(_timesAllowed, 1.0e-30, 1.0e30)) * steps_a_doubling), 0.0, float(CLUSTER_COARSENING_STEPS)));
#else
	return _timesAllowed > 1.0 ? 1u : 0u;
#endif
}

#if !CLUSTER_COUNT
/// Draws cluster @p _cluster of instance @p _instance.
void draw_cluster(uint _cluster, uint _instance)
{
	uint slot;
	atomicFetchAndAdd(s_cluster_counters[CLUSTER_COUNTER_CLUSTERS], 1u, slot);
	if(slot >= uint(u_cluster_pass[1].y))
	{
		return;
	}
	// The rest of its words is for cs_cluster_triangles.eshader.
	uint word = slot * uint(CLUSTER_DRAWN_WORDS);
	s_cluster_drawn[word] = _cluster;
	s_cluster_drawn[word + 1u] = _instance;
}
#endif

#if CLUSTER_OCCLUSION
/// Whether cluster @p _cluster of instance @p _instance is hidden.
bool is_hidden(uint _cluster, uint _instance)
{
	ClusterPlacedBox bounds = place_box(get_placement(_instance), s_cluster_records[_cluster * uint(CLUSTER_RECORD_ROWS)]);
	return is_box_occluded(bounds.center, bounds.half_x, bounds.half_y, bounds.half_z);
}
#endif

/// cluster_facing::make: the viewpoint of the view in the space of the mesh that stands at @p _placement, for ClusterFacesAway.
/// @param _culledWinding ClusterCulledWinding of its instance.
vec4 get_facing(ClusterPlacement _placement, float _culledWinding)
{
	// The columns of the inverse, still to be divided by the determinant.
	vec3 column0 = cross(_placement.row1.xyz, _placement.row2.xyz);
	vec3 column1 = cross(_placement.row2.xyz, _placement.row0.xyz);
	vec3 column2 = cross(_placement.row0.xyz, _placement.row1.xyz);
	float determinant = dot(_placement.row0.xyz, column0);
	// A matrix that flattens the mesh has no inverse: its triangles have no side.
	if(determinant == 0.0)
	{
		return vec4_splat(0.0);
	}
	// A mirrored draw culls the other winding to show the same side of the mesh.
	float side = determinant < 0.0 ? -_culledWinding : _culledWinding;
	float has_eye = u_cluster_view[6].w;
	vec3 from_origin = u_cluster_view[6].xyz - vec3(_placement.row0.w, _placement.row1.w, _placement.row2.w) * has_eye;
	vec3 viewpoint = (column0 * from_origin.x + column1 * from_origin.y + column2 * from_origin.z) / determinant;
	return vec4(viewpoint, has_eye) * side;
}

/// The error allowances with which the view draws cluster @p _cluster of instance @p _instance: those from x on to before y, so
/// none unless x is less.
uvec2 get_drawn_steps(uint _cluster, uint _instance)
{
	ClusterPlacement placement = get_placement(_instance);
	uint record = _cluster * uint(CLUSTER_RECORD_ROWS);
	uvec4 about = s_cluster_records[record + 1u];

#if CLUSTER_COUNT
	float coarsening = 1.0;
#else
	// Not known, so 0, until those picked with the view's own have found no room.
	float coarsening = max(uintBitsToFloat(s_cluster_counters[CLUSTER_COUNTER_COARSENING]), 1.0);
#endif
	// One expression decides both: a cluster and those that replace it have to agree to the last bit. It is drawn once the error of
	// the group it came from does not show, x, for as long as that of the group it was simplified in does, y.
	uvec2 steps = uvec2(0u, 0u);
	for(uint i = 0u; i < 2u; ++i)
	{
		uint group_row = (i == 0u ? about.x : about.y) * uint(CLUSTER_GROUP_ROWS);
		vec4 bounds = place_sphere(placement, uintBitsToFloat(s_cluster_groups[group_row]));
		float error = uintBitsToFloat(s_cluster_groups[group_row + 1u].x);
		float group_distance = length(bounds.xyz - u_cluster_view[6].xyz) - bounds.w;
		steps = uvec2(steps.y, count_showing_steps(get_times_allowed(group_distance, error * placement.scale / coarsening)));
	}
	if(steps.x < steps.y)
	{
		uvec4 bounds = s_cluster_records[record];
		float culled_winding = ClusterCulledWinding(s_cluster_instances[_instance * uint(CLUSTER_INSTANCE_ROWS) + 3u].z);
		if(!is_seen(place_box(placement, bounds)) || ClusterFacesAway(get_facing(placement, culled_winding), bounds, about.z))
		{
			steps = uvec2(0u, 0u);
		}
	}
	return steps;
}

NUM_THREADS(CLUSTER_CHUNK_SIZE, 1, 1)
void main()
{
	uint local_index = gl_LocalInvocationID.x;
	uint group_index = ClusterGroupIndex(gl_WorkGroupID);
#if CLUSTER_REVEALED
	// A group for each chunk that the first pass put clusters of aside.
	if(group_index >= s_cluster_counters[CLUSTER_COUNTER_HIDDEN])
	{
		return;
	}
	uint word = group_index * uint(CLUSTER_HIDDEN_WORDS);
	uint hidden = s_cluster_hidden[word + local_index / 32u];
	if(((hidden >> (local_index % 32u)) & 1u) == 0u)
	{
		return;
	}
	uint instance = s_cluster_hidden[word + uint(CLUSTER_HIDDEN_MASK_WORDS)];
	uint cluster = s_cluster_hidden[word + uint(CLUSTER_HIDDEN_MASK_WORDS) + 1u] + local_index;
	uvec2 steps = get_drawn_steps(cluster, instance);
	if(steps.x >= steps.y)
	{
		return;
	}
	if(!is_hidden(cluster, instance))
	{
		draw_cluster(cluster, instance);
	}
#else
	bool is_there = group_index < s_cluster_counters[CLUSTER_COUNTER_LISTED];
	uint listed = is_there ? group_index * uint(CLUSTER_LISTED_WORDS) : 0u;
	uint instance = s_cluster_listed[listed];
	uint first_cluster = s_cluster_listed[listed + 1u];
	bool has_cluster = is_there && local_index < s_cluster_listed[listed + 2u];
	uint cluster = first_cluster + local_index;
	uvec2 steps = uvec2(0u, 0u);
	if(has_cluster)
	{
		steps = get_drawn_steps(cluster, instance);
	}
	bool is_drawn = steps.x < steps.y;
#if CLUSTER_OCCLUSION
	// What is hidden is settled once, for the count and for the second pass alike.
	bool is_left_out = false;
	if(is_drawn)
	{
		is_left_out = is_hidden(cluster, instance);
		is_drawn = !is_left_out;
	}
#endif
#if CLUSTER_COUNT
	if(local_index < uint(CLUSTER_COARSENING_STEPS * 2))
	{
		g_steps[local_index] = 0u;
	}
	barrier();
	// Those that are hidden are not counted: the second pass has room of its own for what it brings back.
	if(is_drawn)
	{
		// It adds to the first of its steps and takes away after the last, so the sum up to a step is what that one draws.
		uint triangles = ClusterTriangleCount(s_cluster_records[cluster * uint(CLUSTER_RECORD_ROWS) + 1u].w);
		atomicAdd(g_steps[steps.x * 2u], 1u);
		atomicAdd(g_steps[steps.x * 2u + 1u], triangles);
		if(steps.y < uint(CLUSTER_COARSENING_STEPS))
		{
			atomicAdd(g_steps[steps.y * 2u], 0u - 1u);
			atomicAdd(g_steps[steps.y * 2u + 1u], 0u - triangles);
		}
	}
	barrier();
	// The clusters of a chunk are of one level, so most of the words stay 0.
	if(local_index < uint(CLUSTER_COARSENING_STEPS * 2))
	{
		uint added = g_steps[local_index];
		if(added != 0u)
		{
			atomicAdd(s_cluster_counters[uint(CLUSTER_COUNTER_STEPS) + local_index], added);
		}
	}
#else
#if CLUSTER_OCCLUSION
	if(local_index < uint(CLUSTER_HIDDEN_MASK_WORDS))
	{
		g_hidden[local_index] = 0u;
	}
	barrier();
	if(is_left_out)
	{
		atomicOr(g_hidden[local_index / 32u], 1u << (local_index % 32u));
	}
	barrier();
	if(local_index == 0u && u_cluster_pass[0].y > 0.0 && (g_hidden[0] | g_hidden[1]) != 0u)
	{
		put_aside(uvec2(g_hidden[0], g_hidden[1]), instance, first_cluster);
	}
#endif
	if(is_drawn)
	{
		draw_cluster(cluster, instance);
	}
#endif
#endif
}
