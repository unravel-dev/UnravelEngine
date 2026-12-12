#ifndef GI_EQUAL_AREA_MAPPING_SH_HEADER_GUARD
#define GI_EQUAL_AREA_MAPPING_SH_HEADER_GUARD

/*
 * The equal-area octahedral mapping between the unit square and the unit sphere, and its inverse: the GI's probes and
 * radiance cache store directions in it, and the path tracer its sky map.
 */

#define GI_PI 3.14159265359
/// 2^-64: avoids 0 / 0 in the inverse mapping without changing it.
#define GI_INVERSE_MAPPING_EPSILON 5.42101086243e-20

/// Equal-area octahedral mapping of the unit square onto the sphere. Every texel of an N x N map covers
/// 4 pi / N^2 steradians. The mapping's pole is world up: the formula's z axis is world y (y and z swapped).
vec3 GiEquiAreaSphericalMapping(vec2 uv)
{
	uv = 2.0 * uv - 1.0;
	float d = 1.0 - (abs(uv.x) + abs(uv.y));
	float r = 1.0 - abs(d);
	float phi = 0.0;
	if(r > 0.0)
	{
		phi = (GI_PI / 4.0) * ((abs(uv.y) - abs(uv.x)) / r + 1.0);
	}
	float f = r * sqrt(2.0 - r * r);
	vec3 pole_z = vec3(f * sign(uv.x) * abs(cos(phi)), f * sign(uv.y) * abs(sin(phi)), sign(d) * (1.0 - r * r));
	return vec3(pole_z.x, pole_z.z, pole_z.y);
}

/// Inverse of GiEquiAreaSphericalMapping, with a minimax polynomial in place of atan.
vec2 GiInverseEquiAreaSphericalMapping(vec3 direction)
{
	vec3 d = normalize(vec3(direction.x, direction.z, direction.y));
	vec3 a = abs(d);
	float r = sqrt(max(1.0 - a.z, 0.0));
	float x = min(a.x, a.y) / (max(a.x, a.y) + GI_INVERSE_MAPPING_EPSILON);
	float phi = 0.419038818029165735901852432784e-1 + (-0.251390972343483509333252996350e-1) * x;
	phi = 0.881770664775316294736387951347e-1 + phi * x;
	phi = -0.247333733281268944196501420480 + phi * x;
	phi = 0.61572017898280213493197203466e-2 + phi * x;
	phi = 0.636226545274016134946890922156 + phi * x;
	phi = 0.406758566246788489601959989e-5 + phi * x;
	if(a.x < a.y)
	{
		phi = 1.0 - phi;
	}
	vec2 uv = vec2(r - phi * r, phi * r);
	if(d.z < 0.0)
	{
		uv = vec2_splat(1.0) - uv.yx;
	}
	uv.x = d.x < 0.0 ? -uv.x : uv.x;
	uv.y = d.y < 0.0 ? -uv.y : uv.y;
	return uv * 0.5 + 0.5;
}

#endif // GI_EQUAL_AREA_MAPPING_SH_HEADER_GUARD
