#ifndef FOLIAGE_GROUND_SH_HEADER_GUARD
#define FOLIAGE_GROUND_SH_HEADER_GUARD

/*
 * The ground far plants take on (foliage_type::ground_blend), read by the "foliage" variant of the G-buffer shaders
 * (FOLIAGE_GROUND): the view's ground map, the scene's terrains drawn from above around the camera and packed side by
 * side (fs_foliage_ground_pack.eshader): the left half their base colour as sRGB bytes and occlusion, the right half
 * their normal's octahedron, roughness and coverage. A pixel of a plant reads the ground under it and moves its surface
 * toward it by the share its vertex shader worked out (v_lod_params.y), so the last plants of a thinning type match the
 * terrain beyond them.
 *
 * FOLIAGE_GROUND_STAGE is the stage the map binds at: the generated shader defines the first its own textures leave
 * free (material_graph_binding::foliage_ground_stage).
 */

/// The share of the map's side over which plants take on less of the ground toward its edge.
#define FOLIAGE_GROUND_EDGE 0.1

SAMPLER2D(s_foliage_ground, FOLIAGE_GROUND_STAGE);
/// Where an offset from the view origin (v_wpos) lies on the map: u = dot([0].xy, offset.xz) + [0].z, v likewise with
/// [1]; [0].w and [1].w are half a texel of the map's u and v (foliage_ground_map).
uniform vec4 u_foliage_ground[2];

/// The ground under a plant's pixel: its base colour (linear), occlusion, normal and roughness, and how much of it the
/// pixel takes on.
struct FoliageGround
{
	vec3 base_color;
	float ambient_occlusion;
	vec3 normal;
	float roughness;
	float share;
};

/// The ground under @p _wpos (an offset from the view origin), taken on by @p _share where the map covers a terrain:
/// less toward the map's edge (FOLIAGE_GROUND_EDGE), so plants reaching past it do not snap back to their own look,
/// and none where no terrain was drawn.
FoliageGround foliage_read_ground(vec3 _wpos, float _share)
{
	vec2 uv = vec2(dot(u_foliage_ground[0].xy, _wpos.xz) + u_foliage_ground[0].z, dot(u_foliage_ground[1].xy, _wpos.xz) + u_foliage_ground[1].z);
	vec2 from_centre = abs(uv - vec2_splat(0.5));
	float on_map = saturate((0.5 - max(from_centre.x, from_centre.y)) / FOLIAGE_GROUND_EDGE);
	// Half a texel in, so neither half of the map bleeds into the other.
	vec2 inner = clamp(uv, vec2(u_foliage_ground[0].w, u_foliage_ground[1].w), vec2(1.0 - u_foliage_ground[0].w, 1.0 - u_foliage_ground[1].w));
	vec4 color = texture2DLod(s_foliage_ground, vec2(inner.x * 0.5, inner.y), 0.0);
	vec4 surface = texture2DLod(s_foliage_ground, vec2(0.5 + inner.x * 0.5, inner.y), 0.0);
	FoliageGround ground;
	ground.base_color = srgb_to_linear(color.rgb);
	ground.ambient_occlusion = color.a;
	ground.normal = decodeNormalOctahedron(surface.xy);
	ground.roughness = surface.z;
	ground.share = saturate(_share) * surface.a * on_map;
	return ground;
}

#endif // FOLIAGE_GROUND_SH_HEADER_GUARD
