#ifndef FOLIAGE_INSTANCE_SH_HEADER_GUARD
#define FOLIAGE_INSTANCE_SH_HEADER_GUARD

/*
 * Foliage instances (foliage_gpu_store.h), read by the FOLIAGE variants: a draw's instance carries a plant's index in
 * the store as two 16-bit halves (i_data0.x low, i_data0.z high: foliage_gpu_record), its dither (i_data0.y) and the
 * bend bodies give it (i_data0.w, foliage_instance_bend); the
 * vertex shader reads the plant's 24 bytes from the store, a shader buffer of uint4 elements (shader_buffer.sh), and
 * its cell's box from the table at the store's start.
 *
 * A plant's six words decode as foliage_plant.sh says. The matrix is the component's (u_foliage_world), then the plant's
 * place, turn and scale, then the drawn submesh's node (u_foliage_node), as foliage_rotation builds the turn on the CPU.
 * A type that thins out with distance widens the plants it keeps across their up axis (u_foliage_thinning), so they cover
 * the ground as all of them did. The wind (foliage_wind.sh) then pushes the vertex. A type with a Base Shade darkens its
 * plants toward their base (foliage_base_light), and one with a Canopy Occlusion the middle of their canopy in ambient
 * light (foliage_canopy.sh).
 */

#include "../shader_buffer.sh"
#include "foliage_canopy.sh"
#include "foliage_plant.sh"
#include "foliage_cull_constants.sh"
#include "foliage_wind.sh"

/// FOLIAGE_STORE_STAGE in foliage_gpu_store.h.
SHADER_BUFFER_UINT4(s_foliage_instances, 7);

/// x = the element the instances start at (foliage_gpu_store::get_instance_base), y and z the shadow band and the
/// distance its plants sway within (foliage_instance_place), w the drawn type's Base Shade as the log2 of the share of
/// the light its plants' lowest point gets (foliage_type_draw::base_light), 0 for none.
uniform vec4 u_foliage_params;
/// The component's entity to world.
uniform mat4 u_foliage_world;
/// The drawn submesh's node, relative to the mesh's root.
uniform mat4 u_foliage_node;
/// The drawn type's thinning as the view sees it (foliage_type_draw::thinning): how far a plant is through it is
/// saturate(x * its distance from the camera / its scale - y) (foliage_lod_table::get_thinning_progress); z = the share
/// of the plants left at the end, w = how much of the ground's look the last of them take on (Ground Blend). All 0 for
/// a type that does not thin.
uniform vec4 u_foliage_thinning;

/// How far a plant whose sphere's centre is at world point @p _centre, of scale @p _scale, is through its type's
/// thinning, seen from the camera (u_wind_field[3]): 0 near, 1 at the cull size.
float foliage_thinning_progress(vec3 _centre, float _scale)
{
	return saturate(u_foliage_thinning.x * length(_centre - u_wind_field[3].xyz) / max(_scale, 0.000001) - u_foliage_thinning.y);
}

/// How much wider the plants a type keeps grow at thinning progress @p _progress: one over the square root of the share
/// left, so they cover the ground as all of them did.
float foliage_thinning_widening(float _progress)
{
	return inversesqrt(max(mix(1.0, u_foliage_thinning.z, _progress), 0.0001));
}

/// The world matrix of the plant a draw's instance @p _instance (i_data0) names: the component's world, then the plant's
/// place, turn, scale and the widening of its type's thinning; without the drawn submesh's node. @p _progress is how far
/// the plant is through the thinning.
mat4 foliage_plant_matrix_thinning(vec4 _instance, out float _progress)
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
	// A type that thins widens the plants it keeps; the others (every type's draws but ground cover's) skip the work.
	_progress = 0.0;
	float widening = 1.0;
	if(u_foliage_thinning.x > 0.0)
	{
		// The plant's sphere's centre rises along its up axis (shape.w per unit of its scale), as the cull measures it.
		vec3 centre = mul(u_foliage_world, vec4(position + up * (u_foliage_shape.w * scale), 1.0)).xyz;
		_progress = foliage_thinning_progress(centre, scale);
		widening = foliage_thinning_widening(_progress);
	}
	vec3 column0 = (c * align0 - s * align2) * (scale * widening);
	vec3 column1 = align1 * scale;
	vec3 column2 = (s * align0 + c * align2) * (scale * widening);
    mat4 plant = mtxFromCols(vec4(column0, 0.0), vec4(column1, 0.0), vec4(column2, 0.0), vec4(position, 1.0));
	return mul(u_foliage_world, plant);
}

/// The world matrix of the plant a draw's instance @p _instance (i_data0) names, widened as its type thins out; without
/// the drawn submesh's node.
mat4 foliage_plant_matrix(vec4 _instance)
{
	float progress;
	return foliage_plant_matrix_thinning(_instance, progress);
}

/// The world matrix of the plant a draw's instance @p _instance (i_data0) names, with the drawn submesh's node.
mat4 foliage_instance_matrix(vec4 _instance)
{
	return mul(foliage_plant_matrix(_instance), u_foliage_node);
}

/// Where the drawn submesh's node (u_foliage_node) places mesh vertex @p _vertex in the mesh's root space.
vec3 foliage_root_position(vec3 _vertex)
{
	return mul(u_foliage_node, vec4(_vertex, 1.0)).xyz;
}

