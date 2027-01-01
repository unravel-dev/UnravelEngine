#ifndef CLUSTER_VERTEX_SH_HEADER_GUARD
#define CLUSTER_VERTEX_SH_HEADER_GUARD

/*
 * The vertex a vertex shader stands at in a draw that reads its triangles from the data of the clusters, without an index
 * buffer: the "data" variant of cs_cluster_indices.eshader lists the triangles of a pass, three vertices each. The stages are
 * those of cluster_draw_writer::submit, above the textures of the materials that such draws take (can_read_cluster_data).
 */

#define CLUSTER_RECORDS_STAGE 13
#define CLUSTER_WORDS_STAGE 14
#include "../bgfx_compute.sh"
#include "../packed_color.sh"
#include "cluster_words.sh"

/// Direct3D counts the vertices of every draw from 0, the others from the draw's first vertex on.
#ifndef CLUSTER_COUNTS_FROM_ZERO
#define CLUSTER_COUNTS_FROM_ZERO BGFX_SHADER_LANGUAGE_HLSL
#endif

#if CLUSTER_COUNTS_FROM_ZERO
BUFFER_RO(s_cluster_counters, uint, 11);
#endif
/// The triangles of the draws, one after another: a cluster times CLUSTER_MAX_TRIANGLES, plus the triangle's place in it.
BUFFER_RO(s_cluster_shown, uint, 12);
/// The vertices of the mesh (gfx::mesh_vertex).
BUFFER_RAW_RO(s_cluster_vertices, 15);

/// gfx::mesh_vertex, in words.
#define CLUSTER_VERTEX_WORDS 11u
#define CLUSTER_VERTEX_BASIS 3u
#define CLUSTER_VERTEX_TEXCOORD 6u

/// The first word of the vertex that vertex @p _vertex of draw @p _draw of its pass stands for.
uint ClusterFindVertex(int _vertex, float _draw)
{
	uint place = uint(_vertex) / 3u;
	uint corner = uint(_vertex) % 3u;
#if CLUSTER_COUNTS_FROM_ZERO
	place += s_cluster_counters[uint(CLUSTER_COUNTER_DRAWS) + uint(u_cluster_pass[0].x + _draw + 0.5)];
#endif
	uint shown = s_cluster_shown[place];
	ClusterPacked opened = ClusterOpen(shown / uint(CLUSTER_MAX_TRIANGLES));
	uvec3 corners = ClusterTriangle(opened, shown % uint(CLUSTER_MAX_TRIANGLES));
	uint own = corner == 0u ? corners.x : (corner == 1u ? corners.y : corners.z);
	return ClusterVertex(opened, own) * CLUSTER_VERTEX_WORDS;
}

vec3 ClusterReadPosition(uint _vertex)
{
	return vec3(rawLoadFloat(s_cluster_vertices, _vertex),
	            rawLoadFloat(s_cluster_vertices, _vertex + 1u),
	            rawLoadFloat(s_cluster_vertices, _vertex + 2u));
}

/// Vector @p _index of its basis, as the vertex attribute of it reads: 0 the normal, 1 the tangent, 2 the bitangent.
vec4 ClusterReadBasis(uint _vertex, uint _index)
{
	return unpackColorRGBA8(rawLoadUint(s_cluster_vertices, _vertex + CLUSTER_VERTEX_BASIS + _index));
}

vec2 ClusterReadTexcoord(uint _vertex)
{
	return vec2(rawLoadFloat(s_cluster_vertices, _vertex + CLUSTER_VERTEX_TEXCOORD),
	            rawLoadFloat(s_cluster_vertices, _vertex + CLUSTER_VERTEX_TEXCOORD + 1u));
}

#endif // CLUSTER_VERTEX_SH_HEADER_GUARD
