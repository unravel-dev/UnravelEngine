#ifndef CLUSTER_FILL_SH_HEADER_GUARD
#define CLUSTER_FILL_SH_HEADER_GUARD

/*
 * Draws small triangles of clusters without the rasterizer, into a word for each pixel of the target that holds the nearest
 * depth so far: fs_cluster_filled.eshader puts them into the target's depth. u_cluster_raster has to be declared before.
 *
 * With CLUSTER_FILL_SURFACES it draws for a camera: a second word for each pixel, after those of all depths, names the triangle
 * (CLUSTER_TRIANGLE_BITS), which the pixels of its material look up (cluster_surface.sh).
 */

/// A word a pixel, in rows from clip y -1 on: the bits of its depth, so that the nearer one is the larger word, and 0 where nothing is
/// drawn.
BUFFER_RW(s_cluster_filled, uint, 5);

#if CLUSTER_FILL_SURFACES
/// The depth of a camera grows toward it, and both are above 0.
#define CLUSTER_NEARNESS(_depth) floatBitsToUint(_depth)
#else
/// That of a shadow map falls, so its bits are turned over. Without the sign that a 0 may have.
#define CLUSTER_NEARNESS(_depth) ~floatBitsToUint(abs(_depth))
#endif

/// A triangle is small while the pixels it may cover lie in a square of so many a side.
#define CLUSTER_FILL_SIDE 8.0

/// Puts the depth of nearness @p _nearness into pixel @p _pixel, and with CLUSTER_FILL_SURFACES the triangle @p _surface, where nothing
/// nearer was drawn.
void ClusterFillPixel(uint _pixel, uint _nearness, uint _surface)
{
#if CLUSTER_FILL_SURFACES
	uint before;
	atomicFetchAndMax(s_cluster_filled[_pixel], _nearness, before);
	if(before < _nearness)
	{
		uint place = uint(u_cluster_raster[0].x) * uint(u_cluster_raster[0].y) + _pixel;
		uint surface_before;
		uint nearest;
		uint found;
		atomicFetchAndExchange(s_cluster_filled[place], _surface, surface_before);
		atomicFetchAndMax(s_cluster_filled[_pixel], _nearness, nearest);
		if(nearest != _nearness)
		{
			// A nearer one came in between: what was there may have been its triangle, so it goes back, unless that came after.
			atomicFetchCompareExchange(s_cluster_filled[place], _surface, surface_before, found);
		}
	}
#else
	atomicMax(s_cluster_filled[_pixel], _nearness);
#endif
}

/// What ClusterFill did: it left a large triangle to the rasterizer, or drew a small one or had none of its pixels to draw.
#define CLUSTER_FILL_LEFT 0
#define CLUSTER_FILL_EMPTY 1
#define CLUSTER_FILL_DRAWN 2

/// Draws the triangle @p _surface with the corners @p _a, @p _b and @p _c, in pixels, at the depths @p _depths if it is small and not
/// of the winding @p _culled_winding (ClusterCulledWinding). It has to lie in front of the eye. A pixel whose center is on a side
/// counts for both of its triangles. It counts for none beyond it: what grows loses its shape, and in a shadow map it would put the
/// surface beside it into its own shadow.
uint ClusterFill(vec2 _a, vec2 _b, vec2 _c, vec3 _depths, uint _surface, float _culled_winding)
{
	vec2 size = u_cluster_raster[0].xy;
	vec2 first = max(ceil(min(_a, min(_b, _c)) - 0.5), vec2_splat(0.0));
	vec2 last = min(floor(max(_a, max(_b, _c)) - 0.5), size - 1.0);
	vec2 steps = last - first;
	if(max(steps.x, steps.y) >= CLUSTER_FILL_SIDE)
	{
		return uint(CLUSTER_FILL_LEFT);
	}
	if(min(steps.x, steps.y) < 0.0)
	{
		return uint(CLUSTER_FILL_EMPTY);
	}
	vec2 to_b = _b - _a;
	vec2 to_c = _c - _a;
	float area = to_b.x * to_c.y - to_b.y * to_c.x;
	if(area == 0.0 || area * _culled_winding > 0.0)
	{
		return uint(CLUSTER_FILL_EMPTY);
	}
	// The shares of b and c in a pixel, and how they change from one to the next.
	float over_area = 1.0 / area;
	vec2 along_x = vec2(to_c.y, -to_b.y) * over_area;
	vec2 along_y = vec2(-to_c.x, to_b.x) * over_area;
	vec2 to_first = first + 0.5 - _a;
	vec2 row_shares = along_x * to_first.x + along_y * to_first.y;
	vec2 more_depth = _depths.yz - _depths.x;
	uint row_word = uint(first.y) * uint(size.x) + uint(first.x);
	int columns = int(steps.x);
	int rows = int(steps.y);
	for(int y = 0; y <= rows; ++y)
	{
		vec2 shares = row_shares;
		for(int x = 0; x <= columns; ++x)
		{
			if(min(shares.x, shares.y) >= 0.0 && shares.x + shares.y <= 1.0)
			{
				float depth = _depths.x + dot(shares, more_depth);
				if(depth >= 0.0 && depth <= 1.0)
				{
					ClusterFillPixel(row_word + uint(x), CLUSTER_NEARNESS(depth), _surface);
				}
			}
			shares += along_x;
		}
		row_shares += along_y;
		row_word += uint(size.x);
	}
	return uint(CLUSTER_FILL_DRAWN);
}

#endif // CLUSTER_FILL_SH_HEADER_GUARD
