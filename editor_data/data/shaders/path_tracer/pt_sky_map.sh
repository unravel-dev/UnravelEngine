#ifndef PT_SKY_MAP_SH_HEADER_GUARD
#define PT_SKY_MAP_SH_HEADER_GUARD

/*
 * The path tracer's sky map: where the sky's light comes from, for drawing directions toward it
 * (cs_pt_sky_map.eshader builds it, cs_pt_shade.eshader draws from it). A texel of the equal-area octahedral map
 * (gi/gi_equal_area_mapping.sh, PT_SKY_MAP_SIZE^2 texels of equal solid angle) holds the mean luminance of the sky over
 * PT_SKY_MAP_SUBSAMPLES^2 of its directions; the levels above it hold the sums of 2x2 cells, up to the whole map.
 *
 * The map is a buffer of vec4, each the four cells of one level under one cell of the level above, in the order
 * (0, 0), (1, 0), (0, 1), (1, 1). A level's cells are numbered in Morton order (pt_sky_map_cell), so the cells under
 * cell c are the vec4 c of the next level's run of vec4. Level k (1 to PT_SKY_MAP_LEVELS, the finest last) starts at
 * pt_sky_map_level_start(k); the vec4 PT_SKY_MAP_TOTAL after them holds the whole map's sum in x and, in y, 1 where the
 * sky is drawn as a light, 0 where it is not. The vec4 from PT_SKY_MAP_MOMENTS on, one for each group of the build's
 * default variant, hold the sums over the group's texels that the build decides from (cs_pt_sky_map.eshader).
 *
 * The sky is drawn as a light where that draws a surface facing up with much less noise than the BxDF's own rays do
 * (cosine-weighted for a diffuse one): a sky whose light is concentrated, such as a sun in an HDR cubemap. A smooth
 * sky (a clear Perez sky without its sun disc) the cosine-weighted rays find about as well as the map, and drawing it
 * as a light then costs a shadow ray at most surfaces for no less noise. Either way the image is the same: the
 * scattered rays that escape take the sky's whole light where it is not drawn, and at the last bounce, where no ray
 * scatters on, it is always drawn.
 */

/// The levels under the whole map, the texels a side of the finest one, and the directions a side of a texel its
/// luminance is the mean of.
#define PT_SKY_MAP_LEVELS 8u
#define PT_SKY_MAP_SIZE (1u << PT_SKY_MAP_LEVELS)
#define PT_SKY_MAP_SUBSAMPLES 4u
/// The vec4 of the levels, (4^PT_SKY_MAP_LEVELS - 1) / 3; the whole map's sum is the next one.
#define PT_SKY_MAP_TOTAL (((1u << (2u * PT_SKY_MAP_LEVELS)) - 1u) / 3u)
/// The solid angle of a texel of the finest level: the sphere over the texels.
#define PT_SKY_MAP_TEXEL_SOLID_ANGLE (4.0 * PI / float(PT_SKY_MAP_SIZE * PT_SKY_MAP_SIZE))
/// Where the kernels bind the map.
#define PT_SKY_MAP_STAGE 15
/// Where the sums the build decides from start, after the whole map's sum.
#define PT_SKY_MAP_MOMENTS (PT_SKY_MAP_TOTAL + 1u)

/// The first vec4 of level @p level (1 to PT_SKY_MAP_LEVELS): the 4^(level - 1) vec4 of the levels above come first.
uint pt_sky_map_level_start(uint level)
{
    return ((1u << (2u * (level - 1u))) - 1u) / 3u;
}

/// The low 8 bits of @p bits spread to the even bits.
uint pt_spread_bits(uint bits)
{
    bits &= 0xffu;
    bits = (bits | (bits << 4u)) & 0x0f0fu;
    bits = (bits | (bits << 2u)) & 0x3333u;
    bits = (bits | (bits << 1u)) & 0x5555u;
    return bits;
}

/// The even bits of @p bits gathered into the low 8: the inverse of pt_spread_bits.
uint pt_gather_bits(uint bits)
{
    bits &= 0x5555u;
    bits = (bits | (bits >> 1u)) & 0x3333u;
    bits = (bits | (bits >> 2u)) & 0x0f0fu;
    bits = (bits | (bits >> 4u)) & 0x00ffu;
    return bits;
}

/// The Morton number of the cell at @p texel of a level: the bits of x and y interleaved, x's in the even ones.
uint pt_sky_map_cell(uvec2 texel)
{
    return pt_spread_bits(texel.x) | (pt_spread_bits(texel.y) << 1u);
}

/// The texel of the cell of Morton number @p cell.
uvec2 pt_sky_map_texel(uint cell)
{
    return uvec2(pt_gather_bits(cell), pt_gather_bits(cell >> 1u));
}

#endif // PT_SKY_MAP_SH_HEADER_GUARD
