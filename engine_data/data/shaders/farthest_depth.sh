#ifndef FARTHEST_DEPTH_SH_HEADER_GUARD
#define FARTHEST_DEPTH_SH_HEADER_GUARD

/*
 * Reads a pyramid of the farthest depth (hiz_pass with run_params::farthest). Include common.sh first.
 */

/// The last texel of mip @p _mip of a pyramid of @p _size texels: mips halve and round down, and the last texel also covers the
/// odd one past its parents (cs_hiz_downsample.eshader).
ivec2 last_pyramid_texel(vec2 _size, int _mip)
{
	return max(ivec2(_size) >> _mip, ivec2(1, 1)) - ivec2(1, 1);
}

/// The farthest depth under the texels @p _first to @p _last of mip @p _mip, two each way at most.
float farthest_depth_under(sampler2D _pyramid, ivec2 _first, ivec2 _last, int _mip)
{
	return fartherDepth(fartherDepth(texelFetch(_pyramid, _first, _mip).x, texelFetch(_pyramid, ivec2(_last.x, _first.y), _mip).x),
	                    fartherDepth(texelFetch(_pyramid, ivec2(_first.x, _last.y), _mip).x, texelFetch(_pyramid, _last, _mip).x));
}

/// Whether @p _depth is farther than all of the texels @p _first to @p _last of mip @p _mip.
bool is_behind_texels(sampler2D _pyramid, ivec2 _first, ivec2 _last, int _mip, float _depth)
{
	ivec2 at = _first;
	bool is_behind = true;
	LOOP
	while(is_behind && at.y <= _last.y)
	{
		is_behind = isDepthNearer(texelFetch(_pyramid, at, _mip).x, _depth);
		at = at.x < _last.x ? ivec2(at.x + 1, at.y) : ivec2(_first.x, at.y + 1);
	}
	return is_behind;
}

#endif // FARTHEST_DEPTH_SH_HEADER_GUARD
