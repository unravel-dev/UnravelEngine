#ifndef SKINNING_PALETTE_SH_HEADER_GUARD
#define SKINNING_PALETTE_SH_HEADER_GUARD

/*
 * Bone palettes of skinned draws (skinning_palette_buffer.h), in a shader buffer (shader_buffer.sh): a storage buffer,
 * or a texture in the SHADER_BUFFER_TEXTURES variants. A bone is the top three rows of its affine skinning matrix
 * (bone world x inverse bind), three vec4s in a row. A draw's palette starts at a row, which an instance carries or
 * u_skin_rows gives a single draw; a vertex's bone indices count bones from there.
 */

#include "shader_buffer.sh"

/// SKINNING_PALETTE_STAGE in skinning_palette_buffer.h.
SHADER_BUFFER_FLOAT4(s_skin_palettes, 7);

/// The palette rows of a single skinned draw (skinning_palette_buffer::bind): x = the first row, y = the first row of
/// the previous frame's palette.
uniform vec4 u_skin_rows;

#define SKIN_PALETTE_ROWS_PER_BONE 3u

/// The skinning matrix of a vertex: the rows of its four bones blended by weight. Every skinned shader calls this one
/// function, so the G-buffer and the velocity pass compute the same position bit for bit (the velocity pass draws
/// with an EQUAL depth test against the G-buffer depth).
///
/// The bottom row is the blend of the bones' (0, 0, 0, 1) rows, (0, 0, 0, sum of weights). The shaders take the matrix
/// as affine and never divide by w, so the weights have to sum to one: the mesh import keeps each vertex's four
/// strongest influences and scales their weights to that.
mat4 skin_palette_matrix(float _first_row, vec4 _indices, vec4 _weights)
{
	uint base = uint(_first_row);
	uvec4 rows = uvec4(base, base, base, base) + uvec4(_indices) * SKIN_PALETTE_ROWS_PER_BONE;
	vec4 row0 = _weights.x * shader_buffer_float4(s_skin_palettes, rows.x)
	          + _weights.y * shader_buffer_float4(s_skin_palettes, rows.y)
	          + _weights.z * shader_buffer_float4(s_skin_palettes, rows.z)
	          + _weights.w * shader_buffer_float4(s_skin_palettes, rows.w);
	vec4 row1 = _weights.x * shader_buffer_float4(s_skin_palettes, rows.x + 1u)
	          + _weights.y * shader_buffer_float4(s_skin_palettes, rows.y + 1u)
	          + _weights.z * shader_buffer_float4(s_skin_palettes, rows.z + 1u)
	          + _weights.w * shader_buffer_float4(s_skin_palettes, rows.w + 1u);
	vec4 row2 = _weights.x * shader_buffer_float4(s_skin_palettes, rows.x + 2u)
	          + _weights.y * shader_buffer_float4(s_skin_palettes, rows.y + 2u)
	          + _weights.z * shader_buffer_float4(s_skin_palettes, rows.z + 2u)
	          + _weights.w * shader_buffer_float4(s_skin_palettes, rows.w + 2u);
	float weight_sum = _weights.x + _weights.y + _weights.z + _weights.w;
	return mtxFromRows(row0, row1, row2, vec4(0.0, 0.0, 0.0, weight_sum));
}

/// The part of a baked animation draw (baked_animation_store::bind): x = rows from an instance's frame row to the
/// submesh's palette, y = 1 for a rigid submesh, whose vertices follow the palette's one bone (its node) with weight 1.
uniform vec4 u_baked_part;

/// The skinning matrix of a vertex of a baked animation draw (baked_animation.h): the baked palettes are in the mesh's
/// model space, and the instance carries its world matrix as its top three rows and its frame's first row. Every baked
/// shader calls this one function, so the G-buffer and the velocity pass compute the same position bit for bit.
mat4 baked_skin_matrix(vec4 _world0, vec4 _world1, vec4 _world2, float _frame_row, vec4 _indices, vec4 _weights)
{
	float rigid = u_baked_part.y;
	vec4 indices = _indices * (1.0 - rigid);
	vec4 weights = mix(_weights, vec4(1.0, 0.0, 0.0, 0.0), rigid);
	mat4 world = mtxFromRows(_world0, _world1, _world2, vec4(0.0, 0.0, 0.0, 1.0));
	return mul(world, skin_palette_matrix(_frame_row + u_baked_part.x, indices, weights));
}

#endif // SKINNING_PALETTE_SH_HEADER_GUARD
