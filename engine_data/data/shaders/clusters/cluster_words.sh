#ifndef CLUSTER_WORDS_SH_HEADER_GUARD
#define CLUSTER_WORDS_SH_HEADER_GUARD

/*
 * Reads the words of a cluster. MIRROR of packed_cluster in engine/engine/rendering/clusters/cluster_packing.h.
 */

#include "clusters.sh"

/// cluster_mesh::words, and cluster_record, CLUSTER_RECORD_ROWS rows each.
#ifndef CLUSTER_WORDS_STAGE
#define CLUSTER_WORDS_STAGE 0
#define CLUSTER_RECORDS_STAGE 1
#endif
BUFFER_RO(s_cluster_words, uint, CLUSTER_WORDS_STAGE);
BUFFER_RO(s_cluster_records, uvec4, CLUSTER_RECORDS_STAGE);

/// The words of the first corner of a cluster.
#define CLUSTER_CORNER_WORDS 3u

/// What it takes to read the words of a cluster: where each part starts, and the bits of its values.
struct ClusterPacked
{
	uint counts;
	uint first_vertex;
	float position_step;
	uint first_word;
	uint vertices_word;
	uint triangles_word;
	uint vertex_width;
	uvec3 position_widths;
	uint corner_width;
	uint span_width;
};

ClusterPacked ClusterOpen(uint _cluster)
{
	uint row = _cluster * uint(CLUSTER_RECORD_ROWS);
	uvec4 about = s_cluster_records[row + 2u];
	ClusterPacked opened;
	opened.counts = s_cluster_records[row + 1u].w;
	opened.first_word = about.x;
	opened.first_vertex = about.y;
	opened.position_step = uintBitsToFloat(about.z);
	opened.vertex_width = about.w & 63u;
	opened.position_widths = uvec3((about.w >> 6u) & 15u, (about.w >> 10u) & 15u, (about.w >> 14u) & 15u);
	opened.corner_width = (about.w >> 18u) & 15u;
	opened.span_width = (about.w >> 22u) & 15u;
	uint vertices = ClusterVertexCount(opened.counts);
	uint position_width = opened.position_widths.x + opened.position_widths.y + opened.position_widths.z;
	opened.vertices_word = opened.first_word + CLUSTER_CORNER_WORDS + (vertices * position_width + 31u) / 32u;
	opened.triangles_word = opened.vertices_word + (vertices * opened.vertex_width + 31u) / 32u;
	return opened;
}

/// The @p _width bits from bit @p _bit after the start of word @p _word on.
uint ClusterReadBits(uint _word, uint _bit, uint _width)
{
	uint word = _word + _bit / 32u;
	uint shift = _bit % 32u;
	// The next word counts for nothing where the first has all: its bits lie above them. A shift by all 32 is not defined.
	uint bits = (s_cluster_words[word] >> shift) | ((s_cluster_words[word + 1u] << 1u) << (31u - shift));
	return ClusterLowBits(bits, _width);
}

/// Vertex @p _index of the cluster in the mesh.
uint ClusterVertex(ClusterPacked _opened, uint _index)
{
	return _opened.first_vertex + ClusterReadBits(_opened.vertices_word, _index * _opened.vertex_width, _opened.vertex_width);
}

/// The corner that the positions of the cluster are steps from.
vec3 ClusterLeastCorner(ClusterPacked _opened)
{
	return vec3(uintBitsToFloat(s_cluster_words[_opened.first_word]),
	            uintBitsToFloat(s_cluster_words[_opened.first_word + 1u]),
	            uintBitsToFloat(s_cluster_words[_opened.first_word + 2u]));
}

/// The size of the box from it on that they lie in.
vec3 ClusterBoxSize(ClusterPacked _opened)
{
	return vec3((uvec3(1u, 1u, 1u) << _opened.position_widths) - uvec3(1u, 1u, 1u)) * _opened.position_step;
}

/// How many steps from it vertex @p _index lies along each axis.
uvec3 ClusterPositionSteps(ClusterPacked _opened, uint _index)
{
	uvec3 widths = _opened.position_widths;
	uint width = widths.x + widths.y + widths.z;
	uint steps = ClusterReadBits(_opened.first_word + CLUSTER_CORNER_WORDS, _index * width, width);
	return uvec3(ClusterLowBits(steps, widths.x),
	             ClusterLowBits(steps >> widths.x, widths.y),
	             ClusterLowBits(steps >> (widths.x + widths.y), widths.z));
}

/// The corners of triangle @p _index among the vertices of the cluster.
uvec3 ClusterTriangle(ClusterPacked _opened, uint _index)
{
	uint span = _opened.span_width;
	uint width = _opened.corner_width + 2u * span;
	uint corners = ClusterReadBits(_opened.triangles_word, _index * width, width);
	uint first = ClusterLowBits(corners, _opened.corner_width);
	return uvec3(first,
	             first + ClusterLowBits(corners >> _opened.corner_width, span),
	             first + ClusterLowBits(corners >> (_opened.corner_width + span), span));
}

#endif // CLUSTER_WORDS_SH_HEADER_GUARD
