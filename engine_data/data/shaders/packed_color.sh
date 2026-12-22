#ifndef __PACKED_COLOR_SH__
#define __PACKED_COLOR_SH__

/*
 * A colour in one word, RGBA8 with red in the low byte: what math::packUnorm4x8 writes on the CPU.
 */

/// @p color, clamped to 0..1, as a word.
uint packColorRGBA8(vec4 color)
{
	uvec4 bytes = uvec4(saturate(color) * 255.0 + vec4_splat(0.5));
	return bytes.x | (bytes.y << 8u) | (bytes.z << 16u) | (bytes.w << 24u);
}

/// The colour of the word @p word.
vec4 unpackColorRGBA8(uint word)
{
	return vec4(float(word & 0xffu), float((word >> 8u) & 0xffu), float((word >> 16u) & 0xffu), float(word >> 24u)) * (1.0 / 255.0);
}

#endif // __PACKED_COLOR_SH__
