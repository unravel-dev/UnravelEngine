#ifndef MG_TERRAIN_SH_HEADER_GUARD
#define MG_TERRAIN_SH_HEADER_GUARD

/*
 * The terrain's nodes:
 *   - Terrain Layers (mg_terrain_layers): the surface a terrain's painted layers give it. Only a terrain draws a graph
 *     using it (terrain_renderer.h), with its control map and layer arrays bound (MATERIAL_TERRAIN_LAYERS).
 *   - Terrain Layer Weight (mg_terrain_layer_weight) and Terrain Coordinates (mg_terrain_coordinates): how much of one
 *     layer is painted at the pixel and where on the terrain it lies, for a terrain's own textures and effects. Graphs
 *     using them are terrain materials as Terrain Layers makes them.
 *   - Terrain Surface (mg_terrain_surface_at) and Height Above Terrain (mg_height_above_terrain): the same surface and
 *     the ground's height under a mesh's pixel, so a rock placed on the terrain blends into it. The pipeline binds a
 *     terrain's first page for a mesh drawing them (terrain_renderer::bind_blend, MATERIAL_TERRAIN_BLEND).
 * The shaders of previews, translucent surfaces and particles have neither define: the nodes read the default surface
 * and no ground.
 *
 * The control map holds one texel per height sample of each tile, a layer of the array per tile of the drawn page:
 *   r = the base layer, g = the overlay layer (0 to 31, over 255), b = how far the overlay covers the base.
 * The layer arrays hold each layer's color (alpha: its height, for the height blend) and its normal map, one array
 * layer per terrain layer.
 *
 * A terrain's pixel finds its tile from its world position and its texture coordinates, which the terrain's vertex
 * shader sets to the place in the tile (vs_terrain.eshader): the two differ by the tile's corner. A mesh's pixel finds
 * it from its world position alone.
 *
 * The layers' textures lie on the ground as seen from above. A steep slope takes them from the side instead, so they
 * do not stretch down it: of the three axes the two the surface faces most are read and blended (biplanar mapping), the
 * second one only where it counts, which a slope under about 35 degrees never needs.
 *
 * Each layer may turn its textures (Rotation), hide their repeat (Break Up Tiling: two reads at offsets that change
 * across the ground, blended) and repeat over more metres far from the camera (Far Size, blended in by distance). A
 * layer that uses none reads once.
 */

/// What Height Above Terrain reads where no terrain is under the pixel: far above any blend.
#define MG_NO_TERRAIN_HEIGHT 10000.0

// Pixel stage only: the nodes are pixel-only, and the projection reads derivatives. A graph's vertex shader takes the
// stubs at the end of each section.
#if (MATERIAL_TERRAIN_LAYERS || MATERIAL_TERRAIN_BLEND) && BGFX_SHADER_TYPE_FRAGMENT

/// The terrain layers' textures: the stages above the 12 a graph reading them keeps (MATERIAL_GRAPH_MAX_TERRAIN_TEXTURES).
SAMPLER2DARRAY(s_terrain_control, 13);
SAMPLER2DARRAY(s_terrain_albedo, 14);
SAMPLER2DARRAY(s_terrain_normal, 15);

/// xy = the world x and z of the terrain's first sample, z = a tile's size in metres, w = samples per metre.
uniform vec4 u_terrain_layout;
/// x = tiles along x, y = quads along a tile's edge, z = the first tile of the drawn page, w = where the normal
/// arrays keep their vector (as u_mg_normal_channels: 0 xyz, 1 xy, 2 x in red and y in alpha).
uniform vec4 u_terrain_tiles;
/// Two entries a layer (make_terrain_layer_params): x = repeats per metre, y = roughness, z = normal strength, w = 1 to
/// break up tiling; then x, y = the cosine and sine of its rotation, z = far repeats per metre (0: none), w = the
/// distance far size has taken over at.
uniform vec4 u_terrain_layer_params[64];

/// A read of a 2D array with the derivatives given, which bgfx's shader header does not offer: the side projection reads
/// in a branch, where the hardware's own derivatives are not defined.
#if !BGFX_SHADER_LANGUAGE_GLSL
vec4 mg_terrain_texture_grad(BgfxSampler2DArray _sampler, vec3 _coord, vec2 _dx, vec2 _dy)
{
	return _sampler.m_texture.SampleGrad(_sampler.m_sampler, _coord, _dx, _dy);
}
#else
#define mg_terrain_texture_grad(_sampler, _coord, _dx, _dy) textureGrad(_sampler, _coord, _dx, _dy)
#endif

