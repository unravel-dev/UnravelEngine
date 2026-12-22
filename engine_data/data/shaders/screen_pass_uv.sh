#ifndef __SCREEN_PASS_UV_SH__
#define __SCREEN_PASS_UV_SH__

/// The full-resolution uv a pixel of a reduced-resolution screen pass reads: the centre of one full-resolution texel
/// inside the pixel's block. @p resolution_scale is the full size over the pass's, per axis (an odd full size gives the
/// axes different scales, neither a whole number).
///
/// The block is found with whole numbers: pixel i of a pass at 1 / D reads texel D i + floor(D / 2). Through the
/// fractional scale the read point would drift across the texels: at some pixels it falls on a texel boundary, where
/// rounding picks either side (a seam through the middle of the screen), and the share of the neighbours a filtered read
/// takes would change across the screen (moire on detailed normals). Depth fetches and filtered reads of this uv see the
/// same texel.
vec2 ScreenPassToFullResUv(vec2 pass_uv, vec2 resolution_scale, vec2 full_buffer_dim)
{
    BRANCH
    if(all(lessThan(resolution_scale, vec2_splat(1.5))))
    {
        return pass_uv;
    }
    vec2 pass_dim = full_buffer_dim / resolution_scale;
    vec2 pass_px = floor(pass_uv * pass_dim);
    pass_px = max(pass_px, vec2_splat(0.0));
    vec2 divisor = floor(resolution_scale);
    vec2 full_px = divisor * pass_px + floor(0.5 * divisor) + vec2_splat(0.5);
    return clamp(full_px / full_buffer_dim,
                 vec2_splat(1e-5), vec2_splat(1.0 - 1e-5));
}

#endif // __SCREEN_PASS_UV_SH__
