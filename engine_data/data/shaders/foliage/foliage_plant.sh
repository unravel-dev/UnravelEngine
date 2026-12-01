#ifndef FOLIAGE_PLANT_SH_HEADER_GUARD
#define FOLIAGE_PLANT_SH_HEADER_GUARD

/*
 * A plant's six words in the GPU store (foliage_gpu_store.h; foliage_instance in foliage_store.h), decoded as the CPU
 * decodes them (foliage_store.cpp): the vertex shaders' instance matrix (foliage_instance.sh) and the culling kernel
 * (cs_foliage_cull.eshader) read them alike.
 *   w0 = x | y << 16, w1 = z | yaw << 16 (16-bit steps across the cell's box, yaw a share of a turn),
 *   w2 = up (two signed bytes of a hemi-octahedral vector) | scale << 16 (a half float),
 *   w3 = id, w4 = cell, w5 = type | flags << 16.
 * The store holds each cell's box first: cell c's minimum at element 2c, its size at 2c + 1 (floats as their bits).
 */

#include "foliage_cull_constants.sh"

/// The first word of plant @p _index in a store whose plants start at element @p _base (4 words an element).
uint foliage_plant_first_word(uint _base, uint _index)
{
	return _base * 4u + _index * uint(FOLIAGE_STORE_PLANT_WORDS);
}

/// The first word of cell @p _cell's box: its minimum, then (at FOLIAGE_STORE_CELL_WORDS / 2) its size.
uint foliage_cell_first_word(uint _cell)
{
	return _cell * uint(FOLIAGE_STORE_CELL_WORDS);
}

/// The float of the half in the low 16 bits of @p _bits.
float foliage_half_to_float(uint _bits)
{
	uint exponent = (_bits >> 10u) & 0x1Fu;
	uint mantissa = _bits & 0x3FFu;
	float denormal = float(mantissa) * (1.0 / 16777216.0);
	float normal = exp2(float(exponent) - 15.0) * (1.0 + float(mantissa) * (1.0 / 1024.0));
	float value = exponent == 0u ? denormal : normal;
	return (_bits & 0x8000u) != 0u ? -value : value;
}

/// The signed byte in bits 0..7 of @p _bits as -1..1.
float foliage_snorm8(uint _bits)
{
	uint byte_value = _bits & 0xFFu;
	float value = float(byte_value) - (byte_value >= 128u ? 256.0 : 0.0);
	return max(value / 127.0, -1.0);
}

/// Where in component space a plant stands: its steps (@p _w0, @p _w1) across its cell's box (@p _box_min, @p _box_size),
/// in the order the CPU computes it (foliage_culling.cpp), so the two cull the same plants.
vec3 foliage_plant_position(vec3 _box_min, vec3 _box_size, uint _w0, uint _w1)
{
	vec3 steps = vec3(float(_w0 & 0xFFFFu), float(_w0 >> 16u), float(_w1 & 0xFFFFu));
	return _box_min + steps * (_box_size / 65535.0);
}

/// The plant's turn about its up axis, in radians, from @p _w1.
float foliage_plant_yaw(uint _w1)
{
	return float(_w1 >> 16u) * (6.283185307179586 / 65536.0);
}

/// The plant's scale, from @p _w2.
float foliage_plant_scale(uint _w2)
{
	return foliage_half_to_float(_w2 >> 16u);
}

/// The plant's up axis, from @p _w2: the hemi-octahedral square turned back 45 degrees (+Y for 0, 0).
vec3 foliage_plant_up(uint _w2)
{
	float u = foliage_snorm8(_w2);
	float v = foliage_snorm8(_w2 >> 8u);
	float px = (u + v) * 0.5;
	float pz = (u - v) * 0.5;
	return normalize(vec3(px, max(1.0 - abs(px) - abs(pz), 0.0), pz));
}

/// The unit axes of a plant standing along @p _up and turned @p _yaw about it, as its matrix's columns before its scale:
/// +Y to up along the shortest arc (foliage_rotation), then the turn about +Y (foliage_instance.sh's
/// foliage_plant_matrix_thinning composes the same).
void foliage_plant_axes(vec3 _up, float _yaw, out vec3 _x, out vec3 _y, out vec3 _z)
{
	float k = 1.0 / max(1.0 + _up.y, 0.000001);
	float ax = _up.z;
	float az = -_up.x;
	vec3 align0 = vec3(1.0 - az * az * k, az, ax * az * k);
	vec3 align1 = vec3(-az, _up.y, ax);
	vec3 align2 = vec3(ax * az * k, -ax, 1.0 - ax * ax * k);
	float c = cos(_yaw);
	float s = sin(_yaw);
	_x = c * align0 - s * align2;
	_y = align1;
	_z = s * align0 + c * align2;
}

/// The plant's type, from @p _w5.
uint foliage_plant_type(uint _w5)
{
	return _w5 & 0xFFFFu;
}

/// foliage_hash32 (foliage_store.cpp): a plant's id spread over 32 bits.
uint foliage_hash32(uint _value)
{
	uint value = _value;
	value ^= value >> 16u;
	value *= 0x7feb352du;
	value ^= value >> 15u;
	value *= 0x846ca68bu;
	value ^= value >> 16u;
	return value;
}

/// foliage_thinning_rank (foliage_store.cpp): the density below which the plant with id @p _id is left out, in [0, 1).
float foliage_thinning_rank(uint _id)
{
	return float(foliage_hash32(_id) >> 8u) * (1.0 / 16777216.0);
}

#endif // FOLIAGE_PLANT_SH_HEADER_GUARD
