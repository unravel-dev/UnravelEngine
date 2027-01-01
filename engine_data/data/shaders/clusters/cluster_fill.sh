#ifndef CLUSTER_FILL_SH_HEADER_GUARD
#define CLUSTER_FILL_SH_HEADER_GUARD

/*
 * Draws small triangles of clusters without the rasterizer, into a word for each pixel of the target that holds the nearest
 * depth so far: fs_cluster_filled.eshader puts them into the target's depth. u_cluster_raster has to be declared before.
 */

/// A word a pixel, in rows from clip y -1 on: the bits of its depth turned over, so that the nearer one is the larger word, and 0
/// where nothing is drawn.
BUFFER_RW(s_cluster_filled, uint, 5);

/// A triangle is small while the pixels it may cover lie in a square of so many a side.
#define CLUSTER_FILL_SIDE 8.0

/// Draws the triangle with the corners @p _a, @p _b and @p _c (g_points) at the depths @p _depths if it is small and lies in front of the
/// eye. A pixel whose center is on a side counts for both of its triangles.
bool ClusterFill(vec4 _a, vec4 _b, vec4 _c, vec3 _depths)
{
	vec2 size = u_cluster_raster.xy;
	vec2 first = max(ceil(min(_a.xy, min(_b.xy, _c.xy)) - 0.5), vec2_splat(0.0));
	vec2 last = min(floor(max(_a.xy, max(_b.xy, _c.xy)) - 0.5), size - 1.0);
	vec2 steps = last - first;
	if(min(_a.z, min(_b.z, _c.z)) <= 0.0 || max(steps.x, steps.y) >= CLUSTER_FILL_SIDE)
	{
		return false;
	}
	vec2 to_b = _b.xy - _a.xy;
	vec2 to_c = _c.xy - _a.xy;
	float area = to_b.x * to_c.y - to_b.y * to_c.x;
	if(area == 0.0)
	{
		return true;
	}
	// The shares of b and c in a pixel, and how they change from one to the next.
	float over_area = 1.0 / area;
	vec2 along_x = vec2(to_c.y, -to_b.y) * over_area;
	vec2 along_y = vec2(-to_c.x, to_b.x) * over_area;
	vec2 to_first = first + 0.5 - _a.xy;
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
					// Without the sign that a 0 may have.
					atomicMax(s_cluster_filled[row_word + uint(x)], ~floatBitsToUint(abs(depth)));
				}
			}
			shares += along_x;
		}
		row_shares += along_y;
		row_word += uint(size.x);
	}
	return true;
}

#endif // CLUSTER_FILL_SH_HEADER_GUARD
