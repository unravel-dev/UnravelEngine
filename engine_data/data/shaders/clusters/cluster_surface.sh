#ifndef CLUSTER_SURFACE_SH_HEADER_GUARD
#define CLUSTER_SURFACE_SH_HEADER_GUARD

/*
 * The surface at a pixel of a small triangle that the compute shaders drew (cluster_fill.sh), for the "cluster_surface" variant of a
 * material: the pixel knows its triangle alone, so it reads the three corners and works out what vs_deferred_geom.sh hands on
 * elsewhere. The stages lie above the textures of the materials that have the variant, whose compiler defines CLUSTER_FILLED_STAGE and
 * CLUSTER_RECORDS_STAGE.
 */

#include "cluster_vertex.sh"
#include "cluster_words.sh"
#include "../deferred_geom/normal_basis.sh"

/// The words of cluster_fill.sh, with CLUSTER_FILL_SURFACES.
BUFFER_RO(s_cluster_filled, uint, CLUSTER_FILLED_STAGE);

/// x = the draw whose pixels these are, y = whether its instances bring values of its material of their own.
uniform vec4 u_cluster_surface;

/// What the variants that a vertex shader feeds have as their inputs.
MG_PRIVATE vec3 v_wpos;
MG_PRIVATE vec3 v_wnormal;
MG_PRIVATE vec3 v_wtangent;
MG_PRIVATE vec3 v_wbitangent;
MG_PRIVATE vec2 v_texcoord0;
MG_PRIVATE vec4 v_lod_params;
MG_PRIVATE vec4 v_material0;
MG_PRIVATE vec4 v_material1;
MG_PRIVATE vec4 v_material2;
MG_PRIVATE vec4 v_material3;
#if MATERIAL_OBJECT_DATA
MG_PRIVATE vec4 v_object0;
MG_PRIVATE vec4 v_object1;
MG_PRIVATE vec4 v_object2;
#endif
#if MATERIAL_UV1
MG_PRIVATE vec2 v_texcoord1;
#endif
#if MATERIAL_VERTEX_COLOR
MG_PRIVATE vec4 v_color0;
#endif

/// How much smaller the difference to the pixel beside has to be on the pixel's own triangle to be taken for a border between two.
#define CLUSTER_BORDER_GRADIENT 0.5

struct ClusterSurface
{
	/// Across the triangle's plane, to either side.
	vec3 face_normal;
	float depth;
	/// Whether the pixel shows the draw.
	bool is_own;
};

/// What the corners weigh where the shares of the second and the third on the target are @p _shares: @p _over_depth holds the
/// inverse depths of the three.
vec3 ClusterCornerWeights(vec2 _shares, vec3 _over_depth)
{
	vec3 weights = vec3(1.0 - _shares.x - _shares.y, _shares) * _over_depth;
	return weights / (weights.x + weights.y + weights.z);
}

/// The value of a pixel that @p _weights give the values at the corners.
#define ClusterBlend(_a, _b, _c, _weights) ((_a) * (_weights).x + (_b) * (_weights).y + (_c) * (_weights).z)

/// How much of the difference @p _between to the pixel beside is left on the pixel's own triangle, where it is @p _own.
float ClusterGradientShare(float _own, float _between)
{
	return _own < _between * CLUSTER_BORDER_GRADIENT ? _own / _between : 1.0;
}

