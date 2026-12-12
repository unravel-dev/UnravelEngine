#ifndef MG_PATH_HIT_SH_HEADER_GUARD
#define MG_PATH_HIT_SH_HEADER_GUARD

/*
 * The editor's path tracer's hit records (editor/editor/rendering/path_tracer/): what its hit kernel writes of the
 * surface at each traced hit, from which a material graph's path hit shader (fs_material_graph_path_hit.sh) evaluates
 * the surface, as the G-buffer's vertex shader hands one to a material. The hits are sorted by material slot: a pixel of
 * the hits' target is a place in that order, MG_PATH_HIT_TARGET_WIDTH places to a row and an even number of rows, so no
 * 2x2 quad of pixels reaches past it. The buffer holds MG_PATH_HIT_WORDS words a record, floats as their bits, laid out
 * by word: word w of the record at place i is at w * MG_PATH_HIT_RECORD_STRIDE + i, the stride being the target's
 * pixels, so neighbouring pixels read neighbouring words. After the records come two words a material slot, the first
 * place of its hits and their count (MG_PATH_HIT_RANGE_AT). The C++ mirror is material_graph_path_hit in
 * material_graph_compiler.h.
 *
 *   position      3  the hit's world position, absolute
 *   normal        3  the interpolated vertex normal in world space, unit
 *   tangent       3  the interpolated tangent and bitangent in world space, unit
 *   bitangent     3
 *   face normal   3  the triangle's normal by its winding, in world space, unit: the side its front faces look out of
 *   view          3  unit vector from the hit back along the ray
 *   uv0, uv1      2  each
 *   color         1  the vertex colour, RGBA8 (mg_pack_color)
 *   object       12  the object to world transform as the G-buffer's vertex shader packs it (v_object0..2): each axis
 *                    with one component of the position
 *   screen uv     2  the path's pixel on the view, 0 to 1 from the top-left corner
 *   dither        1  a random number, 0 to 1, that a Dithered or masked surface clips by (mg_is_alpha_clipped)
 */

#define MG_PATH_HIT_POSITION 0u
#define MG_PATH_HIT_NORMAL 3u
#define MG_PATH_HIT_TANGENT 6u
#define MG_PATH_HIT_BITANGENT 9u
#define MG_PATH_HIT_FACE_NORMAL 12u
#define MG_PATH_HIT_VIEW 15u
#define MG_PATH_HIT_UV0 18u
#define MG_PATH_HIT_UV1 20u
#define MG_PATH_HIT_COLOR 22u
#define MG_PATH_HIT_OBJECT 23u
#define MG_PATH_HIT_SCREEN_UV 35u
#define MG_PATH_HIT_DITHER 37u
#define MG_PATH_HIT_WORDS 38u

/// Places in a row of the hits' target.
#define MG_PATH_HIT_TARGET_WIDTH 1024u
/// The stage the records are bound at: the skinning palette's, which no graph texture takes and a hit does not need.
#define MG_PATH_HIT_STAGE 7

/// x: the records' stride, the pixels of the hits' target; y: the material slot a draw shades (vs_pt_slot_rects).
uniform vec4 u_mg_path_hit;

#define MG_PATH_HIT_RECORD_STRIDE uint(u_mg_path_hit.x)

/// The place in the sorted order that the pixel of the hits' target at @p frag_coord holds.
uint mg_path_hit_index(vec2 frag_coord)
{
	return uint(frag_coord.y) * MG_PATH_HIT_TARGET_WIDTH + uint(frag_coord.x);
}

/// The pixel of the hits' target that holds place @p place of the sorted order.
ivec2 mg_path_hit_texel(uint place)
{
	return ivec2(int(place % MG_PATH_HIT_TARGET_WIDTH), int(place / MG_PATH_HIT_TARGET_WIDTH));
}

/// Where word @p _word of the record at place @p _place is.
#define MG_PATH_HIT_AT(_place, _word) ((_word) * MG_PATH_HIT_RECORD_STRIDE + (_place))