/// The cosine of the slope past which an axis takes part in the projection: the largest axis of a unit vector is
/// never less, so an axis weighs from 0 there to 1 when the surface faces along it.
#define MG_TERRAIN_AXIS_START 0.57735

/// One layer's surface: its color (alpha: its height) and normal in the surface's tangent space.
struct TerrainLayerSample
{
	vec4 color;
	vec3 normal;
	float roughness;
};

/// How a pixel's layers are projected, worked out once per pixel and outside every branch (the reads take their mips
/// from these derivatives): its world position and that position's screen derivatives, its tangent space, the axis
/// the surface faces most and the next one (0 x, 1 y, 2 z), and their weights. The terrain's own tangent space follows
/// the projection from above (top_is_tangent_space 1); a mesh's does not.
struct TerrainProjection
{
	vec3 position;
	float distance;
	vec3 dx;
	vec3 dy;
	vec3 normal;
	vec3 tangent;
	vec3 bitangent;
	int major;
	int median;
	vec2 weight;
	float top_is_tangent_space;
};

/// The component of @p v along axis @p axis.
float mg_terrain_axis_of(vec3 v, int axis)
{
	return axis == 0 ? v.x : (axis == 1 ? v.y : v.z);
}

/// @p v projected onto the plane across axis @p axis: from above (x, z), from the side (z, y) or (x, y).
vec2 mg_terrain_plane_of(vec3 v, int axis)
{
	return axis == 0 ? v.zy : (axis == 1 ? v.xz : v.xy);
}

/// The projection of pixel @p i: with @p side_projection off every layer lies on it from above.
TerrainProjection mg_terrain_projection(MaterialInputs i, float side_projection, float top_is_tangent_space)
{
	TerrainProjection p;
	p.position = i.world_position;
	p.distance = length(i.world_position - i.camera_position);
	// The reads' derivatives, scaled as every graph texture read is biased (TAA's negative bias sharpens).
	float scale = exp2(i.mip_bias);
	p.dx = dFdx(i.world_position) * scale;
	p.dy = dFdy(i.world_position) * scale;
	p.normal = i.vertex_normal;
	p.tangent = i.tangent;
	p.bitangent = i.bitangent;
	p.major = 1;
	p.median = 0;
	p.weight = vec2(1.0, 0.0);
	p.top_is_tangent_space = top_is_tangent_space;
	if(side_projection > 0.5)
	{
		vec3 n = abs(i.vertex_normal);
		p.major = (n.x > n.y && n.x > n.z) ? 0 : (n.y > n.z ? 1 : 2);
		int first = p.major == 0 ? 1 : 0;
		int second = p.major == 2 ? 1 : 2;
		p.median = mg_terrain_axis_of(n, first) >= mg_terrain_axis_of(n, second) ? first : second;
		vec2 facing = vec2(mg_terrain_axis_of(n, p.major), mg_terrain_axis_of(n, p.median));
		p.weight = saturate((facing - MG_TERRAIN_AXIS_START) / (1.0 - MG_TERRAIN_AXIS_START));
	}
	return p;
}

/// A layer's two textures as read: its color and its normal map's texel.
struct TerrainTexels
{
	vec4 color;
	vec4 normal;
};

/// A hash of @p p, 0 to 1.
float mg_terrain_hash(vec2 p)
{
	vec3 p3 = fract(vec3(p.x, p.y, p.x) * 0.1031);
	p3 += dot(p3, p3.yzx + 33.33);
	return fract((p3.x + p3.y) * p3.z);
}

