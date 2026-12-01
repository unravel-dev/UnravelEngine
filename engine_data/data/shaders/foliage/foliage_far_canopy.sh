#ifndef FOLIAGE_FAR_CANOPY_SH_HEADER_GUARD
#define FOLIAGE_FAR_CANOPY_SH_HEADER_GUARD

/*
 * The far canopy (foliage_far_canopy.h): past where they stop drawing, the plants of the types with Far Canopy on stand
 * on as a shell over the terrain, lifted by their crowns and coloured by them. A camera's map holds, per texel of a
 * square around it and each times the share of the texel the crowns cover, their colour and that share
 * (s_far_canopy_color), and their crown top, cull reach and fade start (means by crown area) and the inverse of their
 * greatest max distance (s_far_canopy_params); far_canopy_read divides the filtered values by the filtered share, so
 * between a texel of forest and one of none they blend instead of falling toward 0. The shell shows where the plants
 * have faded out: its weight is the complement of their own fade (foliage_lod_table::choose).
 */

/// The crowns' linear colour times the share of the texel they cover, and that share.
SAMPLER2D(s_far_canopy_color, FAR_CANOPY_COLOR_STAGE);
/// Times the share: x = the crowns' top above their roots, y = their cull reach at unit focal, z = the reach at unit
/// focal where they start to fade, w = FAR_CANOPY_INVERSE_CAP over their greatest max distance (0 for none, so
/// filtering blends toward none).
SAMPLER2D(s_far_canopy_params, FAR_CANOPY_PARAMS_STAGE);
/// What the max distance's inverse is kept over (cs_foliage_far_canopy.eshader's).
#define FAR_CANOPY_INVERSE_CAP 1000.0
/// xy = the map's minimum corner in world x and z, z = 1 / its edge in metres, w = its texels a side.
uniform vec4 u_far_canopy_map;
/// xyz = the camera's world position, w = the view's focal as the foliage culling measures it.
uniform vec4 u_far_canopy_view;
/// x = this frame's offset of the noise the crowns' cover is dithered with (golden-ratio steps), so temporal
/// anti-aliasing blends a partial cover instead of keeping a fixed stipple.
uniform vec4 u_far_canopy_dither;

/// What the map holds at a point.
struct FarCanopySample
{
	vec3 colour;
	float coverage;
	float top;
	float reach;
	float start;
	float cap;
};

/// Where world point @p _world falls in the map, 0 to 1 across.
vec2 far_canopy_uv(vec3 _world)
{
	return (_world.xz - u_far_canopy_map.xy) * u_far_canopy_map.z;
}

/// 1 where @p _uv falls in the map, 0 past it: the map's samplers clamp, so its edge would otherwise run on.
float far_canopy_inside(vec2 _uv)
{
	return all(greaterThanEqual(_uv, vec2_splat(0.0))) && all(lessThanEqual(_uv, vec2_splat(1.0))) ? 1.0 : 0.0;
}

/// The map at @p _uv, filtered: its values divided by the share the crowns cover there.
FarCanopySample far_canopy_read(vec2 _uv)
{
	vec4 color = texture2DLod(s_far_canopy_color, _uv, 0.0);
	vec4 params = texture2DLod(s_far_canopy_params, _uv, 0.0);
	float coverage = color.a * far_canopy_inside(_uv);
	float inverse = coverage > 1e-4 ? 1.0 / color.a : 0.0;
	FarCanopySample canopy;
	canopy.colour = color.rgb * inverse;
	canopy.coverage = coverage;
	canopy.top = params.x * inverse;
	canopy.reach = params.y * inverse;
	canopy.start = params.z * inverse;
	float inverse_cap = params.w * inverse;
	canopy.cap = inverse_cap > 1e-3 ? FAR_CANOPY_INVERSE_CAP / inverse_cap : 0.0;
	return canopy;
}

/// How much of the far canopy shows at @p _distance from the camera where the map reads @p _canopy: 0 while its plants
/// draw whole, rising as they fade until they are gone, 1 past their max distance. For plants of one size it is the
/// exact complement of their own fade.
float far_canopy_weight(FarCanopySample _canopy, float _distance)
{
	BRANCH
	if(!(_canopy.reach > 0.0))
	{
		return 0.0;
	}
	if(_canopy.cap > 0.0 && _distance >= _canopy.cap)
	{
		return 1.0;
	}
	// The plant's screen size over its cull size is its cull distance over its distance; it fades over the band from
	// one to the reach over the start.
	float over_cull = u_far_canopy_view.w * _canopy.reach / max(_distance, 1e-3);
	float band = max(_canopy.reach / max(_canopy.start, 1e-3) - 1.0, 1e-3);
	return 1.0 - saturate((over_cull - 1.0) / band);
}

/// The least the shell rises over the terrain it was drawn from: a depth of its own, above the terrain's, where the
/// plants have barely faded.
#define FAR_CANOPY_MIN_LIFT 0.25

/// How far the crowns raise the shell where the map reads @p _canopy and all of it shows: their top where they cover
/// the ground, less where their cover thins.
float far_canopy_crowns(FarCanopySample _canopy)
{
	return _canopy.top * saturate(_canopy.coverage * 2.0);
}

/// How far the shell rises where the map reads @p _canopy and @p _weight of it shows.
float far_canopy_lift(FarCanopySample _canopy, float _weight)
{
	return max(far_canopy_crowns(_canopy) * _weight, FAR_CANOPY_MIN_LIFT);
}

#endif // FOLIAGE_FAR_CANOPY_SH_HEADER_GUARD
