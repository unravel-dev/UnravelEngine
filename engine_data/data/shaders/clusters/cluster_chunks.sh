/*
 * Lists the chunks that the view may draw a cluster of, a thread each: a group tests the chunks of one range (cluster_draw_list), or
 * those of many ranges that have one.
 * A chunk that is hidden is put aside whole for the second pass, its clusters untested.
 *
 * Read by cs_cluster_chunks.eshader and, with CLUSTER_OCCLUSION, cs_cluster_occlusion.eshader.
 */

#include "../bgfx_compute.sh"
#include "../common.sh"
#include "cluster_tests.sh"

/// cluster_chunk, CLUSTER_CHUNK_ROWS rows each.
BUFFER_RO(s_cluster_chunks, uvec4, 0);
/// cluster_range_draw: the instance, the first chunk, the chunks.
BUFFER_RO(s_cluster_ranges, uvec4, 2);
/// CLUSTER_LISTED_WORDS words for each chunk listed.
BUFFER_WO(s_cluster_listed, uint, 4);

/// get_least_coarsening of cluster_mesh.h.
float get_least_coarsening(ClusterPlacement _placement, vec4 _groups, float _leastOwnError, float _mostCoarserError)
{
	vec4 groups = place_sphere(_placement, _groups);
	float distance_to_groups = length(groups.xyz - u_cluster_view[6].xyz);
	float most_error = _mostCoarserError * _placement.scale * CLUSTER_EXTENT_ERROR_SLACK;
	float least_error = _leastOwnError * _placement.scale / CLUSTER_EXTENT_ERROR_SLACK;
	// No group of the chunk is nearer than the near side of what holds them, or farther than its far side.
	if(get_times_allowed(distance_to_groups - groups.w, most_error) <= 1.0)
	{
		return CLUSTER_ENDLESS_ERROR;
	}
	return get_times_allowed(distance_to_groups + groups.w, least_error);
}

NUM_THREADS(CLUSTER_RANGE_SIZE, 1, 1)
void main()
{
	uint group_index = ClusterGroupIndex(gl_WorkGroupID);
	if(group_index >= uint(u_cluster_pass[0].w))
	{
		return;
	}
	uint lone_ranges = uint(u_cluster_pass[2].x);
	uint lone_groups = (lone_ranges + uint(CLUSTER_RANGE_SIZE) - 1u) / uint(CLUSTER_RANGE_SIZE);
	bool is_lone = group_index < lone_groups;
	uint place_of_range = is_lone ? group_index * uint(CLUSTER_RANGE_SIZE) + gl_LocalInvocationID.x : group_index - lone_groups + lone_ranges;
	uint chunk = is_lone ? 0u : gl_LocalInvocationID.x;
	if(is_lone && place_of_range >= lone_ranges)
	{
		return;
	}
	uvec4 range = s_cluster_ranges[place_of_range];
	if(chunk >= range.z)
	{
		return;
	}
	uint instance = range.x;
	uint row = (range.y + chunk) * uint(CLUSTER_CHUNK_ROWS);
	uvec4 about = s_cluster_chunks[row + 2u];
	ClusterPlacement placement = get_placement(instance);
	float least_coarsening = get_least_coarsening(placement,
	                                              uintBitsToFloat(s_cluster_chunks[row + 1u]),
	                                              uintBitsToFloat(about.x),
	                                              uintBitsToFloat(about.y));
	// To pick again, the chunks are listed for all error allowances.
	float coarsening = s_cluster_counters[CLUSTER_COUNTER_PICKED_AGAIN] > 0u ? u_cluster_pass[1].w : 1.0;
	if(least_coarsening > coarsening)
	{
		return;
	}
	ClusterPlacedBox bounds = place_box(placement, s_cluster_chunks[row]);
	if(!is_seen(bounds))
	{
		return;
	}
#if CLUSTER_OCCLUSION
	if(is_box_occluded(bounds.center, bounds.half_x, bounds.half_y, bounds.half_z))
	{
		if(u_cluster_pass[0].y > 0.0)
		{
			uint left = max(about.w, 32u) - 32u;
			put_aside(uvec2(ClusterLowBits(4294967295u, about.w), ClusterLowBits(4294967295u, left)), instance, about.z);
		}
		return;
	}
#endif
	uint place;
	atomicFetchAndAdd(s_cluster_counters[CLUSTER_COUNTER_LISTED], 1u, place);
	uint word = place * uint(CLUSTER_LISTED_WORDS);
	s_cluster_listed[word] = instance;
	s_cluster_listed[word + 1u] = about.z;
	s_cluster_listed[word + 2u] = about.w;
}
