#ifndef CLUSTERS_SH_HEADER_GUARD
#define CLUSTERS_SH_HEADER_GUARD

/*
 * What the cluster shaders share. MIRROR of engine/engine/rendering/clusters: the constants of cluster_mesh.h,
 * cluster_draw_list.h and cluster_draw_buffers.h (the suite "cluster meshes" compares them), the rows of cluster_record,
 * cluster_group_record, cluster_chunk and cluster_instance, and what cluster_view counts as an error that shows.
 */

#define CLUSTER_MAX_TRIANGLES 128
#define CLUSTER_MAX_VERTICES 192
#define CLUSTER_CHUNK_SIZE 64
#define CLUSTER_RANGE_SIZE 64
#define CLUSTER_RECORD_ROWS 3
#define CLUSTER_GROUP_ROWS 2
#define CLUSTER_CHUNK_ROWS 3
#define CLUSTER_INSTANCE_ROWS 4

/// The words of a cluster picked, in the buffer of those drawn: the cluster, its instance, how many triangles of the draw lie
/// before its own, a bit for each of its triangles that is drawn, in CLUSTER_MASK_WORDS words, and what the vertex shader finds its
/// vertices with: the word they start at, and the first vertex below the bits that each of them takes.
#define CLUSTER_DRAWN_WORDS 9
#define CLUSTER_DRAWN_MASK 3
#define CLUSTER_MASK_WORDS 4
#define CLUSTER_DRAWN_VERTICES 7
#define CLUSTER_FIRST_VERTEX_BITS 26

/// An index of a draw is the place of a cluster among those drawn, above the bits of a place among its vertices.
#define CLUSTER_CORNER_BITS 8

/// A pixel that the compute shaders drew for a camera names its triangle by the place of its cluster among those drawn, above the
/// bits of a place among its triangles (cluster_fill.sh).
#define CLUSTER_TRIANGLE_BITS 7

/// Those pixels get their surfaces in tiles of so many a side, for at most so many draws (cs_cluster_tiles.eshader). An index of such
/// a draw is the tile, above the bits of its corner; CLUSTER_WHOLE_TILE stands for the whole target.
#define CLUSTER_TILE_SIDE 8
#define CLUSTER_TILE_DRAWS 4096
#define CLUSTER_TILE_CORNER_BITS 2
#define CLUSTER_WHOLE_TILE 536870911
/// A tile listed for a draw is a word: the draw above the bits of the tile. So many threads of a group go through a list.
#define CLUSTER_TILE_LIST_BITS 20
#define CLUSTER_TILE_THREADS 64

/// cluster_instance::flags: the winding that is culled, whether the compute shaders may draw its small triangles, the words of a vertex
/// of its mesh, and the low bits of its model's slot.
#define CLUSTER_FLAG_CULLS_COUNTER_CLOCKWISE 1
#define CLUSTER_FLAG_CULLS_CLOCKWISE 2
#define CLUSTER_FLAG_MAY_FILL 4
#define CLUSTER_VERTEX_WORDS_SHIFT 8
#define CLUSTER_MODEL_SLOT_SHIFT 16

/// The words of a chunk that a view may draw something of: the instance, the first cluster and the clusters.
#define CLUSTER_LISTED_WORDS 3

/// The words of a chunk with clusters that the first of two passes put aside: a bit for each of those, in
/// CLUSTER_HIDDEN_MASK_WORDS words, the instance, and the first cluster. The view may draw them or not: the second pass decides.
#define CLUSTER_HIDDEN_WORDS 4
#define CLUSTER_HIDDEN_MASK_WORDS 2

/// How much smaller or larger an error is taken for when several clusters are tested at once, so rounding never leaves out one.
#define CLUSTER_EXTENT_ERROR_SLACK 1.001
/// More than any error allowance.
#define CLUSTER_ENDLESS_ERROR 1.0e30

/// What a program works for. [0]: x = the first draw of the pass, 0 for the first pass alone, y = whether a second one follows,
/// z = the draws of a pass, w = the groups that test the ranges of chunks listed. [1]: x = the triangles the index buffer holds, y = the clusters the
/// buffer of those drawn does, z = the share of both that the first pass may take, w = how many times larger than the view's the
/// error allowance may get. [2]: x = the ranges listed that are of one chunk, which come first and share groups, y = the first of the
/// counters of the tiles (CLUSTER_TILES_*), z = how many tiles of all draws have room, w = the groups that empty the pixels drawn.
uniform vec4 u_cluster_pass[3];

/// How far off the positions of a cluster may be, in its steps, how much of what adds up to a place in clip space the shaders may
/// round away, and how much of a place in pixels.
#define CLUSTER_HALF_STEP 0.505
#define CLUSTER_PLACE_ROUNDING 0.0000005
#define CLUSTER_PIXEL_ROUNDING 0.000001

