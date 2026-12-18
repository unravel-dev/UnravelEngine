#pragma once

#include <engine/rendering/gpu_program.h>
#include <graphics/frame_buffer.h>
#include <graphics/render_view.h>
#include <hpp/optional.hpp>
#include <math/math.h>

namespace unravel
{

/**
 * @brief Writes the share of each pixel the scene covers as the alpha of a view's finished image, with the colour
 * premultiplied by it in display values: a camera's Transparent background.
 *
 * The share comes from the scene's depth. Temporal AA moves the depth by under a pixel each frame: each frame's share
 * is rebuilt around the pixel's unjittered centre with temporal AA's own filter and averaged over frames (a history
 * kept in the view), so the alpha's edge is the one temporal AA gives the colour. The average stays within what the
 * pixel's 3x3 neighbourhood covers that frame, so it lags only next to an edge. Without the jitter the share is the
 * pixel's own texel, read straight from the depth, and the view keeps no history.
 *
 * The colour was antialiased in linear light over black, then encoded for display, while a screen or a UI blends
 * display values; the pass premultiplies the light the share covers again in display values, and keeps the light
 * beyond it (glow over the empty background) as it is. Runs after every pass that writes the image.
 */
class coverage_alpha_pass
{
public:
    struct run_params
    {
        /// The scene's depth at the render size.
        gfx::texture::ptr depth;
        /// The view's finished image, holding display values, which the pass rewrites.
        gfx::frame_buffer::ptr output;
        /// This frame's temporal AA jitter, as the NDC offset the projection carries (camera::get_aa_data().zw); empty
        /// when nothing jitters the depth, which then gives the share alone, with no average.
        hpp::optional<math::vec2> jitter_ndc;
    };

    /// Loads the programs; called once, after bgfx and the asset manager are up.
    auto init(rtti::context& ctx) -> bool;

    void run(gfx::render_view& rview, const run_params& params);

    /// Drops the history @p rview keeps for the average: its camera's background is no longer Transparent, or
    /// nothing jitters its depth.
    static void release_resources(gfx::render_view& rview);

private:
    struct resolve_program : uniforms_cache
    {
        void cache_uniforms()
        {
            cache_uniform(program.get(), s_depth, "s_depth", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_coverage_history, "s_coverage_history", bgfx::UniformType::Sampler);
            cache_uniform(program.get(), u_coverage_params, "u_coverage_params", bgfx::UniformType::Vec4);
        }

        gfx::program::uniform_ptr s_depth;
        gfx::program::uniform_ptr s_coverage_history;
        gfx::program::uniform_ptr u_coverage_params;
        std::unique_ptr<gpu_program> program;
    };

    /// A program that writes the output from a share and the output's colour.
    struct apply_program : uniforms_cache
    {
        void cache_uniforms()
        {
            cache_uniform(program.get(), s_share, share_sampler, bgfx::UniformType::Sampler);
            cache_uniform(program.get(), s_color, "s_color", bgfx::UniformType::Sampler);
        }

        /// The sampler the program reads the share from: the average (s_coverage) or the depth (s_depth).
        const char* share_sampler = "";
        gfx::program::uniform_ptr s_share;
        gfx::program::uniform_ptr s_color;
        std::unique_ptr<gpu_program> program;
    };

    /// This frame's share of each pixel, averaged with the view's history, which it then replaces; null when the
    /// program is not loaded.
    auto resolve_coverage(gfx::render_view& rview, const run_params& params, const math::vec2& jitter_ndc)
        -> gfx::texture::ptr;
    /// A copy of @p output's colour, which the apply step reads while it writes the output.
    static auto copy_output_color(gfx::render_view& rview, const gfx::frame_buffer::ptr& output)
        -> gfx::texture::ptr;
    /// Writes @p output from @p share (read with @p share_sampling) and @p color, through @p program.
    static void apply(apply_program& program,
                      const gfx::texture::ptr& share,
                      uint32_t share_sampling,
                      const gfx::texture::ptr& color,
                      const gfx::frame_buffer::ptr& output);

    resolve_program resolve_program_;
    apply_program apply_program_;
    apply_program depth_apply_program_;
};

} // namespace unravel
