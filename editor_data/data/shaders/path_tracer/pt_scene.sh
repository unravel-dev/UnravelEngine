#ifndef PT_SCENE_SH_HEADER_GUARD
#define PT_SCENE_SH_HEADER_GUARD

/*
 * The scene the path tracer's kernels trace: its own triangles through the tracing library (tracing/rt_world.sh), at
 * stages 0 to 2, and what a surface passes of what is behind it.
 */

#define RT_WORLD_BACKEND RT_BACKEND_TRIANGLES
#include "tracing/rt_world.sh"

/// A distance no ray reaches.
#define PT_FAR 3.0e38

/// Whether a surface of blend @p blend (RT_BLEND_*) is one of the G-buffer's, which covers what is behind it where it is
/// not clipped.
bool pt_is_in_g_buffer(uint blend)
{
    return blend <= RT_BLEND_DITHERED;
}

/**
 * What a surface of blend @p blend (RT_BLEND_*) that is there by @p coverage, of colour @p color, passes of what is
 * behind it, on average over the paths that meet it (cs_pt_shade.eshader's pt_choose): a G-buffer surface all where it
 * is clipped and nothing elsewhere, a translucent or premultiplied one what its coverage leaves, an additive one all,
 * a modulating one all tinted by its colour where it covers.
 */
vec3 pt_mean_passed(uint blend, float coverage, vec3 color)
{
    vec3 passed = vec3_splat(1.0 - coverage);
    if(pt_is_in_g_buffer(blend))
    {
        passed = vec3_splat(coverage >= 0.5 ? 0.0 : 1.0);
    }
    else if(blend == RT_BLEND_ADDITIVE)
    {
        passed = vec3_splat(1.0);
    }
    else if(blend == RT_BLEND_MODULATE)
    {
        passed = mix(vec3_splat(1.0), color, coverage);
    }
    return passed;
}

#endif // PT_SCENE_SH_HEADER_GUARD
