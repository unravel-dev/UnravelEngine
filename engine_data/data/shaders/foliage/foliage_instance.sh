#ifndef FOLIAGE_INSTANCE_SH_HEADER_GUARD
#define FOLIAGE_INSTANCE_SH_HEADER_GUARD

/*
 * Foliage instances (foliage_gpu_store.h), read by the FOLIAGE variants: a draw's instance carries a plant's index in
 * the store as two 16-bit halves (i_data0.x low, i_data0.z high: foliage_gpu_record) and its dither (i_data0.y); the
 * vertex shader reads the plant's 24 bytes from the store, a shader buffer of uint4 elements (shader_buffer.sh), and
 * its cell's box from the table at the store's start.
 *
 * A plant's six words decode as foliage_plant.sh says. The matrix is the component's (u_foliage_world), then the plant's place, turn and scale, then the drawn submesh's
 * node (u_foliage_node), as foliage_rotation builds the turn on the CPU.
 */

#include "../shader_buffer.sh"
#include "foliage_plant.sh"

/// FOLIAGE_STORE_STAGE in foliage_gpu_store.h.
SHADER_BUFFER_UINT4(s_foliage_instances, 7);

/// x = the element the instances start at (foliage_gpu_store::get_instance_base).
uniform vec4 u_foliage_params;
/// The component's entity to world.
uniform mat4 u_foliage_world;
/// The drawn submesh's node, relative to the mesh's root.
uniform mat4 u_foliage_node;

/// The world matrix of the plant a draw's instance @p _instance (i_data0) names, with the drawn submesh's node.
mat4 foliage_instance_matrix(vec4 _instance)
{
	uint index = uint(_instance.x) + uint(_instance.z) * 65536u;
	uint word = foliage_plant_first_word(uint(u_foliage_params.x), index);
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
	uint cell_element = foliage_cell_first_word(cell) / 4u;
	vec4 box_min = uintBitsToFloat(shader_buffer_uint4(s_foliage_instances, cell_element));
	vec4 box_size = uintBitsToFloat(shader_buffer_uint4(s_foliage_instances, cell_element + 1u));
	vec3 position = foliage_plant_position(box_min.xyz, box_size.xyz, w0, w1);
	float yaw = foliage_plant_yaw(w1);
	float scale = foliage_plant_scale(w2);
	vec3 up = foliage_plant_up(w2);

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
