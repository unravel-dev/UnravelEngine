#ifndef FOLIAGE_CANOPY_SH_HEADER_GUARD
#define FOLIAGE_CANOPY_SH_HEADER_GUARD

/*
 * A plant's canopy: the ellipsoid its mesh's leaf cards fill (mesh::get_canopy_bounds, in the mesh's root space). The
 * light from the sky and the surroundings reaching a point inside it falls off from its surface inward as through an
 * even canopy, by its type's Canopy Occlusion (get_foliage_type_canopy): the plant's vertices pass the share on to its
 * pixels (deferred_geom/vs_deferred_geom.sh, v_lod_params.w), and its impostor works it out where its ray meets the
 * surface (fs_foliage_impostor.eshader): the same light, per vertex up close and per pixel far away.
 */

/// [0]: xyz the canopy's centre in the mesh's root space, w the log2 of the share of the ambient light its middle gets;
/// [1]: xyz one over its radii. All 0 for a type without Canopy Occlusion or a canopy: every point gets all the light.
uniform vec4 u_foliage_canopy[2];

/// The share of the ambient light that reaches mesh point @p _point (in the mesh's root space): all of it on and past
/// the canopy's surface, falling off exponentially with the depth toward its middle, where it is 2^u_foliage_canopy[0].w.
float foliage_canopy_light(vec3 _point)
{
	float depth = 1.0 - saturate(length((_point - u_foliage_canopy[0].xyz) * u_foliage_canopy[1].xyz));
	return exp2(u_foliage_canopy[0].w * depth);
}

#endif // FOLIAGE_CANOPY_SH_HEADER_GUARD
