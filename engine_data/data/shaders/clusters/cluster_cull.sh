/*
 * Picks the clusters a view draws: a group tests the clusters of one chunk. A cluster is drawn where the view sees it, the
 * error of its own triangles does not show and that of the group it was simplified in does. Every cluster of a group reads the
 * same spheres and errors, so they switch together and what is drawn has no cracks. One whose triangles would all be culled for
 * facing away is left out. The error allowed is the view's; when what that draws finds no room, all of it is picked again, with
 * the view's times what cs_cluster_coarsen.eshader decided.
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
/// CLUSTER_DRAWN_WORDS words for each cluster picked.
BUFFER_WO(s_cluster_drawn, uint, 4);
#endif
/// cluster_group_record, CLUSTER_GROUP_ROWS rows each.
BUFFER_RO(s_cluster_groups, uvec4, 5);
#if CLUSTER_OCCLUSION && !CLUSTER_COUNT
/// CLUSTER_HIDDEN_WORDS words for each chunk with a cluster put aside.
BUFFER_RW(s_cluster_hidden, uint, 6);
#endif

/// 0 - 5 = the planes, 6 = the eye and the error scale, 7 = the near distance, the chunks to test, and whether their clusters are
/// picked again, as those picked before found no room.
uniform vec4 u_cluster_view[8];

#if CLUSTER_OCCLUSION
#include "../occlusion.sh"
#endif

#if CLUSTER_COUNT
/// What the clusters of the chunk add to the words of CLUSTER_COUNTER_STEPS.
SHARED uint g_steps[CLUSTER_COARSENING_STEPS * 2];
#elif CLUSTER_OCCLUSION && !CLUSTER_REVEALED
/// A bit for each cluster of the chunk that is hidden.
SHARED uint g_hidden[2];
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
	float steps_a_doubling = float(CLUSTER_COARSENING_STEPS - 1) / log2(u_cluster_pass[1].w);
	return uint(clamp(ceil(log2(clamp(times_allowed, 1.0e-30, 1.0e30)) * steps_a_doubling), 0.0, float(CLUSTER_COARSENING_STEPS)));
#else
	if(u_cluster_view[7].z > 0.0)
	{
		eye.w /= uintBitsToFloat(s_cluster_counters[CLUSTER_COUNTER_COARSENING]);
	}
	return ClusterShowsError(eye, u_cluster_view[7].x, _center, _radius, _error) ? 1u : 0u;
#endif
}

#if !CLUSTER_COUNT
/// Draws cluster @p _cluster as a part of draw @p _draw of the pass.
void draw_cluster(uint _cluster, uint _draw)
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
	s_cluster_drawn[word + 1u] = uint(u_cluster_pass[0].x) + _draw;
}
#endif

#if CLUSTER_OCCLUSION
/// Whether cluster @p _cluster is hidden as a part of draw @p _draw.
bool is_hidden(uint _cluster, uint _draw)
{
	vec4 bounds = place_sphere(get_placement(_draw), uintBitsToFloat(s_cluster_records[_cluster * uint(CLUSTER_RECORD_ROWS)]));
	return is_occluded(bounds.xyz, bounds.w);
}
#endif

/// The error allowances with which the view draws cluster @p _cluster as a part of draw @p _draw: those from x on to before y, so
/// none unless x is less.
uvec2 get_drawn_steps(uint _cluster, uint _draw)
{
	ClusterPlacement placement = get_placement(_draw);
	uint record = _cluster * uint(CLUSTER_RECORD_ROWS);
	uvec4 about = s_cluster_records[record + 1u];

	// One expression decides both: a cluster and those that replace it have to agree to the last bit. It is drawn once the error of
	// the group it came from does not show, x, for as long as that of the group it was simplified in does, y.
	uvec2 steps = uvec2(0u, 0u);
	for(uint i = 0u; i < 2u; ++i)
	{
		uint group_row = (i == 0u ? about.x : about.y) * uint(CLUSTER_GROUP_ROWS);
		vec4 bounds = place_sphere(placement, uintBitsToFloat(s_cluster_groups[group_row]));
		float error = uintBitsToFloat(s_cluster_groups[group_row + 1u].x);
		steps = uvec2(steps.y, count_showing_steps(bounds.xyz, bounds.w, error * placement.scale));
	}
	vec4 bounds = uintBitsToFloat(s_cluster_records[record]);
	vec4 placed_bounds = place_sphere(placement, bounds);
	vec4 viewpoint = uintBitsToFloat(s_cluster_instances[_draw * uint(CLUSTER_INSTANCE_ROWS) + 4u]);
	if(steps.x < steps.y && (!is_seen(placed_bounds.xyz, placed_bounds.w) || ClusterFacesAway(viewpoint, bounds, about.z)))
	{
		steps = uvec2(0u, 0u);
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
	bool is_there = group_index < s_cluster_counters[CLUSTER_COUNTER_HIDDEN];
	uint word = is_there ? group_index * uint(CLUSTER_HIDDEN_WORDS) : 0u;
	uvec4 chunk = s_cluster_chunks[is_there ? s_cluster_hidden[word + 2u] : 0u];
	uint hidden = s_cluster_hidden[word + local_index / 32u];
	if(!is_there || ((hidden >> (local_index % 32u)) & 1u) == 0u)
	{
		return;
	}
	if(!is_hidden(chunk.y + local_index, chunk.x))
	{
		draw_cluster(chunk.y + local_index, chunk.x);
	}
#else
	uvec4 chunk = s_cluster_chunks[min(group_index, uint(u_cluster_view[7].y) - 1u)];
	bool has_cluster = group_index < uint(u_cluster_view[7].y) && local_index < chunk.z;
	uint cluster = chunk.y + local_index;
	uvec2 steps = uvec2(0u, 0u);
	if(has_cluster)
	{
		steps = get_drawn_steps(cluster, chunk.x);
	}
#if CLUSTER_COUNT
	if(local_index < uint(CLUSTER_COARSENING_STEPS * 2))
	{
		g_steps[local_index] = 0u;
	}
	barrier();
	bool is_counted = steps.x < steps.y;
#if CLUSTER_OCCLUSION
	if(is_counted)
	{
		// The second pass has room of its own for those it brings back.
		is_counted = !is_hidden(cluster, chunk.x);
	}
#endif
	if(is_counted)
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
	bool is_drawn = steps.x < steps.y;
#if CLUSTER_OCCLUSION
	if(local_index < 2u)
	{
		g_hidden[local_index] = 0u;
	}
	barrier();
	if(is_drawn)
	{
		if(is_hidden(cluster, chunk.x))
		{
			is_drawn = false;
			atomicOr(g_hidden[local_index / 32u], 1u << (local_index % 32u));
		}
	}
	barrier();
	if(local_index == 0u && u_cluster_pass[0].y > 0.0 && (g_hidden[0] | g_hidden[1]) != 0u)
	{
		uint place;
		atomicFetchAndAdd(s_cluster_counters[CLUSTER_COUNTER_HIDDEN], 1u, place);
		uint word = place * uint(CLUSTER_HIDDEN_WORDS);
		s_cluster_hidden[word] = g_hidden[0];
		s_cluster_hidden[word + 1u] = g_hidden[1];
		s_cluster_hidden[word + 2u] = group_index;
	}
#endif
	if(is_drawn)
	{
		draw_cluster(cluster, chunk.x);
	}
#endif
#endif
}
