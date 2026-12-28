#ifndef MORPH_COMMON_SH_HEADER_GUARD
#define MORPH_COMMON_SH_HEADER_GUARD

/*
 * What the morph deform pass's shaders share (morph_deform_dispatcher.h). The groups of a dispatch go over the vertices of
 * the mesh along x and over the models or their streams along y. morph_deform_plan.h holds the same sizes in C++.
 */

#include "../bgfx_compute.sh"

/// The threads of a group, along x.
#define MORPH_GROUP_SIZE 64

/// The uints of a slot in the table of deltas: its vertex, and the first of its deltas.
#define MORPH_SLOT_UINTS 2u
/// The uints of a delta there, its target aside: the position delta (3 floats) and the packed normal delta.
#define MORPH_DELTA_UINTS 4u
/// The models of a dispatch start at a multiple of this many uints in the table of models, so that a float names the
/// place exactly.
#define MORPH_BLOCK_UINTS 16u
/// The uints of a vertex in a deform stream: the position as 3 floats, then the normal, tangent and bitangent as
/// 3 x Uint8 normalized each. The mesh's own vertices start with the same ones.
#define MORPH_STREAM_UINTS 6u
/// Where the normal is in both, the tangent and the bitangent after it.
#define MORPH_BASIS_UINT 3u

/// x = the slots or vertices to go over, y = the stride of the mesh's vertices in uints, z = the block of the table of
/// models the dispatch's start at, w = the uints of a model there.
uniform vec4 u_morph_step;

#endif // MORPH_COMMON_SH_HEADER_GUARD
