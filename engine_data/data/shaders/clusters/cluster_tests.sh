#ifndef CLUSTER_TESTS_SH_HEADER_GUARD
#define CLUSTER_TESTS_SH_HEADER_GUARD

/*
 * What the tests of whole chunks (cluster_chunks.sh) and those of their clusters (cluster_cull.sh) share: how an instance places its
 * mesh in the view, and what the view sees.
 */

#include "clusters.sh"

/// cluster_instance, CLUSTER_INSTANCE_ROWS rows each.
BUFFER_RO(s_cluster_instances, uvec4, 1);

/// 0 - 5 = the planes, 6 = cluster_view::viewpoint, 7 = the error scale, the near distance, and where only a part of the target is
/// drawn 1 and raster_placement::margin in tiles of its grid.
uniform vec4 u_cluster_view[8];
/// That part, cluster_raster::part: 0 and 1 = the column and the row of its grid that an offset from the view origin lies in, 2 - 5 =
/// the tiles of each row, a bit a column.
uniform vec4 u_cluster_part[6];
/// raster_tiles::side.
#define CLUSTER_PART_SIDE 16.0

BUFFER_RW(s_cluster_counters, uint, 3);

#if CLUSTER_OCCLUSION
#include "../occlusion.sh"

#if !CLUSTER_COUNT
/// CLUSTER_HIDDEN_WORDS words for each chunk with clusters put aside.
BUFFER_RW(s_cluster_hidden, uint, 6);

/// Leaves the clusters of @p _mask, of the chunk from @p _firstCluster on, to the second pass.
void put_aside(uvec2 _mask, uint _instance, uint _firstCluster)
{
	uint place;
	atomicFetchAndAdd(s_cluster_counters[CLUSTER_COUNTER_HIDDEN], 1u, place);
	uint word = place * uint(CLUSTER_HIDDEN_WORDS);
	s_cluster_hidden[word] = _mask.x;
	s_cluster_hidden[word + 1u] = _mask.y;
	s_cluster_hidden[word + uint(CLUSTER_HIDDEN_MASK_WORDS)] = _instance;
	s_cluster_hidden[word + uint(CLUSTER_HIDDEN_MASK_WORDS) + 1u] = _firstCluster;
}
#endif
#endif

/// The rows of the matrix, and the largest scale.
struct ClusterPlacement
{
	vec4 row0;
	vec4 row1;
	vec4 row2;
	float scale;
};

ClusterPlacement get_placement(uint _instance)
{
	uint row = _instance * uint(CLUSTER_INSTANCE_ROWS);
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

/// cluster_placed_box.
struct ClusterPlacedBox
{
	vec3 center;
	vec3 half_x;
	vec3 half_y;
	vec3 half_z;
};

/// cluster_placement::place of the cluster_box @p _box.
ClusterPlacedBox place_box(ClusterPlacement _placement, uvec4 _box)
{
	vec3 half_sizes = ClusterHalfSizes(_box);
	ClusterPlacedBox box;
	box.center = ClusterToView(_placement.row0, _placement.row1, _placement.row2, uintBitsToFloat(_box).xyz);
	box.half_x = vec3(_placement.row0.x, _placement.row1.x, _placement.row2.x) * half_sizes.x;
	box.half_y = vec3(_placement.row0.y, _placement.row1.y, _placement.row2.y) * half_sizes.y;
	box.half_z = vec3(_placement.row0.z, _placement.row1.z, _placement.row2.z) * half_sizes.z;
	return box;
}

/// How many times the view's allowance an error of the mesh is at @p _distance from the eye: it shows where that is more than 1.
float get_times_allowed(float _distance, float _error)
{
	return ClusterTimesAllowed(u_cluster_view[7].x, u_cluster_view[7].y, _distance, _error);
}

/// How far the box reaches from its center along @p _axis.
float get_reach(ClusterPlacedBox _box, vec3 _axis)
{
	return abs(dot(_axis, _box.half_x)) + abs(dot(_axis, _box.half_y)) + abs(dot(_axis, _box.half_z));
}

/// raster_part::touches.
bool is_in_part(ClusterPlacedBox _box)
{
	vec2 center = vec2(dot(u_cluster_part[0].xyz, _box.center), dot(u_cluster_part[1].xyz, _box.center));
	center += vec2(u_cluster_part[0].w, u_cluster_part[1].w);
	vec2 reach = vec2(get_reach(_box, u_cluster_part[0].xyz), get_reach(_box, u_cluster_part[1].xyz));
	reach += vec2_splat(u_cluster_view[7].w);
	vec2 first = clamp(floor(center - reach), vec2_splat(0.0), vec2_splat(CLUSTER_PART_SIDE - 1.0));
	vec2 last = clamp(floor(center + reach), vec2_splat(0.0), vec2_splat(CLUSTER_PART_SIDE - 1.0));
	uint columns = (2u << uint(last.x)) - (1u << uint(first.x));
	uint touched = 0u;
	for(int i = 0; i < 4; ++i)
	{
		vec4 rows = vec4(0.0, 1.0, 2.0, 3.0) + vec4_splat(float(i) * 4.0);
		uvec4 tiles = uvec4(u_cluster_part[i + 2] * step(vec4_splat(first.y), rows) * step(rows, vec4_splat(last.y)));
		touched |= tiles.x | tiles.y | tiles.z | tiles.w;
	}
	return (touched & columns) != 0u;
}

/// cluster_view::sees.
bool is_seen(ClusterPlacedBox _box)
{
	bool seen = true;
	for(int i = 0; i < 6; ++i)
	{
		vec3 normal = u_cluster_view[i].xyz;
		seen = seen && dot(normal, _box.center) + u_cluster_view[i].w <= get_reach(_box, normal);
	}
	if(seen && u_cluster_view[7].z > 0.0)
	{
		seen = is_in_part(_box);
	}
	return seen;
}

#endif // CLUSTER_TESTS_SH_HEADER_GUARD
