#ifndef CLUSTERS_SH_HEADER_GUARD
#define CLUSTERS_SH_HEADER_GUARD

/*
 * What the cluster shaders share. MIRROR of engine/engine/rendering/clusters: the constants of cluster_mesh.h and
 * cluster_scene.h (the suite "cluster meshes" compares them), the rows of cluster_record and cluster_instance, and what
 * cluster_view counts as an error that shows.
 */

#define CLUSTER_MAX_TRIANGLES 128
#define CLUSTER_CHUNK_SIZE 64
#define CLUSTER_RECORD_ROWS 4
#define CLUSTER_INSTANCE_ROWS 4
#define CLUSTER_MAX_DRAWN 262144

/// The words of the counters: the clusters drawn, and their triangles.
#define CLUSTER_COUNTER_CLUSTERS 0
#define CLUSTER_COUNTER_TRIANGLES 1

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

/// cluster_view::shows_error: @p _eye holds the eye and, in w, the error scale.
bool ClusterShowsError(vec4 _eye, float _nearDistance, vec3 _center, float _radius, float _error)
{
	float reach = _nearDistance > 0.0 ? max(length(_center - _eye.xyz) - _radius, _nearDistance) : 1.0;
	return _error * _eye.w > reach;
}

/// Where @p _position lies in the view, by the rows of an instance's matrix.
vec3 ClusterToView(vec4 _row0, vec4 _row1, vec4 _row2, vec3 _position)
{
	vec4 position = vec4(_position, 1.0);
	return vec3(dot(_row0, position), dot(_row1, position), dot(_row2, position));
}

#endif // CLUSTERS_SH_HEADER_GUARD
