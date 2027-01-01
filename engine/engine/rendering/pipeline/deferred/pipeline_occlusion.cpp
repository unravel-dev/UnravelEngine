#include "pipeline_internal.h"

#include <engine/rendering/occlusion_pyramid.h>
#include <engine/rendering/pipeline/passes/cluster_pass.h>

#include <array>

namespace unravel
{
namespace rendering
{
namespace
{

/// The render view's data and texture of the pyramid its last frame left (occlusion_pyramid).
constexpr const char* OCCLUSION_PYRAMID_DATA = "OCCLUSION_PYRAMID";
constexpr const char* OCCLUSION_PYRAMID_TEXTURE = "OCCLUSION_PYRAMID";
/// The texture of a phase before others that test too: until the last of them, what the last frame left is tested against.
constexpr const char* OCCLUSION_PHASE_TEXTURE = "OCCLUSION_PHASE_PYRAMID";

/// The views a phase of the G-buffer makes to test occlusion (deferred::occlusion_test).
constexpr bgfx::ViewId OCCLUSION_VIEW_COUNT = 4;

} // namespace

auto deferred::find_occlusion_pyramid(const gfx::render_view& rview) -> const occlusion_pyramid*
{
    return rview.data().try_get<occlusion_pyramid>(OCCLUSION_PYRAMID_DATA);
}

auto deferred::begin_occlusion_test(const run_context& run, const cluster_pass* clusters, bool draws_foliage) -> occlusion_test
{
    const bool tests_clusters = clusters != nullptr && clusters->can_test_occlusion();
    if(!run.is_camera_run() || !(tests_clusters || (draws_foliage && can_test_foliage_occlusion())))
    {
        return {};
    }
    const auto* pyramid = find_occlusion_pyramid(run.culling.rview);
    if(!run.culls_for_render_camera())
    {
        const bool is_current = pyramid != nullptr && gfx::get_render_frame() - pyramid->frame <= run.culling.max_depth_age;
        return {.input = {.pyramid = is_current ? pyramid : nullptr}};
    }
    if(has_run_pyramid_)
    {
        // Seen from the same place in the same frame: what it hides is hidden for good.
        return {.input = {.pyramid = pyramid}};
    }
    // The views must follow the G-buffer view's in one frame: ids running out between them would flush it.
    if(gfx::render_pass::get_passes_left() < OCCLUSION_VIEW_COUNT)
    {
        return {};
    }
    occlusion_test test;
    // What another place saw hides at random, more than the second pass may have room to bring back.
    test.input.pyramid = has_camera_cut(run.render_cam) ? nullptr : pyramid;
    test.input.has_second_pass = test.input.pyramid != nullptr;
    test.pyramid_generate = gfx::render_pass("Hi-Z/Farthest Generate").id;
    test.pyramid_downsample = gfx::render_pass("Hi-Z/Farthest Downsample").id;
    if(test.input.has_second_pass)
    {
        test.cull = gfx::render_pass("G-Buffer/Revealed Cull").id;
        // finish_occlusion_test() binds it once it is known that something is drawn into it, but what is submitted before is
        // ordered by the mode.
        const gfx::render_pass draws("G-Buffer/Revealed");
        bgfx::setViewMode(draws.id, bgfx::ViewMode::Sequential);
        test.draws = draws.id;
    }
    return test;
}

void deferred::finish_occlusion_test(const run_context& run, const occlusion_test& test, cluster_pass* clusters, bool keeps_pyramid)
{
    // The pyramid for the next frame serves what any phase tested, another one the second pass of its own phase alone.
    const bool has_tested =
        has_culled_foliage() || (clusters != nullptr && (keeps_pyramid ? clusters->has_draws() : clusters->has_phase_draws()));
    const bool has_reader = keeps_pyramid || test.input.has_second_pass;
    if(!test.builds_pyramid() || !has_tested || !has_reader)
    {
        return;
    }
    APP_SCOPE_PERF("Rendering/Occlusion Pyramid");
    const auto desc = hiz_pass::get_farthest_desc(run.render_size);
    const auto& texture = keeps_pyramid ? run.rview.tex_acquire(OCCLUSION_PYRAMID_TEXTURE, desc)
                                        : run.rview.tex_acquire_transient(OCCLUSION_PHASE_TEXTURE, desc);
    const occlusion_pyramid built = build_occlusion_pyramid(run, test, texture);
    const occlusion_pyramid* pyramid = built.texture ? &built : nullptr;
    if(keeps_pyramid && pyramid != nullptr)
    {
        run.rview.data().get_or_emplace<occlusion_pyramid>(OCCLUSION_PYRAMID_DATA) = built;
        has_run_pyramid_ = true;
    }
    if(test.input.has_second_pass)
    {
        gfx::render_pass draws(test.draws, "G-Buffer/Revealed");
        bind_g_buffer_view(run, draws);
        dispatch_foliage_second_pass(run, test.cull, pyramid);
        if(clusters != nullptr)
        {
            clusters->dispatch_revealed(test.cull, pyramid);
        }
    }
}

auto deferred::build_occlusion_pyramid(const run_context& run, const occlusion_test& test, const gfx::texture::ptr& texture) -> occlusion_pyramid
{
    const auto& gbuffer = run.rview.fbo_find("GBUFFER");
    if(!gbuffer)
    {
        return {};
    }
    return ::unravel::build_occlusion_pyramid(hiz_pass_,
                                              run.rview,
                                              {.depth = gbuffer->get_texture(4),
                                               .view_proj = run.render_cam.get_view_projection_relative().get_matrix(),
                                               .eye = run.render_cam.get_position()},
                                              texture,
                                              {test.pyramid_generate, test.pyramid_downsample});
}

auto deferred::build_farthest_depth(gfx::render_view& rview,
                                    const gfx::texture::ptr& depth,
                                    const gfx::texture::ptr& pyramid,
                                    const std::array<bgfx::ViewId, 2>& views) -> bool
{
    hiz_pass::run_params params;
    params.depth_buffer = depth;
    params.output_hiz = pyramid;
    params.holds = hiz_pass::reduction::farthest;
    params.views = views;
    return hiz_pass_.run(rview, params);
}

auto deferred::find_farthest_depth(gfx::render_view& rview,
                                   const gfx::texture::ptr& depth,
                                   const std::array<bgfx::ViewId, 2>& views) -> gfx::texture::ptr
{
    // What is drawn after the pyramid only brings the depth nearer, so a cell behind its farthest depth is behind the
    // final depth too.
    if(const auto* occlusion = find_occlusion_pyramid(rview))
    {
        return occlusion->texture;
    }
    if(!depth)
    {
        return {};
    }
    const auto& pyramid = rview.tex_acquire_transient(
        "FARTHEST_DEPTH",
        hiz_pass::get_farthest_desc(depth->get_size()));
    return build_farthest_depth(rview, depth, pyramid, views) ? pyramid : gfx::texture::ptr{};
}

void deferred::drop_stale_occlusion(const run_context& run) const
{
    const auto* pyramid = find_occlusion_pyramid(run.rview);
    if(run.is_camera_run() && pyramid != nullptr && pyramid->frame != gfx::get_render_frame())
    {
        run.rview.data().remove(OCCLUSION_PYRAMID_DATA);
    }
}

auto deferred::reads_culling_depth() const -> bool
{
    const bool draws_clusters = cluster_pass_ != nullptr && cluster_pass_->can_test_occlusion() && stats_.clusters.submeshes > 0;
    return draws_clusters || can_test_foliage_occlusion();
}

void deferred::hold_culling_depth(gfx::render_view& from, gfx::render_view& to) const
{
    const auto* pyramid = find_occlusion_pyramid(from);
    if(pyramid == nullptr)
    {
        return;
    }
    to.data().get_or_emplace<occlusion_pyramid>(OCCLUSION_PYRAMID_DATA) = *pyramid;
    from.data().remove(OCCLUSION_PYRAMID_DATA);
    from.tex_remove(OCCLUSION_PYRAMID_TEXTURE);
}

} // namespace rendering
} // namespace unravel
