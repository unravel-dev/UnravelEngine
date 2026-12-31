#pragma once

#include <engine/rendering/gpu_program.h>

#include <graphics/texture.h>
#include <math/math.h>

#include <cstdint>

namespace unravel
{

/// The farthest depth of a view under each texel, in mips (hiz_pass with run_params::farthest), and how the depth it was built
/// from was drawn: what lies behind it is hidden from that view.
struct occlusion_pyramid
{
    gfx::texture::ptr texture;
    /// The view-projection of offsets from @ref eye the depth was drawn with.
    math::mat4 view_proj{1.0f};
    math::vec3 eye{0.0f};
    /// The render frame it was drawn in.
    uint64_t frame = 0;
};

/// What hides things from the first pass of a view that tests occlusion.
struct occlusion_input
{
    /// What the view saw last; null hides nothing.
    const occlusion_pyramid* pyramid = nullptr;
    /// Whether a second pass follows, so that what is hidden no more is drawn in the same frame. None does without a pyramid.
    bool has_second_pass = false;
};

/// What occlusion.sh reads: a compute program that includes it takes the pyramid it tests against from here.
struct occlusion_uniforms : uniforms_cache
{
    /// Call before the programs that read them are made: the OpenGL renderer wires a program's uniforms at link time.
    void cache_uniforms();
    /// Sets @p pyramid, or null for one that hides nothing, for tests of positions that are offsets from @p origin.
    void bind(const occlusion_pyramid* pyramid, const math::vec3& origin) const;

    gfx::program::uniform_ptr u_occlusion;
    gfx::program::uniform_ptr s_occlusion_pyramid;
};

} // namespace unravel
