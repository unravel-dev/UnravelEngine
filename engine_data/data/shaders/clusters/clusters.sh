#ifndef CLUSTERS_SH_HEADER_GUARD
#define CLUSTERS_SH_HEADER_GUARD

/*
 * What the cluster shaders share. MIRROR of engine/engine/rendering/clusters: the constants of cluster_mesh.h and
 * cluster_draw_list.h (the suite "cluster meshes" compares them), the rows of cluster_record and cluster_instance, and what
 * cluster_view counts as an error that shows. The counters are cluster_pass's.
 */

#define CLUSTER_MAX_TRIANGLES 128
#define CLUSTER_CHUNK_SIZE 64
#define CLUSTER_RECORD_ROWS 5
#define CLUSTER_INSTANCE_ROWS 5

/// The error allowances that cs_cluster_coarsen.eshader picks from (ClusterCoarsening).
#define CLUSTER_COARSENING_STEPS 16

/// The words of the counters, the first four in the order of GPU_COUNT_* (gpu_counts/gpu_counts.sh). The clusters drawn, their
/// triangles, and those of them whose draws found no room in the index buffer, so nothing draws them.
#define CLUSTER_COUNTER_CLUSTERS 0
#define CLUSTER_COUNTER_TRIANGLES 1
#define CLUSTER_COUNTER_LOST 2
/// How many times larger than the view's the error allowance is, a float; 0 where it can not be larger.
#define CLUSTER_COUNTER_COARSENING 3
/// The clusters and the triangles that each allowance adds to those of the one before, two words each.
#define CLUSTER_COUNTER_STEPS 4
/// The clusters the first of two passes put aside, and those it drew, from which on lie the second's.
#define CLUSTER_COUNTER_HIDDEN 36
#define CLUSTER_COUNTER_FIRST_REVEALED 37
/// A word a draw, those of the second pass after the first's: its triangles, until cs_cluster_draw_args.eshader puts there where
/// they start in the index buffer, counted in triangles, or CLUSTER_NO_ROOM.
#define CLUSTER_COUNTER_DRAWS 38
#define CLUSTER_NO_ROOM 4294967295u

/// The indirect dispatches: of the indices of a pass, and of the cull of the second.
#define CLUSTER_DISPATCH_INDICES 0
#define CLUSTER_DISPATCH_REVEALED 1
#define CLUSTER_DISPATCH_REVEALED_INDICES 2

/// The most groups a dispatch has in a row; dispatch_folded_groups puts what is more in further rows.
#define CLUSTER_ROW_GROUPS 65535

/// Which of the groups of such a dispatch @p _group is.
uint ClusterGroupIndex(uvec3 _group)
{
	return _group.y * uint(CLUSTER_ROW_GROUPS) + _group.x;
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

/// How many times larger than the view's the error allowance of step @p _step is: 1 for the first, @p _most for the last.
float ClusterCoarsening(float _most, uint _step)
{
	return _step == 0u ? 1.0 : exp2(log2(_most) * float(_step) / float(CLUSTER_COARSENING_STEPS - 1));
}

/// How far a view is taken to be from the errors within the sphere at @p _center: @p _eye holds the eye and, in w, the error
/// scale.
float ClusterReach(vec4 _eye, float _nearDistance, vec3 _center, float _radius)
{
	return _nearDistance > 0.0 ? max(length(_center - _eye.xyz) - _radius, _nearDistance) : 1.0;
}

/// cluster_view::shows_error.
bool ClusterShowsError(vec4 _eye, float _nearDistance, vec3 _center, float _radius, float _error)
{
	return _error * _eye.w > ClusterReach(_eye, _nearDistance, _center, _radius);
}

/// Where @p _position lies in the view, by the rows of an instance's matrix.
vec3 ClusterToView(vec4 _row0, vec4 _row1, vec4 _row2, vec3 _position)
{
	vec4 position = vec4(_position, 1.0);
	return vec3(dot(_row0, position), dot(_row1, position), dot(_row2, position));
}

/// cluster_facing::is_away.
bool ClusterFacesAway(vec4 _viewpoint, vec4 _bounds, vec4 _cone)
{
	vec3 look = _bounds.xyz * _viewpoint.w - _viewpoint.xyz;
	return dot(look, _cone.xyz) > _cone.w * length(look) + _bounds.w * abs(_viewpoint.w);
}

#endif // CLUSTERS_SH_HEADER_GUARD
