#ifndef __RT_TRIANGLE_SURFACE_SH__
#define __RT_TRIANGLE_SURFACE_SH__

/*
 * The surface at a hit of RT_BACKEND_TRIANGLES (tracing/rt_world_triangles.sh, included before), as the G-buffer's vertex
 * shader would have handed it to a material (vs_deferred_geom.sh): each corner's normal, tangent and bitangent turned into
 * world space and normalized, then the three weighted by the hit's barycentrics, as the rasterizer interpolates them.
 */

#include "packed_color.sh"
#include "shaderlib.sh"

struct rt_triangle_surface
{
	vec3 position;
	/// The normal of the triangle's winding (rt_triangle_normal), whichever side the ray met.
	vec3 geometric_normal;
	/// Interpolated, not normalized: the material's main normalizes them, as it does its varyings.
	vec3 normal;
	vec3 tangent;
	vec3 bitangent;
	vec2 uv0;
	vec2 uv1;
	vec4 color;
	/// Its instance's object to world matrix.
	rt_matrix_rows object_to_world;
};

/// The unit vector of an octahedral word (traced_mesh.cpp's encode_octahedral): two 16-bit signed components.
vec3 rt_decode_octahedral(uint word)
{
	vec2 p = vec2(float(int(word << 16u) >> 16), float(int(word) >> 16)) * (1.0 / 32767.0);
	p = clamp(p, vec2_splat(-1.0), vec2_splat(1.0));
	vec3 v = vec3(p, 1.0 - abs(p.x) - abs(p.y));
	if(v.z < 0.0)
	{
		v.xy = octahedronWrap(v.xy);
	}
	return normalize(v);
}

/// The surface at @p barycentrics (the weights of the second and the third corner) of triangle @p primitive of instance
/// @p instance.
rt_triangle_surface rt_load_triangle_surface(uint instance, uint primitive, vec2 barycentrics)
{
	rt_triangle_sections sections = rt_load_triangle_sections();
	uint instance_row = rt_instance_row(sections, instance);
	uvec3 corners = rt_load_triangle_vertices(primitive, rt_load_instance_submesh(instance_row).first_vertex);
	vec3 weights = vec3(1.0 - barycentrics.x - barycentrics.y, barycentrics.x, barycentrics.y);
	rt_matrix_rows object_to_world = rt_load_object_to_world(instance_row);
	rt_matrix_rows world_to_object = rt_load_world_to_object(instance_row);
	rt_triangle_surface surface;
	surface.object_to_world = object_to_world;
	surface.normal = vec3_splat(0.0);
	surface.tangent = vec3_splat(0.0);
	surface.bitangent = vec3_splat(0.0);
	surface.uv0 = vec2_splat(0.0);
	surface.uv1 = vec2_splat(0.0);
	surface.color = vec4_splat(0.0);
	vec3 positions[3];
	UNROLL
	for(uint i = 0u; i < 3u; ++i)
	{
		uint row = rt_vertex_row(sections, i == 0u ? corners.x : (i == 1u ? corners.y : corners.z));
		float weight = i == 0u ? weights.x : (i == 1u ? weights.y : weights.z);
		// The position and the normal; the tangent, the bitangent and the first uv; the second uv and the colour.
		uvec4 row0 = b_rt_vertices[row];
		uvec4 row1 = b_rt_vertices[row + 1u];
		uvec4 row2 = b_rt_vertices[row + 2u];
		positions[i] = uintBitsToFloat(row0.xyz);
		surface.normal += normalize(rt_transform_normal(world_to_object, rt_decode_octahedral(row0.w))) * weight;
		surface.tangent += normalize(rt_transform_vector(object_to_world, rt_decode_octahedral(row1.x))) * weight;
		surface.bitangent += normalize(rt_transform_vector(object_to_world, rt_decode_octahedral(row1.y))) * weight;
		surface.uv0 += uintBitsToFloat(row1.zw) * weight;
		surface.uv1 += uintBitsToFloat(row2.xy) * weight;
		surface.color += unpackColorRGBA8(row2.z) * weight;
	}
	surface.position = rt_transform_point(object_to_world, positions[0] * weights.x + positions[1] * weights.y +
	                                                           positions[2] * weights.z);
	surface.geometric_normal = rt_triangle_normal(world_to_object, positions[0], positions[1], positions[2]);
	return surface;
}

#endif // __RT_TRIANGLE_SURFACE_SH__