/// The error allowances that cs_cluster_coarsen.eshader picks from (ClusterCoarsening).
#define CLUSTER_COARSENING_STEPS 32

/// The words of the counters, the first four in the order of GPU_COUNT_* (gpu_counts/gpu_counts.sh). The clusters drawn, their
/// triangles, and those of them that found no room in the index buffer, so nothing draws them.
#define CLUSTER_COUNTER_CLUSTERS 0
#define CLUSTER_COUNTER_TRIANGLES 1
#define CLUSTER_COUNTER_LOST 2
/// How many times larger than the view's the error allowance is, a float; 0 where all found room with the view's.
#define CLUSTER_COUNTER_COARSENING 3
/// The clusters and the triangles that each allowance adds to those of the one before, two words each.
#define CLUSTER_COUNTER_STEPS 4
/// The chunks that the first of two passes put clusters of aside, and the clusters it drew, from which on lie the second's.
#define CLUSTER_COUNTER_HIDDEN 68
#define CLUSTER_COUNTER_FIRST_REVEALED 69
/// The triangles that cs_cluster_triangles.eshader left, and whether the clusters of the first pass are picked again with a larger
/// error allowance.
#define CLUSTER_COUNTER_SHOWN 70
#define CLUSTER_COUNTER_PICKED_AGAIN 71
/// The chunks that a view may draw something of, 0 once those are picked that found room.
#define CLUSTER_COUNTER_LISTED 72
/// The triangles that cs_cluster_triangles.eshader drew itself: no draw has them.
#define CLUSTER_COUNTER_FILLED 73
/// The clusters of the pass whose triangles are drawn, or some of them.
#define CLUSTER_COUNTER_SHOWING 74
/// A word a draw: its triangles, until cs_cluster_draw_args.eshader puts there where they start in the index buffer, counted in
/// triangles: beyond its end for a draw without room. The draws of the first pass, then those of the second.
#define CLUSTER_COUNTER_DRAWS 75

/// Where the compute shaders draw small triangles of a camera, more words follow those of the draws, from u_cluster_pass[2].y on: the
/// tiles listed, those that were given a place among the indices, then a word a draw: its tiles, until the variant "draws" of
/// cs_cluster_tiles.eshader puts there the place of the first.
#define CLUSTER_TILES_LISTED 0
#define CLUSTER_TILES_PLACED 1
#define CLUSTER_TILES_DRAWS 2

/// The indirect dispatches: of a group for each cluster that a pass picked, of the cull of the second pass and for what that
/// picked; to pick the first again of the test of the ranges, of what chooses the error allowance, and for what was picked; of a
/// group for each chunk listed; to empty the pixels that the compute shaders drew before the first is picked again; for the tiles of
/// those pixels; of a group for each cluster of a pass whose triangles are drawn; and of what lists these, CLUSTER_SHOWING_THREADS of
/// those picked a group.
#define CLUSTER_DISPATCH_PICKED 0
#define CLUSTER_DISPATCH_REVEALED 1
#define CLUSTER_DISPATCH_REVEALED_PICKED 2
#define CLUSTER_DISPATCH_RANGES_AGAIN 3
#define CLUSTER_DISPATCH_COARSEN 4
#define CLUSTER_DISPATCH_PICKED_AGAIN 5
#define CLUSTER_DISPATCH_LISTED 6
#define CLUSTER_DISPATCH_CLEAR_FILLED 7
#define CLUSTER_DISPATCH_TILES 8
#define CLUSTER_DISPATCH_SHOWING 9
#define CLUSTER_DISPATCH_LIST_SHOWING 10
#define CLUSTER_SHOWING_THREADS 64

/// The most groups a dispatch has in a row; dispatch_folded_groups puts what is more in further rows.
#define CLUSTER_ROW_GROUPS 65535

/// Writes dispatch @p _dispatch of @p _groups groups, folded as dispatch_folded_groups does.
#define ClusterWriteDispatch(_args, _dispatch, _groups) \
	dispatchIndirect(_args, _dispatch, min(_groups, uint(CLUSTER_ROW_GROUPS)), (_groups + uint(CLUSTER_ROW_GROUPS) - 1u) / uint(CLUSTER_ROW_GROUPS), 1u)

/// Which of the groups of such a dispatch @p _group is.
uint ClusterGroupIndex(uvec3 _group)
{
	return _group.y * uint(CLUSTER_ROW_GROUPS) + _group.x;
}

