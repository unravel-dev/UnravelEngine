#ifndef CLUSTER_BITS_SH_HEADER_GUARD
#define CLUSTER_BITS_SH_HEADER_GUARD

/*
 * Reads values of a few bits from the words of the clusters (cluster_mesh::words).
 */

#include "clusters.sh"

#ifndef CLUSTER_WORDS_STAGE
#define CLUSTER_WORDS_STAGE 0
#endif
BUFFER_RO(s_cluster_words, uint, CLUSTER_WORDS_STAGE);

/// The @p _width bits from bit @p _bit after the start of word @p _word on.
uint ClusterReadBits(uint _word, uint _bit, uint _width)
{
	uint word = _word + _bit / 32u;
	uint shift = _bit % 32u;
	// The next word counts for nothing where the first has all: its bits lie above them. A shift by all 32 is not defined.
	uint bits = (s_cluster_words[word] >> shift) | ((s_cluster_words[word + 1u] << 1u) << (31u - shift));
	return ClusterLowBits(bits, _width);
}

#endif // CLUSTER_BITS_SH_HEADER_GUARD
