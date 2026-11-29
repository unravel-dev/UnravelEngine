#ifndef FOLIAGE_INSTANCE_SH_HEADER_GUARD
#define FOLIAGE_INSTANCE_SH_HEADER_GUARD

/*
 * Foliage instances (foliage_gpu_store.h), read by the FOLIAGE variants: a draw's instance carries a plant's index in
 * the store as two 16-bit halves (i_data0.x low, i_data0.z high: foliage_gpu_record) and its dither (i_data0.y); the
 * vertex shader reads the plant's 24 bytes from the store, a shader buffer of uint4 elements (shader_buffer.sh), and
 * its cell's box from the table at the store's start.
 *
 * A plant's six words (foliage_instance in foliage_store.h):
 *   w0 = x | y << 16, w1 = z | yaw << 16 (16-bit steps across the cell's box, yaw a share of a turn),
 *   w2 = up (two signed bytes of a hemi-octahedral vector) | scale << 16 (a half float),
 *   w3 = id, w4 = cell, w5 = type | flags << 16.
 * The matrix is the component's (u_foliage_world), then the plant's place, turn and scale, then the drawn submesh's
 * node (u_foliage_node), as foliage_rotation builds the turn on the CPU.
 */

#include "../shader_buffer.sh"

/// FOLIAGE_STORE_STAGE in foliage_gpu_store.h.
SHADER_BUFFER_UINT4(s_foliage_instances, 7);

/// x = the element the instances start at (foliage_gpu_store::get_instance_base).
uniform vec4 u_foliage_params;
/// The component's entity to world.
uniform mat4 u_foliage_world;
/// The drawn submesh's node, relative to the mesh's root.
uniform mat4 u_foliage_node;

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

/// The world matrix of the plant a draw's instance @p _instance (i_data0) names, with the drawn submesh's node.
mat4 foliage_instance_matrix(vec4 _instance)
{
	uint index = uint(_instance.x) + uint(_instance.z) * 65536u;
	uint word = uint(u_foliage_params.x) * 4u + index * 6u;
	uint element = word / 4u;
	uvec4 a = shader_buffer_uint4(s_foliage_instances, element);
	uvec4 b = shader_buffer_uint4(s_foliage_instances, element + 1u);
	// An odd plant starts half way through an element.
	bool odd = (index & 1u) != 0u;
	uint w0 = odd ? a.z : a.x;
	uint w1 = odd ? a.w : a.y;
	uint w2 = odd ? b.x : a.z;
	uint w4 = odd ? b.z : b.x;

	uint cell = w4;
	vec4 box_min = uintBitsToFloat(shader_buffer_uint4(s_foliage_instances, cell * 2u));
	vec4 box_size = uintBitsToFloat(shader_buffer_uint4(s_foliage_instances, cell * 2u + 1u));
	vec3 steps = vec3(float(w0 & 0xFFFFu), float(w0 >> 16u), float(w1 & 0xFFFFu)) * (1.0 / 65535.0);
	vec3 position = box_min.xyz + steps * box_size.xyz;

	float yaw = float(w1 >> 16u) * (6.283185307179586 / 65536.0);
	float scale = foliage_half_to_float(w2 >> 16u);

	// The up axis: the hemi-octahedral square turned back 45 degrees.
	float u = foliage_snorm8(w2);
	float v = foliage_snorm8(w2 >> 8u);
	float px = (u + v) * 0.5;
	float pz = (u - v) * 0.5;
	vec3 up = normalize(vec3(px, max(1.0 - abs(px) - abs(pz), 0.0), pz));

	// +Y to up along the shortest arc (foliage_rotation), its columns.
	float k = 1.0 / max(1.0 + up.y, 0.000001);
	float ax = up.z;
	float az = -up.x;
	vec3 align0 = vec3(1.0 - az * az * k, az, ax * az * k);
	vec3 align1 = vec3(-az, up.y, ax);
	vec3 align2 = vec3(ax * az * k, -ax, 1.0 - ax * ax * k);
	// Then the turn about +Y.
	float c = cos(yaw);
	float s = sin(yaw);
	vec3 column0 = (c * align0 - s * align2) * scale;
	vec3 column1 = align1 * scale;
	vec3 column2 = (s * align0 + c * align2) * scale;
	mat4 plant = mtxFromCols(vec4(column0, 0.0), vec4(column1, 0.0), vec4(column2, 0.0), vec4(position, 1.0));
	return mul(u_foliage_world, mul(plant, u_foliage_node));
}

#endif // FOLIAGE_INSTANCE_SH_HEADER_GUARD