/// How many tiles cover @p _pixels of them in a row.
uint ClusterTileCount(uint _pixels)
{
	return (_pixels + uint(CLUSTER_TILE_SIDE) - 1u) / uint(CLUSTER_TILE_SIDE);
}

/// What stands for draw @p _draw, below CLUSTER_TILE_DRAWS, in a target of 16-bit depths, which holds it exactly. None is 0.
float ClusterDrawDepth(uint _draw)
{
	return float(_draw + 1u) / 65535.0;
}

/// The word in the buffer of the clusters drawn, after all of them, that holds entry @p _entry of a list: the places of the clusters that
/// the draws have triangles of, those of each pass from ClusterFirstPlace on (CLUSTER_COUNTER_SHOWING).
uint ClusterListWord(uint _entry)
{
	return uint(u_cluster_pass[1].y) * uint(CLUSTER_DRAWN_WORDS) + _entry;
}

/// The draw of the cluster at place @p _place among those drawn, counted from the first of its pass.
#define ClusterDrawOf(_drawn, _instances, _place) \
	_instances[_drawn[(_place) * uint(CLUSTER_DRAWN_WORDS) + 1u] * uint(CLUSTER_INSTANCE_ROWS) + 3u].y

/// The low @p _width bits of @p _bits.
uint ClusterLowBits(uint _bits, uint _width)
{
	// A shift by all the bits of a word is not defined.
	return _width < 32u ? _bits & ((1u << (_width & 31u)) - 1u) : _bits;
}

/// A cluster_record's counts.
uint ClusterTriangleCount(uint _counts)
{
	return _counts & 255u;
}

uint ClusterVertexCount(uint _counts)
{
	return (_counts >> 8u) & 255u;
}

uint ClusterLevel(uint _counts)
{
	return (_counts >> 16u) & 255u;
}

/// Whether a program works for the second pass, whose draws follow the first's.
bool ClusterIsRevealedPass()
{
	return u_cluster_pass[0].x > 0.5;
}

/// The place among those drawn of the first cluster that the pass picked.
#define ClusterFirstPlace(_counters) (ClusterIsRevealedPass() ? _counters[CLUSTER_COUNTER_FIRST_REVEALED] : 0u)

/// The winding on the target that the instance with the flags @p _flags culls: 1 for triangles whose corners go counter-clockwise
/// there, -1 for those whose corners go clockwise, 0 for none.
float ClusterCulledWinding(uint _flags)
{
	return float(_flags & uint(CLUSTER_FLAG_CULLS_COUNTER_CLOCKWISE)) - float((_flags & uint(CLUSTER_FLAG_CULLS_CLOCKWISE)) >> 1u);
}

/// How many times larger than the view's the error allowance of step @p _step is: 1 for the first, the largest for the last.
float ClusterCoarsening(uint _step)
{
	return exp2(log2(u_cluster_pass[1].w) * float(_step) / float(CLUSTER_COARSENING_STEPS - 1));
}

/// cluster_view::get_times_allowed.
float ClusterTimesAllowed(float _errorScale, float _nearDistance, float _distance, float _error)
{
	return _error * _errorScale / (_nearDistance > 0.0 ? max(_distance, _nearDistance) : 1.0);
}

/// Where @p _position lies in the view, by the rows of an instance's matrix.
vec3 ClusterToView(vec4 _row0, vec4 _row1, vec4 _row2, vec3 _position)
{
	vec4 position = vec4(_position, 1.0);
	return vec3(dot(_row0, position), dot(_row1, position), dot(_row2, position));
}

/// cluster_box::get_half_sizes of the box @p _box.
vec3 ClusterHalfSizes(uvec4 _box)
{
	vec3 steps = vec3(float(_box.w & 255u), float((_box.w >> 8u) & 255u), float((_box.w >> 16u) & 255u));
	return steps * uintBitsToFloat((_box.w >> 24u) << 23u);
}

/// cluster_facing::is_away, with @p _bounds a cluster_box and @p _cone a cluster_cone.
bool ClusterFacesAway(vec4 _viewpoint, uvec4 _bounds, uint _cone)
{
	ivec4 parts = ivec4(int(_cone << 24u), int(_cone << 16u), int(_cone << 8u), int(_cone)) >> 24;
	vec4 cone = vec4(parts) / 127.0;
	vec3 look = uintBitsToFloat(_bounds).xyz * _viewpoint.w - _viewpoint.xyz;
	vec3 half_sizes = ClusterHalfSizes(_bounds);
	float radius = length(half_sizes);
	float reach = min(radius, dot(half_sizes, abs(cone.xyz)) + cone.w * radius);
	return dot(look, cone.xyz) > cone.w * length(look) + reach * abs(_viewpoint.w);
}

#endif // CLUSTERS_SH_HEADER_GUARD