/// Reads the surface at @p _pixel, the place of a pixel's center from the target's top left. Every pixel of a quad has to call it.
ClusterSurface ClusterReadSurface(vec2 _pixel)
{
	uvec2 size = uvec2(u_viewRect.zw);
	// A quad may reach over the edge of a target with an odd size.
	uvec2 place = min(uvec2(_pixel), size - uvec2(1u, 1u));
	uint pixel_word = (size.y - 1u - place.y) * size.x + place.x;
	uint depth_word = s_cluster_filled[pixel_word];
	uint triangle_word = depth_word != 0u ? s_cluster_filled[size.x * size.y + pixel_word] : 0u;
	ClusterCorner corner = ClusterFindInstance(triangle_word >> uint(CLUSTER_TRIANGLE_BITS));

	ClusterSurface surface;
	surface.face_normal = vec3(0.0, 0.0, 1.0);
	surface.depth = uintBitsToFloat(depth_word);
	surface.is_own = depth_word != 0u && corner.about.y == uint(u_cluster_surface.x);
	v_wpos = vec3(0.0, 0.0, 0.0);
	v_wnormal = vec3(0.0, 0.0, 1.0);
	v_wtangent = vec3(1.0, 0.0, 0.0);
	v_wbitangent = vec3(0.0, 1.0, 0.0);
	v_texcoord0 = vec2(0.0, 0.0);
	// Clusters pick their detail one by one, without a transition.
	v_lod_params = vec4(1.0, 0.0, 1.0, 1.0);
	v_material0 = vec4(0.0, 0.0, 0.0, 0.0);
	v_material1 = v_material0;
	v_material2 = v_material0;
	v_material3 = v_material0;
#if MATERIAL_OBJECT_DATA
	v_object0 = vec4(1.0, 0.0, 0.0, 0.0);
	v_object1 = vec4(0.0, 1.0, 0.0, 0.0);
	v_object2 = vec4(0.0, 0.0, 1.0, 0.0);
#endif
#if MATERIAL_UV1
	v_texcoord1 = vec2(0.0, 0.0);
#endif
#if MATERIAL_VERTEX_COLOR
	v_color0 = vec4(1.0, 1.0, 1.0, 1.0);
#endif
	// How much the position and the texture coordinates change to the next pixel on the triangle, along x and along y.
	vec2 position_change = vec2(0.0, 0.0);
	vec2 texcoord_change = vec2(0.0, 0.0);
	// The vertices are those of the draw's mesh: only its own pixels may read them.
	if(surface.is_own)
	{
		ClusterPacked opened = ClusterOpen(s_cluster_drawn[corner.drawn * uint(CLUSTER_DRAWN_WORDS)]);
		uvec3 corners = ClusterTriangle(opened, ClusterLowBits(triangle_word, uint(CLUSTER_TRIANGLE_BITS)));
		ClusterCorner corner_a = ClusterAtVertex(corner, opened.first_vertex, opened.vertices_word, opened.vertex_width, corners.x);
		ClusterCorner corner_b = ClusterAtVertex(corner, opened.first_vertex, opened.vertices_word, opened.vertex_width, corners.y);
		ClusterCorner corner_c = ClusterAtVertex(corner, opened.first_vertex, opened.vertices_word, opened.vertex_width, corners.z);
		vec3 position_a = ClusterPlace(corner_a, ClusterReadPosition(corner_a));
		vec3 position_b = ClusterPlace(corner_b, ClusterReadPosition(corner_b));
		vec3 position_c = ClusterPlace(corner_c, ClusterReadPosition(corner_c));
		vec4 clip_a = mul(u_viewProj, vec4(position_a, 1.0));
		vec4 clip_b = mul(u_viewProj, vec4(position_b, 1.0));
		vec4 clip_c = mul(u_viewProj, vec4(position_c, 1.0));
		// Small triangles lie in front of the eye as a whole.
		vec3 over_depth = vec3(1.0 / clip_a.w, 1.0 / clip_b.w, 1.0 / clip_c.w);

		// The corners from the pixel's center, in pixels to the right and down: numbers small enough to keep their digits.
		vec2 half_size = u_viewRect.zw * 0.5;
		vec2 center = _pixel / half_size - 1.0;
		vec2 a = (vec2(clip_a.x, -clip_a.y) * over_depth.x - center) * half_size;
		vec2 b = (vec2(clip_b.x, -clip_b.y) * over_depth.y - center) * half_size;
		vec2 c = (vec2(clip_c.x, -clip_c.y) * over_depth.z - center) * half_size;
		vec2 to_b = b - a;
		vec2 to_c = c - a;
		float area = to_b.x * to_c.y - to_b.y * to_c.x;
		float over_area = 1.0 / (abs(area) > 1.0e-9 ? area : 1.0e-9);
		vec2 along_x = vec2(to_c.y, -to_b.y) * over_area;
		vec2 along_y = vec2(-to_c.x, to_b.x) * over_area;
		vec2 shares = -a.x * along_x - a.y * along_y;
		// The corners were rounded where the pixel was found inside of them (ClusterFill).
		shares = max(shares, vec2_splat(0.0));
		shares /= max(shares.x + shares.y, 1.0);
		vec3 weights = ClusterCornerWeights(shares, over_depth);
		vec3 change_x = ClusterCornerWeights(shares + along_x, over_depth) - weights;
		vec3 change_y = ClusterCornerWeights(shares + along_y, over_depth) - weights;

		v_wpos = ClusterBlend(position_a, position_b, position_c, weights);
		position_change = vec2(length(ClusterBlend(position_a, position_b, position_c, change_x)),
		                       length(ClusterBlend(position_a, position_b, position_c, change_y)));
		surface.face_normal = cross(position_b - position_a, position_c - position_a);

		vec2 texcoord_a = ClusterReadTexcoord(corner_a, 0u);
		vec2 texcoord_b = ClusterReadTexcoord(corner_b, 0u);
		vec2 texcoord_c = ClusterReadTexcoord(corner_c, 0u);
		v_texcoord0 = ClusterBlend(texcoord_a, texcoord_b, texcoord_c, weights);
		texcoord_change = vec2(length(ClusterBlend(texcoord_a, texcoord_b, texcoord_c, change_x)),
		                       length(ClusterBlend(texcoord_a, texcoord_b, texcoord_c, change_y)));

		mat4 model = ClusterModelMatrix(corner);
		mat3 basis = get_upper_3x3(model);
		vec4 normal = ClusterBlend(ClusterReadBasis(corner_a, 0u), ClusterReadBasis(corner_b, 0u), ClusterReadBasis(corner_c, 0u), weights);
		vec4 tangent = ClusterBlend(ClusterReadBasis(corner_a, 1u), ClusterReadBasis(corner_b, 1u), ClusterReadBasis(corner_c, 1u), weights);
		vec4 bitangent = ClusterBlend(ClusterReadBasis(corner_a, 2u), ClusterReadBasis(corner_b, 2u), ClusterReadBasis(corner_c, 2u), weights);
		v_wnormal = normalize(mul(compute_normal_matrix(basis), normal.xyz * 2.0 - 1.0));
		v_wtangent = normalize(mul(basis, tangent.xyz * 2.0 - 1.0));
		v_wbitangent = normalize(mul(basis, bitangent.xyz * 2.0 - 1.0));
#if MATERIAL_OBJECT_DATA
		vec3 object_position = mul(model, vec4(0.0, 0.0, 0.0, 1.0)).xyz;
		v_object0 = vec4(mul(model, vec4(1.0, 0.0, 0.0, 0.0)).xyz, object_position.x);
		v_object1 = vec4(mul(model, vec4(0.0, 1.0, 0.0, 0.0)).xyz, object_position.y);
		v_object2 = vec4(mul(model, vec4(0.0, 0.0, 1.0, 0.0)).xyz, object_position.z);
#endif
#if MATERIAL_UV1
		v_texcoord1 = ClusterBlend(ClusterReadTexcoord(corner_a, 1u), ClusterReadTexcoord(corner_b, 1u), ClusterReadTexcoord(corner_c, 1u), weights);
#endif
#if MATERIAL_VERTEX_COLOR
		v_color0 = ClusterBlend(ClusterReadColor(corner_a), ClusterReadColor(corner_b), ClusterReadColor(corner_c), weights);
#endif
		if(u_cluster_surface.y > 0.5)
		{
			v_material0 = ClusterMaterialValue(corner, 0u);
			v_material1 = ClusterMaterialValue(corner, 1u);
			v_material2 = ClusterMaterialValue(corner, 2u);
			v_material3 = ClusterMaterialValue(corner, 3u);
		}
		else
		{
#if MATERIAL_PARAMETER_REGISTERS > 0
			v_material0 = u_mg_params[0];
#endif
#if MATERIAL_PARAMETER_REGISTERS > 1
			v_material1 = u_mg_params[1];
#endif
#if MATERIAL_PARAMETER_REGISTERS > 2
			v_material2 = u_mg_params[2];
#endif
#if MATERIAL_PARAMETER_REGISTERS > 3
			v_material3 = u_mg_params[3];
#endif
		}
	}
	// A texture coordinate that the material makes of either of them differs across a border by as much too much as they do.
	mg_gradient_scale = vec2(min(ClusterGradientShare(position_change.x, length(dFdx(v_wpos))),
	                             ClusterGradientShare(texcoord_change.x, length(dFdx(v_texcoord0)))),
	                         min(ClusterGradientShare(position_change.y, length(dFdy(v_wpos))),
	                             ClusterGradientShare(texcoord_change.y, length(dFdy(v_texcoord0)))));
	return surface;
}

/// Whether any pixel of the quad of this one shows the draw, when @p _is_own says whether this one does.
bool ClusterIsInQuad(bool _is_own)
{
	float own = _is_own ? 1.0 : 0.0;
	float beside = max(own, max(abs(mg_own_dFdx(own)), abs(mg_own_dFdy(own))));
	return max(beside, max(abs(mg_own_dFdx(beside)), abs(mg_own_dFdy(beside)))) > 0.5;
}

#endif // CLUSTER_SURFACE_SH_HEADER_GUARD
