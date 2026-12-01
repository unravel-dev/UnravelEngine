#ifndef FOLIAGE_IMPOSTOR_SH_HEADER_GUARD
#define FOLIAGE_IMPOSTOR_SH_HEADER_GUARD

/*
 * A Foliage Type's impostor (foliage_impostor.h, which these functions mirror): frames of a grid laid over an
 * octahedron unfolded into a square, each frame the mesh seen from the direction at its grid point. Directions point
 * from the mesh's centre toward the eye, in mesh space (y up).
 *
 * u_impostor_params: x = frames along each side, y = 1 for the upper half of the directions only, z = the radius of
 * the mesh's bounds sphere, w = 1 when a material of the type lights by the Foliage shading model (the impostor's texels
 * with a subsurface colour light so). u_impostor_center: the centre of that sphere in mesh space in xyz, and in w the
 * height the trunk is drawn up to. u_impostor_trunk: the trunk's axis in mesh space (x, z), its radius (0 for a type
 * whose impostor draws no trunk) and its foot (foliage_impostor_trunk).
 *
 * The atlases (rows top down, a frame per tile, frames along each side):
 *   color:      base colour times its occlusion (sRGB), coverage in alpha;
 *   normal:     the mesh-space normal's octahedron in rg, roughness in b, depth across the sphere along the frame's
 *               view in a (0 in front, 1 behind);
 *   subsurface: subsurface colour and opacity.
 */

uniform vec4 u_impostor_params;
uniform vec4 u_impostor_center;
uniform vec4 u_impostor_trunk;

/// The fewest pixels across the trunk is drawn: a trunk thinner on screen than the atlas's mips keep stays a line.
#define IMPOSTOR_TRUNK_MIN_PIXELS 1.25

/// Directions whose up component passes this use the mesh's z as their frame's up (foliage_impostor.cpp).
#define IMPOSTOR_POLE_UP 0.999

/// +1 for 0 too.
vec2 impostor_sign_not_zero(vec2 _v)
{
	return vec2(_v.x >= 0.0 ? 1.0 : -1.0, _v.y >= 0.0 ? 1.0 : -1.0);
}

/// The point in [0, 1]^2 of unit direction @p _d on the unfolded octahedron.
vec2 impostor_encode_direction(vec3 _d, bool _upper_half)
{
	vec3 d = _d;
	if(_upper_half)
	{
		d.y = max(d.y, 0.0);
	}
	d /= max(abs(d.x) + abs(d.y) + abs(d.z), 0.000001);
	if(_upper_half)
	{
		return vec2(d.x + d.z, d.x - d.z) * 0.5 + 0.5;
	}
	vec2 folded = d.xz;
	if(d.y < 0.0)
	{
		folded = (vec2_splat(1.0) - abs(d.zx)) * impostor_sign_not_zero(d.xz);
	}
	return folded * 0.5 + 0.5;
}

/// The unit direction at point @p _p in [0, 1]^2 of the unfolded octahedron.
vec3 impostor_decode_direction(vec2 _p, bool _upper_half)
{
	vec2 t = clamp(_p, 0.0, 1.0) * 2.0 - 1.0;
	vec3 d;
	if(_upper_half)
	{
		d.x = (t.x + t.y) * 0.5;
		d.z = (t.x - t.y) * 0.5;
		d.y = 1.0 - abs(d.x) - abs(d.z);
	}
	else
	{
		d = vec3(t.x, 1.0 - abs(t.x) - abs(t.y), t.y);
		if(d.y < 0.0)
		{
			vec2 xz = (vec2_splat(1.0) - abs(d.zx)) * impostor_sign_not_zero(d.xz);
			d.x = xz.x;
			d.z = xz.y;
		}
	}
	return normalize(d);
}

/// The direction of frame @p _frame (grid coordinates).
vec3 impostor_frame_direction(vec2 _frame)
{
	return impostor_decode_direction(_frame / max(u_impostor_params.x - 1.0, 1.0), u_impostor_params.y > 0.5);
}

/// The three frames a view from unit direction @p _d blends (xy, zw of @p _frames01, xy of @p _frame2) and their
/// weights.
void impostor_blend(vec3 _d, out vec4 _frames01, out vec2 _frame2, out vec3 _weights)
{
	float last = max(u_impostor_params.x - 1.0, 1.0);
	vec2 grid = impostor_encode_direction(_d, u_impostor_params.y > 0.5) * last;
	vec2 cell = min(floor(grid), vec2_splat(last - 1.0));
	vec2 f = grid - cell;
	if(f.x + f.y <= 1.0)
	{
		_frames01 = vec4(cell, cell + vec2(1.0, 0.0));
		_frame2 = cell + vec2(0.0, 1.0);
		_weights = vec3(1.0 - f.x - f.y, f.x, f.y);
	}
	else
	{
		_frames01 = vec4(cell + vec2(1.0, 1.0), cell + vec2(0.0, 1.0));
		_frame2 = cell + vec2(1.0, 0.0);
		_weights = vec3(f.x + f.y - 1.0, 1.0 - f.x, 1.0 - f.y);
	}
}

/// A frame's camera axes: right and up across its image (the forward axis is -@p _d).
void impostor_frame_basis(vec3 _d, out vec3 _right, out vec3 _up)
{
	vec3 forward = -_d;
	vec3 reference = abs(_d.y) > IMPOSTOR_POLE_UP ? vec3(0.0, 0.0, -1.0) : vec3(0.0, 1.0, 0.0);
	_right = normalize(cross(forward, reference));
	_up = cross(_right, forward);
}

/// Where in the atlas frame @p _frame shows mesh-space point @p _point: its tile, the point across the frame's image.
vec2 impostor_frame_uv(vec2 _frame, vec3 _right, vec3 _up, vec3 _point)
{
	vec3 offset = _point - u_impostor_center.xyz;
	float size = 2.0 * u_impostor_params.z;
	vec2 inside = vec2(dot(offset, _right) / size + 0.5, 0.5 - dot(offset, _up) / size);
	return (_frame + clamp(inside, 0.0, 1.0)) / u_impostor_params.x;
}

#endif // FOLIAGE_IMPOSTOR_SH_HEADER_GUARD
