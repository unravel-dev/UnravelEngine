/*
 * Lists the chunks that the view may draw a cluster of: a group tests the chunks of one range (cluster_draw_list), a thread each.
 * A chunk that is hidden is put aside whole for the second pass, its clusters untested.
 *
 * Read by cs_cluster_chunks.eshader and, with CLUSTER_OCCLUSION, cs_cluster_occlusion.eshader.
 */

#include "../bgfx_compute.sh"
#include "../common.sh"
#include "cluster_tests.sh"

/// cluster_chunk, CLUSTER_CHUNK_ROWS rows each.
BUFFER_RO(s_cluster_chunks, uvec4, 0);
/// cluster_range_draw: the draw, the first chunk, the chunks.
BUFFER_RO(s_cluster_ranges, uvec4, 2);
/// CLUSTER_LISTED_WORDS words for each chunk listed.
BUFFER_WO(s_cluster_listed, uint, 4);

/// get_least_coarsening of cluster_mesh.h.
float get_least_coarsening(ClusterPlacement _placement, vec4 _bounds, vec4 _groups, float _leastOwnError, float _mostCoarserError)
{
	vec4 groups = place_sphere(_placement, _groups);
	float distance_to_groups = length(groups.xyz - u_cluster_view[6].xyz);
	float most_error = _mostCoarserError * _placement.scale * CLUSTER_EXTENT_ERROR_SLACK;
	float least_error = _leastOwnError * _placement.scale / CLUSTER_EXTENT_ERROR_SLACK;
	// No group of the chunk is nearer than the near side of what holds them, or farther than its far side.
	if(get_times_allowed(distance_to_groups - groups.w, most_error) <= 1.0 || !is_seen(_bounds.xyz, _bounds.w))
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
	uvec4 range = s_cluster_ranges[group_index];
	if(gl_LocalInvocationID.x >= range.z)
	{
		return;
	}
	uint draw = range.x;
	uint row = (range.y + gl_LocalInvocationID.x) * uint(CLUSTER_CHUNK_ROWS);
	uvec4 about = s_cluster_chunks[row + 2u];
	ClusterPlacement placement = get_placement(draw);
	vec4 bounds = place_sphere(placement, uintBitsToFloat(s_cluster_chunks[row]));
	float least_coarsening = get_least_coarsening(placement,
	                                              bounds,
	                                              uintBitsToFloat(s_cluster_chunks[row + 1u]),
	                                              uintBitsToFloat(about.x),
	                                              uintBitsToFloat(about.y));
	// To pick again, the chunks are listed for all error allowances.
	float coarsening = s_cluster_counters[CLUSTER_COUNTER_PICKED_AGAIN] > 0u ? u_cluster_pass[1].w : 1.0;
	if(least_coarsening > coarsening)
	{
		return;
	}
#if CLUSTER_OCCLUSION
	if(is_occluded(bounds.xyz, bounds.w))
	{
		if(u_cluster_pass[0].y > 0.0)
		{
			uint left = max(about.w, 32u) - 32u;
			put_aside(uvec2(ClusterLowBits(4294967295u, about.w), ClusterLowBits(4294967295u, left)), draw, about.z);
		}
		return;
	}
#endif
	uint place;
	atomicFetchAndAdd(s_cluster_counters[CLUSTER_COUNTER_LISTED], 1u, place);
	uint word = place * uint(CLUSTER_LISTED_WORDS);
	s_cluster_listed[word] = draw;
	s_cluster_listed[word + 1u] = about.z;
	s_cluster_listed[word + 2u] = about.w;
}
