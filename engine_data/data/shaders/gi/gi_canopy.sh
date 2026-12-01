#ifndef GI_CANOPY_SH_HEADER_GUARD
#define GI_CANOPY_SH_HEADER_GUARD

/*
 * The canopy GI rays pass through (gi_canopy.h): the extinction of plants' leaves in a box around the camera, a texel
 * each, which foliage fills (foliage_gi_canopy.h). Light carried along a ray keeps exp(-integral of the extinction) of
 * itself, as through a medium: forests are not lit like open ground. An includer that defines GI_CANOPY_STAGE binds
 * the volume there; without it, or while no canopy is bound, rays pass freely.
 *
 * A ray samples its stretch between the heights the canopies span, a sample a texel and at most GI_CANOPY_STEPS, from
 * the mip whose texels are as long as its steps: each texel of a mip is the mean of the finer ones it covers, so the
 * sum of its samples is the extinction's integral over the whole stretch and no crown between two samples goes unseen.
 */

/// The most samples a ray takes through the canopy, spread evenly over its stretch inside it.
#define GI_CANOPY_STEPS 8

#ifdef GI_CANOPY_STAGE
/// R16: the extinction over u_gi_canopy_box_scale.w, linear between texel centres.
SAMPLER3D(s_gi_canopy, GI_CANOPY_STAGE);
/// xyz = the box's minimum corner in world space, w = 1 while a canopy is bound.
uniform vec4 u_gi_canopy_box_min;
/// xyz = 1 / the box's size, w = the extinction per metre a texel of 1 stands for.
uniform vec4 u_gi_canopy_box_scale;
/// x = 1 / the edge of the finest mip's texels in metres, y = the coarsest mip a ray samples, z and w = the lowest and
/// highest the canopies reach in the box's unit space.
uniform vec4 u_gi_canopy_params;
#endif

/// A ray's place among its canopy samples, 0 to 1, from @p _coord (a texel of its own) and @p _frame_mod: interleaved
/// gradient noise, so neighbouring rays and frames sample apart.
float GiCanopyJitter(vec2 _coord, float _frame_mod)
{
	return fract(ign16x16(_coord) + _frame_mod * 0.618034);
}

/// The share of the light carried along @p _direction (unit length) from @p _origin between distances @p _t0 and
/// @p _t1 that the canopy lets through: a sample a texel, at most GI_CANOPY_STEPS, over the part of the stretch inside
/// the box and between the canopies' heights, the first @p _jitter (0 to 1) of a step in.
float GiCanopyTransmittance(vec3 _origin, vec3 _direction, float _t0, float _t1, float _jitter)
{
#ifdef GI_CANOPY_STAGE
	BRANCH
	if(u_gi_canopy_box_min.w < 0.5)
	{
		return 1.0;
	}
	// The ray in the box's unit space, and the stretch of it inside the box and between the canopies' heights.
	vec3 origin = (_origin - u_gi_canopy_box_min.xyz) * u_gi_canopy_box_scale.xyz;
	vec3 direction = _direction * u_gi_canopy_box_scale.xyz;
	vec3 inverse = 1.0 / max(abs(direction), vec3_splat(1e-12)) * sign(direction + vec3_splat(1e-30));
	vec3 to_low = (vec3(0.0, u_gi_canopy_params.z, 0.0) - origin) * inverse;
	vec3 to_high = (vec3(1.0, u_gi_canopy_params.w, 1.0) - origin) * inverse;
	vec3 enters = min(to_low, to_high);
	vec3 leaves = max(to_low, to_high);
	float t_start = max(_t0, max(enters.x, max(enters.y, enters.z)));
	float t_end = min(_t1, min(leaves.x, min(leaves.y, leaves.z)));
	BRANCH
	if(!(t_end > t_start))
	{
		return 1.0;
	}
	float steps = clamp(ceil((t_end - t_start) * u_gi_canopy_params.x), 1.0, float(GI_CANOPY_STEPS));
	float stride = (t_end - t_start) / steps;
	float lod = clamp(log2(max(stride * u_gi_canopy_params.x, 1.0)), 0.0, u_gi_canopy_params.y);
	float extinction = 0.0;
	for(int i = 0; i < GI_CANOPY_STEPS; ++i)
	{
		if(float(i) >= steps)
		{
			break;
		}
		vec3 uvw = origin + direction * (t_start + (float(i) + _jitter) * stride);
		extinction += texture3DLod(s_gi_canopy, uvw, lod).x;
	}
	return exp(-extinction * u_gi_canopy_box_scale.w * stride);
#else
	return 1.0;
#endif
}

#endif // GI_CANOPY_SH_HEADER_GUARD
