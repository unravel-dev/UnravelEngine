#ifndef TERRAIN_SH_HEADER_GUARD
#define TERRAIN_SH_HEADER_GUARD

/*
 * The terrain's vertices (terrain_renderer.h): one grid patch drawn per quadtree node a view selects, its heights read
 * from the node's tile in the height atlas array. A vertex in the band where its level's reach ends moves toward the
 * grid of the next coarser level (geomorphing), so a node meets a coarser neighbour without a crack.
 *
 * Per instance:
 *   i_data0 = (world x and z of the node's first sample, the node's size in metres, the tile's layer in the array)
 *   i_data1 = (atlas texel of the node's first sample at its level, and at the next coarser level)
 *   i_data2 = (x and z of the node's first sample in its tile, in metres, 0, 0)
 *   i_data3 = the reach of the node's level at its corners (first x and z, last x and first z, first x and last z, last
 *             x and z), in metres of LOD distance, between which it runs bilinearly (terrain_reach_fields)
 * The height atlas stores each 16-bit height as two 8-bit channels, high byte first, read exactly with texelFetch.
 * It sits on stage 7, the skinning palette's, which no terrain draw needs.
 */

SAMPLER2DARRAY(s_terrain_heights, 7);

/// x = quads along a patch's edge, y = the world height of stored height 0, z = metres per stored step.
uniform vec4 u_terrain_params;
/// The share of a level's reach, from its far end, over which its vertices morph (TERRAIN_MORPH_SHARE).
#define TERRAIN_MORPH_SHARE 0.25
/// Where the LOD distances are measured from, so a shadow view draws what the camera sees: x and z the camera's in world
/// space, y its height above the highest ground near it (terrain_renderer::select).
uniform vec4 u_terrain_camera;

/// The world height of the atlas texel @p texel in layer @p layer.
float terrain_height_at(vec2 texel, float layer)
{
	vec4 stored = texelFetch(s_terrain_heights, ivec3(int(texel.x), int(texel.y), int(layer)), 0);
	float value = floor(stored.r * 255.0 + 0.5) * 256.0 + floor(stored.g * 255.0 + 0.5);
	return u_terrain_params.y + value * u_terrain_params.z;
}

struct TerrainVertex
{
	/// The vertex in world space.
	vec3 world;
	vec3 normal;
	/// Along x and z.
	vec3 tangent;
	vec3 bitangent;
	/// x and z within the tile, in metres.
	vec2 tile_position;
};

/// The height and slope of a level at @p position (in its samples from @p first_texel, x and z): the heights
/// interpolated between its four samples around it, and the slope from the samples on either side of the nearest one.
struct TerrainSample
{
	float height;
	vec2 slope;
};

TerrainSample terrain_sample_level(vec2 first_texel, vec2 position, float layer, float spacing)
{
	vec2 base = floor(position);
	vec2 weight = position - base;
	float h00 = terrain_height_at(first_texel + base, layer);
	float h10 = terrain_height_at(first_texel + base + vec2(1.0, 0.0), layer);
	float h01 = terrain_height_at(first_texel + base + vec2(0.0, 1.0), layer);
	float h11 = terrain_height_at(first_texel + base + vec2(1.0, 1.0), layer);
	vec2 nearest = floor(position + 0.5);
	float left = terrain_height_at(first_texel + nearest - vec2(1.0, 0.0), layer);
	float right = terrain_height_at(first_texel + nearest + vec2(1.0, 0.0), layer);
	float back = terrain_height_at(first_texel + nearest - vec2(0.0, 1.0), layer);
	float front = terrain_height_at(first_texel + nearest + vec2(0.0, 1.0), layer);
	TerrainSample result;
	result.height = mix(mix(h00, h10, weight.x), mix(h01, h11, weight.x), weight.y);
	result.slope = vec2(right - left, front - back) / (2.0 * spacing);
	return result;
}

/// The vertex at grid point @p grid (0 to the patch's quads, whole numbers) of the instance's node.
TerrainVertex terrain_vertex(vec2 grid, vec4 node, vec4 atlas, vec4 tile, vec4 reach)
{
	float patch_quads = u_terrain_params.x;
	float spacing = node.z / patch_quads;
	float layer = node.w;

	// How far the morph has gone, by the LOD distance of the vertex's own place (across the ground and up the camera's
	// height above it) and its level's reach there: both the same for the patches on both sides of an edge, however
	// tall the ground there.
	vec2 own_xz = node.xy + grid * spacing;
	float distance_to_camera = length(vec3(own_xz.x - u_terrain_camera.x, u_terrain_camera.y, own_xz.y - u_terrain_camera.z));
	vec2 across = grid / patch_quads;
	float level_reach = mix(mix(reach.x, reach.y, across.x), mix(reach.z, reach.w, across.x), across.y);
	float morph = saturate((distance_to_camera - (1.0 - TERRAIN_MORPH_SHARE) * level_reach) / max(TERRAIN_MORPH_SHARE * level_reach, 1.0e-4));

	// An odd grid point slides to the even one below it as the morph ends, and the surface blends into the next coarser
	// level's: a fully morphed patch is the coarser patch beside it, so the two meet without a crack, whatever
	// filtering made each level.
	vec2 morphed = grid - fract(grid * 0.5) * 2.0 * morph;
	TerrainSample fine = terrain_sample_level(atlas.xy, morphed, layer, spacing);
	TerrainSample coarse = terrain_sample_level(atlas.zw, morphed * 0.5, layer, spacing * 2.0);
	float height = mix(fine.height, coarse.height, morph);
	vec2 slope = mix(fine.slope, coarse.slope, morph);

	TerrainVertex v;
	v.world = vec3(node.x + morphed.x * spacing, height, node.y + morphed.y * spacing);
	v.normal = normalize(vec3(-slope.x, 1.0, -slope.y));
	v.tangent = normalize(vec3(1.0, slope.x, 0.0));
	v.bitangent = normalize(vec3(0.0, slope.y, 1.0));
	v.tile_position = tile.xy + morphed * spacing;
	return v;
}

#endif // TERRAIN_SH_HEADER_GUARD