/// Where the range of material slot @p _slot is: the first place of its hits, then their count.
#define MG_PATH_HIT_RANGE_AT(_slot) (MG_PATH_HIT_WORDS * MG_PATH_HIT_RECORD_STRIDE + (_slot) * 2u)

/// Reads two, three or four floats of the record at place @p _place from word @p _word on.
#define MG_LOAD_RECORD_VEC2(_buffer, _place, _word)                                                                    \
	vec2(uintBitsToFloat(_buffer[MG_PATH_HIT_AT(_place, _word)]), uintBitsToFloat(_buffer[MG_PATH_HIT_AT(_place, (_word) + 1u)]))
#define MG_LOAD_RECORD_VEC3(_buffer, _place, _word)                                                                    \
	vec3(MG_LOAD_RECORD_VEC2(_buffer, _place, _word), uintBitsToFloat(_buffer[MG_PATH_HIT_AT(_place, (_word) + 2u)]))
#define MG_LOAD_RECORD_VEC4(_buffer, _place, _word)                                                                    \
	vec4(MG_LOAD_RECORD_VEC3(_buffer, _place, _word), uintBitsToFloat(_buffer[MG_PATH_HIT_AT(_place, (_word) + 3u)]))

/// Writes the floats of @p _value into the record at place @p _place from word @p _word on.
#define MG_STORE_RECORD_VEC2(_buffer, _place, _word, _value)                                                           \
	{                                                                                                                  \
		vec2 mg_stored2 = (_value);                                                                                    \
		_buffer[MG_PATH_HIT_AT(_place, _word)] = floatBitsToUint(mg_stored2.x);                                        \
		_buffer[MG_PATH_HIT_AT(_place, (_word) + 1u)] = floatBitsToUint(mg_stored2.y);                                 \
	}
#define MG_STORE_RECORD_VEC3(_buffer, _place, _word, _value)                                                           \
	{                                                                                                                  \
		vec3 mg_stored3 = (_value);                                                                                    \
		_buffer[MG_PATH_HIT_AT(_place, _word)] = floatBitsToUint(mg_stored3.x);                                        \
		_buffer[MG_PATH_HIT_AT(_place, (_word) + 1u)] = floatBitsToUint(mg_stored3.y);                                 \
		_buffer[MG_PATH_HIT_AT(_place, (_word) + 2u)] = floatBitsToUint(mg_stored3.z);                                 \
	}
#define MG_STORE_RECORD_VEC4(_buffer, _place, _word, _value)                                                           \
	{                                                                                                                  \
		vec4 mg_stored4 = (_value);                                                                                    \
		_buffer[MG_PATH_HIT_AT(_place, _word)] = floatBitsToUint(mg_stored4.x);                                        \
		_buffer[MG_PATH_HIT_AT(_place, (_word) + 1u)] = floatBitsToUint(mg_stored4.y);                                 \
		_buffer[MG_PATH_HIT_AT(_place, (_word) + 2u)] = floatBitsToUint(mg_stored4.z);                                 \
		_buffer[MG_PATH_HIT_AT(_place, (_word) + 3u)] = floatBitsToUint(mg_stored4.w);                                 \
	}

/// The RGBA8 word of @p color, each channel in [0, 1], red in the low byte.
uint mg_pack_color(vec4 color)
{
	uvec4 bytes = uvec4(saturate(color) * 255.0 + vec4_splat(0.5));
	return bytes.x | (bytes.y << 8u) | (bytes.z << 16u) | (bytes.w << 24u);
}

/// The colour of the RGBA8 word @p word (mg_pack_color).
vec4 mg_unpack_color(uint word)
{
	return vec4(float(word & 0xffu), float((word >> 8u) & 0xffu), float((word >> 16u) & 0xffu), float(word >> 24u)) * (1.0 / 255.0);
}

#endif // MG_PATH_HIT_SH_HEADER_GUARD
