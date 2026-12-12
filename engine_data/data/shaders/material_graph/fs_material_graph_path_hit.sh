#ifndef FS_MATERIAL_GRAPH_PATH_HIT_SH_HEADER_GUARD
#define FS_MATERIAL_GRAPH_PATH_HIT_SH_HEADER_GUARD

/*
 * main() of a material graph's path hit shader (material_graph_compile_options::is_path_hit): the surface at one hit of
 * the editor's path tracer, evaluated by the graph from the hit's record (mg_path_hit.sh) and written in the G-buffer's
 * encoding (mg_gbuffer.sh), as fs_material_graph_gbuffer.sh writes a pixel's. A pixel of the target is a hit; the
 * tracer draws each material over the range of its own hits.
 *
 * What a raster pixel has and a hit has not: screen derivatives (material_graph.sh: texture reads take the top mip,
 * the derivative nodes read 0) and a vertex stage (Vertex Interpolators compute their input at the hit). The surface
 * is whole of distance and LOD dithers, of Fade and of Camera Fade Distance. Nothing is discarded: the emissive
 * target's alpha, which the G-buffer's encoding leaves 0, holds how much of the surface is there, which the tracer
 * reads as the share of paths and shadow rays it stops. A surface of the translucency pass writes its Opacity there; any
 * other writes 0 where its Opacity Mask, a Dithered surface's alpha (mg_is_alpha_clipped, by the record's dither) or a
 * Discard node leaves the hit out, 1 elsewhere.
 */

#include "../bgfx_compute.sh"
#include "mg_path_hit.sh"
#include "mg_gbuffer.sh"

BUFFER_RO(b_mg_path_hits, uint, MG_PATH_HIT_STAGE);

void main()
{
	uint place = mg_path_hit_index(gl_FragCoord.xy);
	vec3 view_direction = MG_LOAD_RECORD_VEC3(b_mg_path_hits, place, MG_PATH_HIT_VIEW);
	vec3 face_normal = MG_LOAD_RECORD_VEC3(b_mg_path_hits, place, MG_PATH_HIT_FACE_NORMAL);
	vec3 hit_normal = MG_LOAD_RECORD_VEC3(b_mg_path_hits, place, MG_PATH_HIT_NORMAL);
	vec3 vertex_normal = normalize(mg_facing_vertex_normal_of_face(face_normal, hit_normal, view_direction));
	vec3 tangent = MG_LOAD_RECORD_VEC3(b_mg_path_hits, place, MG_PATH_HIT_TANGENT);
	vec3 bitangent = MG_LOAD_RECORD_VEC3(b_mg_path_hits, place, MG_PATH_HIT_BITANGENT);
	vec4 object0 = MG_LOAD_RECORD_VEC4(b_mg_path_hits, place, MG_PATH_HIT_OBJECT);
	vec4 object1 = MG_LOAD_RECORD_VEC4(b_mg_path_hits, place, MG_PATH_HIT_OBJECT + 4u);
	vec4 object2 = MG_LOAD_RECORD_VEC4(b_mg_path_hits, place, MG_PATH_HIT_OBJECT + 8u);

	MaterialInputs i;
	i.uv0 = MG_LOAD_RECORD_VEC2(b_mg_path_hits, place, MG_PATH_HIT_UV0);
	i.uv1 = MG_LOAD_RECORD_VEC2(b_mg_path_hits, place, MG_PATH_HIT_UV1);
	i.color0 = mg_unpack_color(b_mg_path_hits[MG_PATH_HIT_AT(place, MG_PATH_HIT_COLOR)]);
	i.world_position = MG_LOAD_RECORD_VEC3(b_mg_path_hits, place, MG_PATH_HIT_POSITION);
	i.vertex_normal = vertex_normal;
	i.tangent = tangent;
	i.bitangent = bitangent;
	i.two_sided_sign = mg_two_sided_sign_of_face(face_normal, hit_normal, view_direction);
	i.view_direction = view_direction;
	i.camera_position = u_camera_wpos.xyz;
	i.camera_direction = mg_camera_direction();
	i.screen_uv = MG_LOAD_RECORD_VEC2(b_mg_path_hits, place, MG_PATH_HIT_SCREEN_UV);
	i.time = u_material_time.x;
	i.mip_bias = 0.0;
	mg_set_domain_input_defaults(i);
	mg_set_object_inputs_packed(i, object0, object1, object2);

	MaterialSurface s = mg_default_surface();
	evaluate_material(i, s);

	GBufferData gbuffer = mg_surface_gbuffer(s, tangent, bitangent, vertex_normal);
	vec4 encoded[4];
	EncodeGBuffer(gbuffer, encoded);
#if MATERIAL_FORWARD
	encoded[2].w = saturate(s.opacity_mask);
#else
	float dither = uintBitsToFloat(b_mg_path_hits[MG_PATH_HIT_AT(place, MG_PATH_HIT_DITHER)]);
	encoded[2].w = mg_is_alpha_clipped(s, dither) ? 0.0 : 1.0;
#endif
	gl_FragData[0] = encoded[0];
	gl_FragData[1] = encoded[1];
	gl_FragData[2] = encoded[2];
	gl_FragData[3] = encoded[3];
}

#endif // FS_MATERIAL_GRAPH_PATH_HIT_SH_HEADER_GUARD
