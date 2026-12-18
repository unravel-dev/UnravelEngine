#include "coverage_alpha_pass.h"
#include "pass_helpers.h"

#include <engine/assets/asset_manager.h>
#include <graphics/graphics.h>
#include <graphics/render_pass.h>
#include <graphics/texture.h>

namespace unravel
{
namespace
{
/// The weight of a jittered frame's share in the average: temporal AA's own weight for a still pixel, 0.05, doubled,
/// since the 3x3 neighbourhood keeps the average from lagging but next to an edge.
constexpr float COVERAGE_FRAME_WEIGHT = 0.1f;

/// The view's average of the shares of past frames.
constexpr const char* COVERAGE_HISTORY_KEY = "COVERAGE_HISTORY";

constexpr uint32_t COVERAGE_POINT_SAMPLING = BGFX_SAMPLER_POINT | BGFX_SAMPLER_UVW_CLAMP;
} // namespace

auto coverage_alpha_pass::init(rtti::context& ctx) -> bool
{
    auto& am = ctx.get_cached<asset_manager>();
    auto vs_clip_quad = am.get_asset<gfx::shader>("engine:/data/shaders/vs_clip_quad.eshader");
    auto fs_coverage_alpha = am.get_asset<gfx::shader>("engine:/data/shaders/fs_coverage_alpha.eshader");
    // Uniforms are cached before the programs are created (GL >= 400 contract).
    resolve_program_.cache_uniforms();
    resolve_program_.program = std::make_unique<gpu_program>(vs_clip_quad, fs_coverage_alpha);
    apply_program_.share_sampler = "s_coverage";
    apply_program_.cache_uniforms();
    apply_program_.program = std::make_unique<gpu_program>(vs_clip_quad, "window", fs_coverage_alpha, "apply");
    depth_apply_program_.share_sampler = "s_depth";
    depth_apply_program_.cache_uniforms();
    depth_apply_program_.program =
        std::make_unique<gpu_program>(vs_clip_quad, "window", fs_coverage_alpha, "apply_depth");
    return resolve_program_.program->is_valid() && apply_program_.program->is_valid() &&
           depth_apply_program_.program->is_valid();
}

void coverage_alpha_pass::run(gfx::render_view& rview, const run_params& params)
{
    if(!params.depth || !params.output || !params.output->get_texture())
    {
        return;
    }
    if(!params.jitter_ndc)
    {
        // Without the jitter the share is each pixel's own texel: there is no average to keep.
        release_resources(rview);
        const auto color = copy_output_color(rview, params.output);
        apply(depth_apply_program_, params.depth, COVERAGE_POINT_SAMPLING, color, params.output);
        return;
    }
    if(const auto coverage = resolve_coverage(rview, params, *params.jitter_ndc))
    {
        const auto color = copy_output_color(rview, params.output);
        apply(apply_program_, coverage, BGFX_SAMPLER_UVW_CLAMP, color, params.output);
    }
}

void coverage_alpha_pass::release_resources(gfx::render_view& rview)
{
    rview.tex_remove(COVERAGE_HISTORY_KEY);
}

auto coverage_alpha_pass::resolve_coverage(gfx::render_view& rview,
                                           const run_params& params,
                                           const math::vec2& jitter_ndc) -> gfx::texture::ptr
{
    if(!begin_program(resolve_program_.program))
    {
        return nullptr;
    }
    const auto size = params.depth->get_size();
    // A new history holds nothing yet: this frame's share is the whole average.
    float frame_weight = COVERAGE_FRAME_WEIGHT;
    const auto& history = rview.tex_acquire(COVERAGE_HISTORY_KEY,
                                            {.size = size,
                                             .format = bgfx::TextureFormat::R8,
                                             .flags = BGFX_TEXTURE_BLIT_DST | COVERAGE_POINT_SAMPLING},
                                            [&](const gfx::texture::ptr& /*created*/)
                                            {
                                                frame_weight = 1.0f;
                                            });
    const auto& coverage = rview.tex_acquire_transient(
        "COVERAGE",
        {.size = size, .format = bgfx::TextureFormat::R8, .flags = BGFX_TEXTURE_RT | BGFX_SAMPLER_UVW_CLAMP});
    {
        gfx::render_pass pass("Coverage Alpha/Resolve");
        pass.bind(rview.fbo_acquire_transient("COVERAGE", {coverage}).get());
        // Every pixel is written: a clear instead of a load spares a tile-based GPU reading the old contents.
        pass.clear(BGFX_CLEAR_COLOR, 0, 1.0f, 0);
        gfx::set_texture(resolve_program_.s_depth, 0, params.depth, COVERAGE_POINT_SAMPLING);
        gfx::set_texture(resolve_program_.s_coverage_history, 1, history, COVERAGE_POINT_SAMPLING);
        const float coverage_params[4] = {frame_weight, jitter_ndc.x, jitter_ndc.y, 0.0f};
        gfx::set_uniform(resolve_program_.u_coverage_params, coverage_params);
        bgfx::setState(gfx::clip_quad(1.0f) | BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
        bgfx::submit(pass.id, resolve_program_.program->native_handle());
        bgfx::setState(BGFX_STATE_DEFAULT);
        resolve_program_.program->end();
    }
    {
        // Next frame's history; a view runs its blits before its draws, so the copy takes a view of its own.
        gfx::render_pass pass("Coverage Alpha/History");
        bgfx::blit(pass.id,
                   bgfx::TextureRegion{.handle = history->native_handle()},
                   bgfx::TextureRegion{.handle = coverage->native_handle()});
    }
    return coverage;
}

auto coverage_alpha_pass::copy_output_color(gfx::render_view& rview, const gfx::frame_buffer::ptr& output)
    -> gfx::texture::ptr
{
    const auto& source = output->get_texture();
    const auto& copy = rview.tex_acquire_transient(
        "COVERAGE_COLOR",
        {.size = source->get_size(),
         .format = static_cast<bgfx::TextureFormat::Enum>(source->info.format),
         .flags = BGFX_TEXTURE_BLIT_DST | COVERAGE_POINT_SAMPLING});
    // The apply step reads the colour while it writes the output; a view of its own runs the copy before it.
    gfx::render_pass pass("Coverage Alpha/Copy Colour");
    bgfx::blit(pass.id,
               bgfx::TextureRegion{.handle = copy->native_handle()},
               bgfx::TextureRegion{.handle = source->native_handle()});
    return copy;
}

void coverage_alpha_pass::apply(apply_program& program,
                                const gfx::texture::ptr& share,
                                uint32_t share_sampling,
                                const gfx::texture::ptr& color,
                                const gfx::frame_buffer::ptr& output)
{
    if(!begin_program(program.program))
    {
        return;
    }
    gfx::render_pass pass("Coverage Alpha/Apply");
    pass.bind(output.get());
    // Every pixel is written: a clear instead of a load spares a tile-based GPU reading the old contents.
    pass.clear(BGFX_CLEAR_COLOR, 0, 1.0f, 0);
    gfx::set_texture(program.s_share, 0, share, share_sampling);
    gfx::set_texture(program.s_color, 1, color, COVERAGE_POINT_SAMPLING);
    bgfx::setState(gfx::clip_quad(1.0f) | BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
    bgfx::submit(pass.id, program.program->native_handle());
    bgfx::setState(BGFX_STATE_DEFAULT);
    program.program->end();
}

} // namespace unravel
