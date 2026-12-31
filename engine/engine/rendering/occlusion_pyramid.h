#pragma once

#include <engine/rendering/gpu_program.h>
#include <engine/rendering/pipeline/passes/hiz_pass.h>

#include <graphics/render_view.h>
#include <graphics/texture.h>
#include <math/math.h>

#include <array>
#include <cstdint>

namespace unravel
{

/// The farthest depth of a view under each texel, in mips (hiz_pass::reduction::farthest), and how the depth it was built from was
/// drawn: what lies behind it is hidden from that view.
struct occlusion_pyramid
{
    gfx::texture::ptr texture;
    /// The view-projection of offsets from @ref eye the depth was drawn with, to a depth that is reversed.
    math::mat4 view_proj{1.0f};
    math::vec3 eye{0.0f};
    /// The render frame it was drawn in.
    uint64_t frame = 0;
};

/// A depth to build an occlusion_pyramid from.
struct occlusion_source
{
    hiz_pass::depth_source depth;
    /// Whether the depth is not reversed, a shadow map's.
    bool is_standard_depth = false;
    /// The view-projection of offsets from @ref eye it was drawn with.
    math::mat4 view_proj{1.0f};
    math::vec3 eye{0.0f};
};

/// Builds with @p pass the pyramid of @p source in @p texture, one of hiz_pass::get_farthest_desc(), in the views @p views
/// (hiz_pass::run_params::views). Without a texture where it cannot.
auto build_occlusion_pyramid(hiz_pass& pass,
                             gfx::render_view& rview,
                             const occlusion_source& source,
                             const gfx::texture::ptr& texture,
                             const std::array<bgfx::ViewId, 2>& views) -> occlusion_pyramid;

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