/// Smooth value noise at @p p, 0 to 1.
float mg_terrain_value_noise(vec2 p)
{
	vec2 cell = floor(p);
	vec2 f = p - cell;
	f = f * f * (3.0 - 2.0 * f);
	float a = mg_terrain_hash(cell);
	float b = mg_terrain_hash(cell + vec2(1.0, 0.0));
	float c = mg_terrain_hash(cell + vec2(0.0, 1.0));
	float d = mg_terrain_hash(cell + vec2(1.0, 1.0));
	return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

/// Layer @p layer's textures at @p uv. Breaking up the tiling reads them twice, at offsets that change across the
/// ground with a slow noise, and blends the two where their colors agree most, so no seam shows.
TerrainTexels mg_terrain_fetch(float layer, vec2 uv, vec2 dx, vec2 dy, float break_up)
{
	TerrainTexels texels;
	if(break_up < 0.5)
	{
		vec3 uvw = vec3(uv, layer);
		texels.color = mg_terrain_texture_grad(s_terrain_albedo, uvw, dx, dy);
		texels.normal = mg_terrain_texture_grad(s_terrain_normal, uvw, dx, dy);
	}
	else
	{
		// A new offset every two or three repeats: slower, whole runs of repeats line up again.
		float variant = mg_terrain_value_noise(uv * 0.35) * 8.0;
		float first = floor(variant);
		float f = variant - first;
		vec3 uvw_a = vec3(uv + sin(vec2(3.0, 7.0) * first), layer);
		vec3 uvw_b = vec3(uv + sin(vec2(3.0, 7.0) * (first + 1.0)), layer);
		vec4 color_a = mg_terrain_texture_grad(s_terrain_albedo, uvw_a, dx, dy);
		vec4 color_b = mg_terrain_texture_grad(s_terrain_albedo, uvw_b, dx, dy);
		// The colors shift the blend by at most its margin, so it still ends at each read where the offsets change.
		float t = smoothstep(0.2, 0.8, f - clamp(0.1 * dot(color_a.rgb - color_b.rgb, vec3_splat(1.0)), -0.2, 0.2));
		texels.color = mix(color_a, color_b, t);
		texels.normal = mix(mg_terrain_texture_grad(s_terrain_normal, uvw_a, dx, dy),
							mg_terrain_texture_grad(s_terrain_normal, uvw_b, dx, dy), t);
	}
	return texels;
}

/// @p v turned by the angle whose cosine and sine are @p turn.
vec2 mg_terrain_turn(vec2 v, vec2 turn)
{
	return vec2(turn.x * v.x - turn.y * v.y, turn.y * v.x + turn.x * v.y);
}

/// Layer @p layer's textures across the plane coordinates @p plane (with their screen derivatives), turned by the
/// layer's rotation (@p turn: its cosine and sine) and repeated @p repeats times a metre.
TerrainTexels mg_terrain_fetch_repeat(float layer, vec2 plane, vec2 dx, vec2 dy, vec2 turn, float repeats, float break_up)
{
	return mg_terrain_fetch(layer, mg_terrain_turn(plane, turn) * repeats, mg_terrain_turn(dx, turn) * repeats,
							mg_terrain_turn(dy, turn) * repeats, break_up);
}

/// Layer @p layer's color and normal map read across axis @p axis, its normal in the surface's tangent space.
TerrainLayerSample mg_terrain_layer_read(float layer, vec4 params, vec4 tiling, TerrainProjection p, int axis)
{
	vec2 plane = mg_terrain_plane_of(p.position, axis);
	vec2 plane_dx = mg_terrain_plane_of(p.dx, axis);
	vec2 plane_dy = mg_terrain_plane_of(p.dy, axis);
	// Far from the camera a layer with a Far Size repeats over more metres: the two read only where they blend.
	float far_share = tiling.z > 0.0 ? smoothstep(tiling.w * 0.5, tiling.w, p.distance) : 0.0;
	TerrainTexels texels;
	texels.color = vec4_splat(0.0);
	texels.normal = vec4_splat(0.5);
	if(far_share < 1.0)
	{
		texels = mg_terrain_fetch_repeat(layer, plane, plane_dx, plane_dy, tiling.xy, params.x, params.w);
	}
	if(far_share > 0.0)
	{
		TerrainTexels distant = mg_terrain_fetch_repeat(layer, plane, plane_dx, plane_dy, tiling.xy, tiling.z, params.w);
		texels.color = mix(texels.color, distant.color, far_share);
		texels.normal = mix(texels.normal, distant.normal, far_share);
	}
	TerrainLayerSample result;
	result.color = texels.color;
	vec4 texel = texels.normal;
	vec3 normal = vec3(u_terrain_tiles.w > 1.5 ? texel.ra : texel.rg, texel.b) * 2.0 - 1.0;
#if NORMAL_MAP_Y_UP
	normal.y = -normal.y;
#endif
	normal.xy *= params.z;
	if(u_terrain_tiles.w > 0.5)
	{
		normal.z = sqrt(max(0.0, 1.0 - dot(normal.xy, normal.xy)));
	}
	// The map's axes are turned with the layer: back onto the plane's.
	normal.xy = mg_terrain_turn(normal.xy, vec2(tiling.x, -tiling.y));
	normal = normalize(normal);
	// The map's axes are those of the plane it is projected on, facing out along the axis on the side the surface
	// faces: into the world, then into the surface's tangent space. The terrain's own tangent space is the plane from
	// above (x and z, vs_terrain.eshader), which reads the map as it is.
	if(axis != 1 || p.top_is_tangent_space < 0.5)
	{
		vec3 u = axis == 0 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
		vec3 v = axis == 1 ? vec3(0.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0);
		vec3 w = (axis == 0 ? vec3(1.0, 0.0, 0.0) : (axis == 1 ? vec3(0.0, 1.0, 0.0) : vec3(0.0, 0.0, 1.0))) *
				 (mg_terrain_axis_of(p.normal, axis) < 0.0 ? -1.0 : 1.0);
		vec3 world = u * normal.x + v * normal.y + w * normal.z;
		normal = normalize(vec3(dot(world, p.tangent), dot(world, p.bitangent), dot(world, p.normal)));
	}
	result.normal = normal;
	result.roughness = params.y;
	return result;
}

/// One layer's surface at the pixel: read across the axis it faces most, blended with the next where that one counts.
TerrainLayerSample mg_terrain_layer_sample(float layer, TerrainProjection p)
{
	vec4 params = u_terrain_layer_params[int(layer) * 2];
	vec4 tiling = u_terrain_layer_params[int(layer) * 2 + 1];
	TerrainLayerSample result = mg_terrain_layer_read(layer, params, tiling, p, p.major);
	if(p.weight.y > 0.0)
	{
		TerrainLayerSample side = mg_terrain_layer_read(layer, params, tiling, p, p.median);
		float t = p.weight.y / max(p.weight.x + p.weight.y, 0.0001);
		result.color = mix(result.color, side.color, t);
		result.normal = normalize(mix(result.normal, side.normal, t));
	}
	return result;
}

/// The surface of one control texel: its base and overlay layers blended by its blend and their heights. A smaller
/// @p height_blend shows more of the higher layer at the edge. Both layers are read whatever the blend.
TerrainLayerSample mg_terrain_control_sample(vec4 control, TerrainProjection p, float height_blend)
{
	float base_layer = floor(control.r * 255.0 + 0.5);
	float overlay_layer = floor(control.g * 255.0 + 0.5);
	float blend = control.b;
	TerrainLayerSample base = mg_terrain_layer_sample(base_layer, p);
	TerrainLayerSample overlay = mg_terrain_layer_sample(overlay_layer, p);
	// The height blend: each layer's height plus its share; what lies within the blend depth of the highest shows.
	float depth = max(height_blend, 0.001);
	float a = base.color.a + (1.0 - blend);
	float b = overlay.color.a + blend;
	float top = max(a, b) - depth;
	float wa = max(a - top, 0.0);
	float wb = max(b - top, 0.0);
	float t = blend > 0.0 ? wb / max(wa + wb, 0.0001) : 0.0;
	TerrainLayerSample result;
	result.color = mix(base.color, overlay.color, t);
	result.normal = mix(base.normal, overlay.normal, t);
	result.roughness = mix(base.roughness, overlay.roughness, t);
	return result;
}

/// The terrain's surface at @p tile_uv (metres into the tile) of the tile in layer @p layer of the bound control page:
/// the four control texels around it, blended by its place between them.
MaterialSurface mg_terrain_surface(vec2 tile_uv, float layer, TerrainProjection projection, float height_blend)
{
	float last = u_terrain_tiles.y - 1.0;
	vec2 position = tile_uv * u_terrain_layout.w;
	vec2 cell = clamp(floor(position), vec2_splat(0.0), vec2_splat(last));
	vec2 weight = saturate(position - cell);
	vec4 color = vec4_splat(0.0);
	vec3 normal = vec3_splat(0.0);
	float roughness = 0.0;
	for(int corner = 0; corner < 4; ++corner)
	{
		vec2 offset = vec2(float(corner - (corner / 2) * 2), float(corner / 2));
		vec2 share = mix(vec2_splat(1.0) - weight, weight, offset);
		ivec3 texel = ivec3(int(cell.x + offset.x), int(cell.y + offset.y), int(layer));
		TerrainLayerSample corner_surface = mg_terrain_control_sample(texelFetch(s_terrain_control, texel, 0), projection, height_blend);
		float w = share.x * share.y;
		color += corner_surface.color * w;
		normal += corner_surface.normal * w;
		roughness += corner_surface.roughness * w;
	}

	MaterialSurface s = mg_default_surface();
	s.base_color = color.rgb;
	s.normal = normalize(normal);
	s.roughness = roughness;
	s.metallic = 0.0;
	return s;
}

#endif // MATERIAL_TERRAIN_LAYERS || MATERIAL_TERRAIN_BLEND

#if MATERIAL_TERRAIN_LAYERS && BGFX_SHADER_TYPE_FRAGMENT

/// The layer of the bound control page that holds the tile of terrain pixel @p i.
float mg_terrain_page_layer(MaterialInputs i)
{
	vec2 local = i.world_position.xz - u_terrain_layout.xy;
	vec2 tile = floor((local - i.uv0) / u_terrain_layout.z + 0.5);
	return tile.y * u_terrain_tiles.x + tile.x - u_terrain_tiles.z;
}

MaterialSurface mg_terrain_layers(MaterialInputs i, float height_blend, float side_projection)
{
	return mg_terrain_surface(i.uv0, mg_terrain_page_layer(i), mg_terrain_projection(i, side_projection, 1.0), height_blend);
}

/// How much of layer @p layer (its place in the terrain's list, from 0) is painted at terrain pixel @p i, 0 to 1: the
/// four control texels around it, blended by its place between them. The paint as painted, before the height blend.
float mg_terrain_layer_weight(MaterialInputs i, float layer)
{
	float page_layer = mg_terrain_page_layer(i);
	float wanted = floor(layer + 0.5);
	vec2 position = i.uv0 * u_terrain_layout.w;
	vec2 cell = clamp(floor(position), vec2_splat(0.0), vec2_splat(u_terrain_tiles.y - 1.0));
	vec2 weight = saturate(position - cell);
	float result = 0.0;
	for(int corner = 0; corner < 4; ++corner)
	{
		vec2 offset = vec2(float(corner - (corner / 2) * 2), float(corner / 2));
		vec2 share = mix(vec2_splat(1.0) - weight, weight, offset);
		ivec3 texel = ivec3(int(cell.x + offset.x), int(cell.y + offset.y), int(page_layer));
		vec4 control = texelFetch(s_terrain_control, texel, 0);
		float base = floor(control.r * 255.0 + 0.5);
		float overlay = floor(control.g * 255.0 + 0.5);
		float painted = (base == wanted ? 1.0 - control.b : 0.0) + (overlay == wanted ? control.b : 0.0);
		result += painted * share.x * share.y;
	}
	return result;
}

/// Where terrain pixel @p i lies on its terrain: metres from the terrain's first corner along x and z.
vec2 mg_terrain_coordinates(MaterialInputs i)
{
	return i.world_position.xz - u_terrain_layout.xy;
}

#else

/// Outside a terrain's draw, and in a vertex shader: the default surface.
MaterialSurface mg_terrain_layers(MaterialInputs i, float height_blend, float side_projection)
{
	return mg_default_surface();
}

/// Outside a terrain's draw, and in a vertex shader: no layer painted.
float mg_terrain_layer_weight(MaterialInputs i, float layer)
{
	return 0.0;
}

/// Outside a terrain's draw, and in a vertex shader: the world x and z.
vec2 mg_terrain_coordinates(MaterialInputs i)
{
	return i.world_position.xz;
}

#endif // MATERIAL_TERRAIN_LAYERS

#if MATERIAL_TERRAIN_BLEND && BGFX_SHADER_TYPE_FRAGMENT

/// The heights of the bound page's tiles, as the terrain's vertex shader reads them (terrain.sh).
SAMPLER2DARRAY(s_terrain_blend_heights, 12);
/// x = 1 while a terrain is bound (0: none, and stand-in textures), y = the height a stored 0 stands for, z = metres a
/// stored step, w = the height atlas texel of a tile's first level-0 sample, on both axes.
uniform vec4 u_terrain_blend;
/// x = tiles along z, y = tiles in the bound page.
uniform vec4 u_terrain_blend_tiles;

/// Where @p world_xz lies on the bound terrain: xy = metres into its tile, z = the tile's layer in the bound page, w = 1
/// when it lies on the terrain and in that page, else 0.
vec4 mg_terrain_place(vec2 world_xz)
{
	vec2 local = world_xz - u_terrain_layout.xy;
	vec2 tiles = vec2(u_terrain_tiles.x, u_terrain_blend_tiles.x);
	float size = u_terrain_layout.z;
	// The far edge belongs to the last tile.
	vec2 tile = min(floor(local / size), tiles - 1.0);
	float layer = tile.y * tiles.x + tile.x - u_terrain_tiles.z;
	bool is_on = u_terrain_blend.x > 0.5 && all(greaterThanEqual(local, vec2_splat(0.0))) &&
				 all(lessThanEqual(local, tiles * size)) && layer >= 0.0 && layer < u_terrain_blend_tiles.y;
	return vec4(local - tile * size, layer, is_on ? 1.0 : 0.0);
}

/// The stored height at level-0 sample @p at of the tile in layer @p layer.
float mg_terrain_blend_height(vec2 at, float layer)
{
	vec2 texel = at + u_terrain_blend.w;
	vec4 stored = texelFetch(s_terrain_blend_heights, ivec3(int(texel.x), int(texel.y), int(layer)), 0);
	float value = floor(stored.r * 255.0 + 0.5) * 256.0 + floor(stored.g * 255.0 + 0.5);
	return u_terrain_blend.y + value * u_terrain_blend.z;
}

/// The ground's height at @p place (mg_terrain_place): the four samples around it, blended by its place between them.
float mg_terrain_ground(vec4 place)
{
	vec2 position = place.xy * u_terrain_layout.w;
	vec2 cell = clamp(floor(position), vec2_splat(0.0), vec2_splat(u_terrain_tiles.y - 1.0));
	vec2 f = saturate(position - cell);
	float h00 = mg_terrain_blend_height(cell, place.z);
	float h10 = mg_terrain_blend_height(cell + vec2(1.0, 0.0), place.z);
	float h01 = mg_terrain_blend_height(cell + vec2(0.0, 1.0), place.z);
	float h11 = mg_terrain_blend_height(cell + vec2(1.0, 1.0), place.z);
	return mix(mix(h00, h10, f.x), mix(h01, h11, f.x), f.y);
}

float mg_height_above_terrain(MaterialInputs i)
{
	vec4 place = mg_terrain_place(i.world_position.xz);
	return place.w > 0.5 ? i.world_position.y - mg_terrain_ground(place) : MG_NO_TERRAIN_HEIGHT;
}

MaterialSurface mg_terrain_surface_at(MaterialInputs i, float height_blend, float side_projection)
{
	vec4 place = mg_terrain_place(i.world_position.xz);
	// The derivatives before the branch: the reads in it take them given.
	TerrainProjection projection = mg_terrain_projection(i, side_projection, 0.0);
	// Pixels off the terrain read nothing. A branch around the reads, not a return before them: an early return compiles
	// (SPIR-V Cross, then ANGLE on Direct3D 11) into a block the Direct3D compiler of WebGL 2 crashes on.
	MaterialSurface surface = mg_default_surface();
	if(place.w > 0.5)
	{
		surface = mg_terrain_surface(place.xy, place.z, projection, height_blend);
	}
	return surface;
}

#else

/// Without a terrain bound for the draw, and in a vertex shader: no ground under the pixel.
float mg_height_above_terrain(MaterialInputs i)
{
	return MG_NO_TERRAIN_HEIGHT;
}

/// Without a terrain bound for the draw, and in a vertex shader: the default surface.
MaterialSurface mg_terrain_surface_at(MaterialInputs i, float height_blend, float side_projection)
{
	return mg_default_surface();
}

#endif // MATERIAL_TERRAIN_BLEND

#endif // MG_TERRAIN_SH_HEADER_GUARD