/// How far up the drawn type's mesh (u_foliage_shape) the root-space position @p _root stands, as a share of the
/// mesh's height: 0 at its lowest point, 1 at its top.
float foliage_root_height_share(vec3 _root)
{
	return (_root.y - u_foliage_shape.x) * u_foliage_shape.y;
}

/// How far up the drawn type's mesh mesh vertex @p _vertex stands (foliage_root_height_share).
float foliage_height_share(vec3 _vertex)
{
	return foliage_root_height_share(foliage_root_position(_vertex));
}

/// The share of the light that reaches mesh vertex @p _vertex of a plant through the plants around it: all of it at the
/// top, falling off toward the base as through an even canopy, down to 1 - the type's Base Shade at the lowest point,
/// whose log2 u_foliage_params.w holds.
float foliage_base_light(vec3 _vertex)
{
	return exp2(u_foliage_params.w * (1.0 - saturate(foliage_height_share(_vertex))));
}

/// How far bodies bend the plant of instance @p _instance (i_data0.w, pack_foliage_interaction_bend): world x and z, each
/// -1 to 1; 0 for none.
vec2 foliage_instance_bend(vec4 _instance)
{
	float row = floor(_instance.w / float(FOLIAGE_INTERACTION_PACK_ROW) + 0.5);
	return vec2(_instance.w - row * float(FOLIAGE_INTERACTION_PACK_ROW), row) / float(FOLIAGE_INTERACTION_PACK_STEPS);
}

/// The wind's push at clock @p _clock, its gusts rolled @p _gusts, on the vertex at @p _position (an offset from the
/// view origin) that mesh vertex @p _vertex of plant @p _plant (foliage_plant_matrix) became, the plant bent by bodies
/// as @p _bend says (foliage_instance_bend), and @p _turn how they turned its stem at the vertex (foliage_wind_offset).
vec3 foliage_instance_wind_turned(mat4 _plant, vec3 _vertex, vec2 _bend, vec3 _position, float _clock, vec2 _gusts,
                                  out vec4 _turn)
{
	_turn = vec4_splat(0.0);
	// Still air, or a type that does not answer it, and no body bending it: nothing to work out.
	if(!foliage_wind_moves() && !(dot(_bend, _bend) > 0.0))
	{
		return vec3_splat(0.0);
	}
	vec3 base = mulWorldOffset(_plant, vec3_splat(0.0));
	vec3 up_axis = mul(_plant, vec4(0.0, 1.0, 0.0, 0.0)).xyz;
	float scale = length(up_axis);
	vec3 root = foliage_root_position(_vertex);
	float share = foliage_root_height_share(root);
	return foliage_wind_offset(base, viewOffsetToWorld(base), up_axis / max(scale, 0.000001), u_foliage_shape.z * scale, _position,
	                           share, root.xz, _bend, _clock, _gusts, _turn);
}

/// foliage_instance_wind_turned without the turn: for the passes that draw no surface.
vec3 foliage_instance_wind(mat4 _plant, vec3 _vertex, vec2 _bend, vec3 _position, float _clock, vec2 _gusts)
{
	vec4 turn;
	return foliage_instance_wind_turned(_plant, _vertex, _bend, _position, _clock, _gusts, turn);
}

/**
 * The vertex @p _wpos (an offset from the view origin) of mesh vertex @p _vertex of plant @p _plant pushed by the wind
 * at this frame's clock and bent by bodies as @p _bend says: what the G-buffer and the shadows draw. While the wind blows or a material animates a type's
 * shadow, a component's shadow is two draws (u_foliage_params.y, foliage_shadow_band): the plants moving near the camera (1),
 * pushed, and the others still (2); a plant the draw's band leaves out is moved out of the view. Band 0 (the G-buffer,
 * a shadow when nothing moves) pushes every plant. @p _turn is how bodies turned the plant's stem at the vertex, which
 * turns its normal and tangents (foliage_wind_offset).
 */
vec4 foliage_instance_place_turned(mat4 _plant, vec3 _vertex, vec2 _bend, vec4 _wpos, out vec4 _turn)
{
	_turn = vec4_splat(0.0);
	float band = u_foliage_params.y;
	if(band > 0.5)
	{
		bool sways = foliage_wind_sways_in_shadow(viewOffsetToWorld(mulWorldOffset(_plant, vec3_splat(0.0))), u_foliage_params.z);
		if(sways != (band < 1.5))
		{
			return vec4(1.0e9, 1.0e9, 1.0e9, 1.0);
		}
		if(band > 1.5)
		{
			return _wpos;
		}
	}
	return vec4(_wpos.xyz + foliage_instance_wind_turned(_plant, _vertex, _bend, _wpos.xyz, u_wind_field[0].w,
	                                                     u_wind_field[2].xy, _turn),
	            1.0);
}

/// foliage_instance_place_turned without the turn: for the passes that draw no surface.
vec4 foliage_instance_place(mat4 _plant, vec3 _vertex, vec2 _bend, vec4 _wpos)
{
	vec4 turn;
	return foliage_instance_place_turned(_plant, _vertex, _bend, _wpos, turn);
}

#endif // FOLIAGE_INSTANCE_SH_HEADER_GUARD
