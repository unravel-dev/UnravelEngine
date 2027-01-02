#ifndef CLUSTER_VERTEX_SH_HEADER_GUARD
#define CLUSTER_VERTEX_SH_HEADER_GUARD

/*
 * The vertex a vertex shader stands at in a draw of clusters (cluster_draw_writer::submit). One draw holds the clusters of many
 * instances, so nothing comes in as an attribute: the index tells the cluster among those drawn, and that the instance and the
 * vertex. The stages lie above the textures of the materials that such draws take (can_draw_clusters).
 */

#define CLUSTER_WORDS_STAGE 14
#include "../bgfx_compute.sh"
#include "../packed_color.sh"
#include "cluster_bits.sh"

/// CLUSTER_DRAWN_WORDS words for each cluster picked.
BUFFER_RO(s_cluster_drawn, uint, 12);
/// cluster_instance, CLUSTER_INSTANCE_ROWS rows each, and the rows that only some of them have (cluster_instance::extra_row).
BUFFER_RO(s_cluster_instances, uvec4, 13);
/// The vertices of the mesh, which begin with a gfx::mesh_vertex.
BUFFER_RAW_RO(s_cluster_vertices, 15);

/// Where the attributes of gfx::mesh_vertex start, in words.
#define CLUSTER_VERTEX_BASIS 3u
#define CLUSTER_VERTEX_TEXCOORD0 6u
#define CLUSTER_VERTEX_COLOR 8u
#define CLUSTER_VERTEX_TEXCOORD1 9u

/// What a vertex is read with.
struct ClusterCorner
{
	/// The place of its cluster among those drawn.
	uint drawn;
	/// The first word of the vertex, and the first row of its instance.
	uint vertex_word;
	uint instance_row;
	/// The instance's scale, draw, flags and extra row.
	uvec4 about;
};

/// What the vertices of the cluster at place @p _drawn are read with, but for which of them it is.
ClusterCorner ClusterFindInstance(uint _drawn)
{
	ClusterCorner corner;
	corner.drawn = _drawn;
	corner.vertex_word = 0u;
	corner.instance_row = s_cluster_drawn[_drawn * uint(CLUSTER_DRAWN_WORDS) + 1u] * uint(CLUSTER_INSTANCE_ROWS);
	corner.about = s_cluster_instances[corner.instance_row + 3u];
	return corner;
}

/// The same for vertex @p _vertex of the cluster, whose vertices in the mesh start at @p _first_vertex and take @p _width bits each, from
/// word @p _vertices_word on.
ClusterCorner ClusterAtVertex(ClusterCorner _corner, uint _first_vertex, uint _vertices_word, uint _width, uint _vertex)
{
	uint vertex = _first_vertex + ClusterReadBits(_vertices_word, _vertex * _width, _width);
	_corner.vertex_word = vertex * ((_corner.about.z >> uint(CLUSTER_VERTEX_WORDS_SHIFT)) & 255u);
	return _corner;
}

ClusterCorner ClusterFindCorner(int _index)
{
	uint index = uint(_index);
	uint drawn = index >> uint(CLUSTER_CORNER_BITS);
	uint first_word = drawn * uint(CLUSTER_DRAWN_WORDS) + uint(CLUSTER_DRAWN_VERTICES);
	uint about_vertices = s_cluster_drawn[first_word + 1u];
	return ClusterAtVertex(ClusterFindInstance(drawn),
	                       ClusterLowBits(about_vertices, uint(CLUSTER_FIRST_VERTEX_BITS)),
	                       s_cluster_drawn[first_word],
	                       about_vertices >> uint(CLUSTER_FIRST_VERTEX_BITS),
	                       ClusterLowBits(index, uint(CLUSTER_CORNER_BITS)));
}

vec3 ClusterReadPosition(ClusterCorner _corner)
{
	return vec3(rawLoadFloat(s_cluster_vertices, _corner.vertex_word),
	            rawLoadFloat(s_cluster_vertices, _corner.vertex_word + 1u),
	            rawLoadFloat(s_cluster_vertices, _corner.vertex_word + 2u));
}

/// Vector @p _index of its basis, as the vertex attribute of it reads: 0 the normal, 1 the tangent, 2 the bitangent.
vec4 ClusterReadBasis(ClusterCorner _corner, uint _index)
{
	return unpackColorRGBA8(rawLoadUint(s_cluster_vertices, _corner.vertex_word + CLUSTER_VERTEX_BASIS + _index));
}

/// Its texture coordinates @p _index, 0 or 1.
vec2 ClusterReadTexcoord(ClusterCorner _corner, uint _index)
{
	uint word = _corner.vertex_word + (_index == 0u ? CLUSTER_VERTEX_TEXCOORD0 : CLUSTER_VERTEX_TEXCOORD1);
	return vec2(rawLoadFloat(s_cluster_vertices, word), rawLoadFloat(s_cluster_vertices, word + 1u));
}

vec4 ClusterReadColor(ClusterCorner _corner)
{
	return unpackColorRGBA8(rawLoadUint(s_cluster_vertices, _corner.vertex_word + CLUSTER_VERTEX_COLOR));
}

/// From the mesh to the world.
mat4 ClusterModelMatrix(ClusterCorner _corner)
{
	vec4 row0 = uintBitsToFloat(s_cluster_instances[_corner.instance_row]);
	vec4 row1 = uintBitsToFloat(s_cluster_instances[_corner.instance_row + 1u]);
	vec4 row2 = uintBitsToFloat(s_cluster_instances[_corner.instance_row + 2u]);
	return mtxFromRows(vec4(row0.xyz, row0.w + u_view_origin.x),
	                   vec4(row1.xyz, row1.w + u_view_origin.y),
	                   vec4(row2.xyz, row2.w + u_view_origin.z),
	                   vec4(0.0, 0.0, 0.0, 1.0));
}

/// The offset from the view origin to which the three rows from @p _row on take @p _position.
vec3 ClusterPlaceByRows(uint _row, vec3 _position)
{
	return ClusterToView(uintBitsToFloat(s_cluster_instances[_row]),
	                     uintBitsToFloat(s_cluster_instances[_row + 1u]),
	                     uintBitsToFloat(s_cluster_instances[_row + 2u]),
	                     _position);
}

/// The offset of the vertex at @p _position in the mesh from the view origin. The passes that test for equal depth all place it so.
vec3 ClusterPlace(ClusterCorner _corner, vec3 _position)
{
	return ClusterPlaceByRows(_corner.instance_row, _position);
}

/// Where that vertex of an instance that moves was in the last frame, from the same origin.
vec3 ClusterPreviousPlace(ClusterCorner _corner, vec3 _position)
{
	return ClusterPlaceByRows(_corner.about.w - 3u, _position);
}

/// Value @p _index of its material, for a draw whose instances bring their own.
vec4 ClusterMaterialValue(ClusterCorner _corner, uint _index)
{
	return uintBitsToFloat(s_cluster_instances[_corner.about.w + _index]);
}

#endif // CLUSTER_VERTEX_SH_HEADER_GUARD
