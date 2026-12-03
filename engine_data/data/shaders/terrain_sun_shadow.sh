#ifndef __TERRAIN_SUN_SHADOW_SH__
#define __TERRAIN_SUN_SHADOW_SH__

/*
 * The terrains' shadow from the sun (terrain/fs_terrain_sun_shadow.eshader builds the map, terrain_sun_shadow.h holds
 * its frame): per texel over the terrains that cast shadows, S, the height above the map's base below which they hide
 * the sun, and L, how far toward the sun the ground that sets S lies. A point lit by the terrains is above S, whatever
 * it is: ground, a plant's crown, a rock or water. The includer declares s_terrain_sun_shadow (sampler2D).
 */

/// [0], [1] = the map's u and v of a world point: dot(xy, world xz) + z, and in w the u and v past which no pass wrote
///            (0 without a map).
/// [2] = (the world height of shadow height 0, the soft edge's width per metre of L, its least width, a height bias).
uniform vec4 u_terrain_sun_shadow[3];

/// The shadow height of a texel nothing shadows lies below this (TERRAIN_SUN_SHADOW_KNOWN).
#define TERRAIN_SUN_SHADOW_KNOWN -30000.0

/// The map's coordinates of @p world_position.
vec2 GetTerrainSunShadowUv(vec3 world_position)
{
	return vec2(dot(u_terrain_sun_shadow[0].xy, world_position.xz) + u_terrain_sun_shadow[0].z,
				dot(u_terrain_sun_shadow[1].xy, world_position.xz) + u_terrain_sun_shadow[1].z);
}

/// Whether there is a map and it holds @p world_position: where its passes wrote.
bool IsOnTerrainSunShadow(vec3 world_position)
{
	vec2 uv = GetTerrainSunShadowUv(world_position);
	vec2 written = vec2(u_terrain_sun_shadow[0].w, u_terrain_sun_shadow[1].w);
	return written.x > 0.0 && uv.x >= 0.0 && uv.y >= 0.0 && uv.x <= written.x && uv.y <= written.y;
}

/// How much of the sun the terrains leave @p world_position, from 0 (in their shadow) to 1, in one read of the map:
/// x counting ground at any distance toward the sun, y only ground at least @p min_occluder_distance metres away
/// (nearer ground left to another shadow). The edge softens as the sun's disc does over the distance to the ground
/// that casts it. Off the map, and without one, 1.
vec2 TerrainSunShadowSplit(vec3 world_position, float min_occluder_distance)
{
	vec2 visibility = vec2_splat(1.0);
	if(IsOnTerrainSunShadow(world_position))
	{
		// The map has one level: read at it, as a compute shader must. Within half a texel of a ray that meets no
		// terrain (beside the casters' box), the filter mixes in its TERRAIN_SUN_SHADOW_NONE and the point reads lit.
		vec2 shadow = texture2DLod(s_terrain_sun_shadow, GetTerrainSunShadowUv(world_position), 0.0).xy;
		if(shadow.x >= TERRAIN_SUN_SHADOW_KNOWN)
		{
			vec4 params = u_terrain_sun_shadow[2];
			float width = max(shadow.y * params.y, params.z);
			float lit = saturate(0.5 + (world_position.y - params.x - shadow.x + params.w) / width);
			visibility = vec2(lit, shadow.y >= min_occluder_distance ? lit : 1.0);
		}
	}
	return visibility;
}

/// TerrainSunShadowSplit's y: how much of the sun the terrains at least @p min_occluder_distance metres toward it
/// leave @p world_position.
float TerrainSunShadow(vec3 world_position, float min_occluder_distance)
{
	return TerrainSunShadowSplit(world_position, min_occluder_distance).y;
}

/// How far across the ground toward the sun a cascade of the sun's holds the casters of a receiver at
/// @p cascade_depth in it, the least occluder distance its reader passes the map. A cascade's depth is 0.5 at its
/// light-side plane (shadowmap_generator's bias matrix) and grows by @p depth_per_metre a metre along the light; its
/// casters are kept up to @p shadow_distance along it. The map measures across the ground (@p to_sun's xz).
float GetTerrainSunShadowCascadeReach(float cascade_depth, float depth_per_metre, float shadow_distance, vec3 to_sun)
{
	return min(max(cascade_depth - 0.5, 0.0) / depth_per_metre, shadow_distance) * length(to_sun.xz);
}

#endif // __TERRAIN_SUN_SHADOW_SH__
