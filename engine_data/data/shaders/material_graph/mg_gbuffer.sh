#ifndef MG_GBUFFER_SH_HEADER_GUARD
#define MG_GBUFFER_SH_HEADER_GUARD

/*
 * A graph's surface in the G-buffer's encoding: what the G-buffer's main (fs_material_graph_gbuffer.sh) and the path
 * tracer's hits (fs_material_graph_path_hit.sh) write of the surface evaluate_material gave. The generated shader's
 * defines decide it:
 *   MATERIAL_UNLIT              the surface shows its Emissive alone: written as a black surface that reflects
 *                               nothing (Metallic 1 makes F0 0, which the shading's micro-occlusion term turns into no
 *                               specular; AO 0 takes the indirect light) and glows with its Emissive
 *   MATERIAL_SPECULAR_WORKFLOW  the surface is diffuse, specular and glossiness, converted to the G-buffer's base
 *                               color, metallic and roughness (mg_specular_to_metallic)
 *   MATERIAL_FOLIAGE            the surface lights by the Foliage shading model (thin transmission, wrapped diffuse,
 *                               occluded highlights): marked in the subsurface attachment's alpha (EncodeGBuffer)
 */

/**
 * Whether a surface that covers the share @p alpha (0 to 1) of its pixels leaves out the pixel whose dither is
 * @p dither: the dither's values spread evenly over 0 to 1, so the pixels drawn are the share @p alpha, alpha 1 all of
 * them and alpha 0 none.
 */
bool mg_is_dithered_out(float alpha, float dither)
{
	return alpha <= dither;
}

/**
 * Whether the surface @p s leaves out the pixel, or the path hit, whose dither (0 to 1) is @p dither: a Dithered
 * surface draws the share of its pixels its Opacity gives (mg_is_dithered_out), a masked one
 * (MATERIAL_OPACITY_MASK) leaves out where its Opacity Mask falls below its clip, the values close to the clip spread
 * over the dither.
 */
bool mg_is_alpha_clipped(MaterialSurface s, float dither)
{
#if MATERIAL_DITHERED
	return mg_is_dithered_out(s.opacity_mask, dither);
#elif MATERIAL_OPACITY_MASK
	return s.opacity_mask + 0.01 + (dither * (1.0 - s.opacity_mask_clip)) < 1.0;
#else
	return false;
#endif
}

/// The G-buffer's data of the surface @p s, whose normal is in the tangent space of the unit @p tangent, @p bitangent
/// and @p vertex_normal.
GBufferData mg_surface_gbuffer(MaterialSurface s, vec3 tangent, vec3 bitangent, vec3 vertex_normal)
{
#if MATERIAL_UNLIT
	s.base_color = vec3_splat(0.0);
	s.metallic = 1.0;
	s.roughness = 1.0;
	s.ambient_occlusion = 0.0;
	s.subsurface_color = vec3_splat(0.0);
	s.subsurface_opacity = 0.0;
	s.normal = vec3(0.0, 0.0, 1.0);
#elif MATERIAL_SPECULAR_WORKFLOW
	mg_specular_to_metallic(s.base_color, s.specular, s.glossiness, s.base_color, s.metallic, s.roughness);
#endif

	mat3 tangent_to_world_space = constructTangentToWorldSpaceMatrix(tangent, bitangent, vertex_normal);

	// Not named "buffer": that is a reserved word in GLSL 4.30, the OpenGL shader baseline.
	GBufferData gbuffer;
	gbuffer.base_color = s.base_color;
	gbuffer.ambient_occlusion = saturate(s.ambient_occlusion);
	gbuffer.world_normal = normalize(mul(tangent_to_world_space, normalize(s.normal)).xyz);
	gbuffer.roughness = saturate(s.roughness);
	gbuffer.emissive_color = max(s.emissive, vec3_splat(0.0));
	gbuffer.metallic = saturate(s.metallic);
	gbuffer.subsurface_color = saturate(s.subsurface_color);
	gbuffer.subsurface_opacity = saturate(s.subsurface_opacity);
#if MATERIAL_FOLIAGE
	gbuffer.foliage = 1.0;
#else
	gbuffer.foliage = 0.0;
#endif
	return gbuffer;
}

/// Writes @p _gbuffer, encoded, to the four targets of the G-buffer. A macro: only main() writes the outputs.
#define mg_write_gbuffer(_gbuffer)                                                                                     \
	{                                                                                                                  \
		vec4 mg_encoded[4];                                                                                            \
		EncodeGBuffer(_gbuffer, mg_encoded);                                                                           \
		gl_FragData[0] = mg_encoded[0];                                                                                \
		gl_FragData[1] = mg_encoded[1];                                                                                \
		gl_FragData[2] = mg_encoded[2];                                                                                \
		gl_FragData[3] = mg_encoded[3];                                                                                \
	}

#endif // MG_GBUFFER_SH_HEADER_GUARD
