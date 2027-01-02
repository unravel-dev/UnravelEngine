#include "pipeline_internal.h"
#include <engine/rendering/ecs/systems/reflection_probe_system.h>

#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/material_graph/material_graph_library.h>
#include <engine/rendering/pipeline/passes/cluster_pass.h>
#include <engine/rendering/render_feature_support.h>

#include <algorithm>

#include <utility>

namespace unravel
{
namespace
{
namespace ANONYMOUS
{
using namespace rendering::deferred_detail;

} // namespace ANONYMOUS
} // namespace

namespace rendering
{

namespace
{
auto get_default_depth_format() -> bgfx::TextureFormat::Enum
{
    return bgfx::TextureFormat::D32F;
}

// run_pipeline_impl takes const camera& for reads; jitter only touches projection jitter state.
void apply_pipeline_taa_jitter_to_camera(const camera& view_camera,
                                         const usize32_t& viewport_size,
                                         const pipeline::run_params& params)
{
    camera& cam = const_cast<camera&>(view_camera);
    if(params.apply_taa_params)
    {
        params.apply_taa_params(cam, viewport_size);
    }
    else
    {
        cam.set_aa_data(viewport_size, 0u, 1u);
    }
    // With the frame's jitter final, record this frame's matrices; last frame's recording
    // becomes the camera's get_prev_* set (frame-stamped - a second run of the same camera
    // in one frame is a no-op). This is the ONE place previous matrices are maintained.
    cam.record_current_matrices();
}

/**
 * @brief Whether the scene's depth outlasts the run: a camera run at its output's size that keeps a depth for its
 * output (run_params::needs_output_depth) gives it the scene's own, in OBUFFER_DEPTH, which what draws over the
 * finished image after the run reads.
 */
auto scene_depth_outlasts_run(const pipeline::run_params& params, const usize32_t& viewport_size, const usize32_t& render_size)
    -> bool
{
    return is_camera_run(params) && params.needs_output_depth && render_size == viewport_size;
}

/// The scene's depth when its stencil counts surfaces (deferred::counts_surface_overdraw).
constexpr auto SURFACE_COUNT_DEPTH_FORMAT = bgfx::TextureFormat::D32FS8;

/// The scene's depth, which the G-buffer, the light buffer and the output's depth attach. It lasts for the run
/// unless it outlasts it (scene_depth_outlasts_run).
auto acquire_scene_depth(gfx::render_view& rview,
                         const usize32_t& render_size,
                         bool outlasts_run,
                         bgfx::TextureFormat::Enum format) -> const gfx::texture::ptr&
{
    const gfx::texture_desc desc{.size = render_size, .format = format, .flags = BGFX_TEXTURE_RT};
    if(outlasts_run)
    {
        return rview.tex_acquire("DEPTH", desc);
    }
    rview.tex_remove("DEPTH");
    return rview.tex_acquire_transient("DEPTH", desc);
}

auto create_or_resize_g_buffer(gfx::render_view& rview,
                               const usize32_t& render_size,
                               const pipeline::run_params& params,
                               const gfx::texture::ptr& depth) -> const gfx::frame_buffer::ptr&
{
    const auto format = wants_hdr_buffers(params) ? get_default_hdr_format() : get_default_format();
    // sRGB: the base colour is stored encoded and every reader gets it decoded by the texture unit (EncodeGBuffer).
    const auto& tex0 = rview.tex_acquire_transient(
        "GBUFFER_0",
        {.size = render_size, .format = get_default_format(), .flags = BGFX_TEXTURE_RT | BGFX_TEXTURE_SRGB});
    // Point-sampled: octahedral normals do not average. The direction -z lies at all four corners of the encoding, so a
    // filtered read between two texels near it can decode to +z.
    const auto& tex1 = rview.tex_acquire_transient(
        "GBUFFER_1",
        {.size = render_size, .format = format, .flags = BGFX_TEXTURE_RT | BGFX_SAMPLER_POINT});
    const auto& tex2 = rview.tex_acquire_transient(
        "GBUFFER_2",
        {.size = render_size, .format = get_light_target_format(params), .flags = BGFX_TEXTURE_RT});
    const auto& tex3 = rview.tex_acquire_transient(
        "GBUFFER_3",
        {.size = render_size, .format = get_default_format(), .flags = BGFX_TEXTURE_RT});

    const auto& fbo = rview.fbo_acquire_transient("GBUFFER", {tex0, tex1, tex2, tex3, depth});

    if(params.limits.subsurface)
    {
        return fbo;
    }
    // Without subsurface the G-buffer pass leaves the fourth target out: one less to write per pixel. Whatever samples
    // it still reads black, which this clear gives it.
    rview.fbo_acquire_transient("GBUFFER_NO_SUBSURFACE", {tex0, tex1, tex2, depth});
    gfx::render_pass clear_pass("G-Buffer/Clear Subsurface");
    clear_pass.bind(rview.fbo_acquire_transient("GBUFFER_3_CLEAR", {tex3}).get());
    clear_pass.clear(BGFX_CLEAR_COLOR, 0, 1.0f, 0);

    return fbo;
}

auto create_or_resize_l_buffer(gfx::render_view& rview,
                               const usize32_t& render_size,
                               const pipeline::run_params& params,
                               const gfx::texture::ptr& depth) -> const gfx::frame_buffer::ptr&
{
    const auto& tex = rview.tex_acquire_transient(
        "LBUFFER",
        {.size = render_size, .format = get_light_target_format(params), .flags = BGFX_TEXTURE_RT});
    rview.fbo_acquire_transient("LBUFFER_DEPTH", {tex, depth});
    return rview.fbo_acquire_transient("LBUFFER", {tex});
}

/// The size a run renders its scene at: a camera run's render resolution (its viewport's size unless set) at its
/// render scale (get_view_render_size); every other run renders at its viewport's size.
auto get_run_render_size(const usize32_t& viewport_size, const pipeline::run_params& params) -> usize32_t
{
    return is_camera_run(params) ? get_view_render_size(viewport_size, params.render_resolution, params.render_scale) : viewport_size;
}

/// The output's color at the viewport's size; acquire_scene_output attaches the scene's depth to it.
auto create_or_resize_o_buffer(gfx::render_view& rview, const usize32_t& viewport_size) -> const gfx::frame_buffer::ptr&
{
    const auto& tex = rview.tex_acquire("OBUFFER",
                                        {.size = viewport_size,
                                         .format = get_default_format(),
                                         .flags = BGFX_TEXTURE_RT});

    auto& fbo = rview.fbo_acquire("OBUFFER");
    if(gfx::needs_recreate(fbo, {tex}))
    {
        fbo.reset();
        fbo = std::make_shared<gfx::frame_buffer>();
        fbo->populate({tex});
    }

    return fbo;
}

/// Where a camera run finishes its scene: the passes after the post-processing chain draw into it.
struct scene_output
{
    /// The finished scene's color.
    gfx::frame_buffer::ptr color;
    /// The same color with the scene's depth attached.
    gfx::frame_buffer::ptr color_depth;
    /// A scaled run's output with a depth of its own at the output's size (OBUFFER_DEPTH), which the upscale
    /// fills with the scene's depth; null unless the run asks for it (run_params::needs_output_depth).
    gfx::frame_buffer::ptr output_depth;
};

/// The depth a scaled run gives its output, at the output's size, for the overlays drawn over it.
auto acquire_output_depth(gfx::render_view& rview, const gfx::frame_buffer::ptr& output, const usize32_t& viewport_size)
    -> const gfx::frame_buffer::ptr&
{
    const auto& depth = rview.tex_acquire("OUTPUT_DEPTH",
                                          {.size = viewport_size, .format = bgfx::TextureFormat::D32F, .flags = BGFX_TEXTURE_RT});
    auto& output_depth = rview.fbo_acquire("OBUFFER_DEPTH");
    if(gfx::needs_recreate(output_depth, {output->get_texture(), depth}))
    {
        output_depth.reset();
        output_depth = std::make_shared<gfx::frame_buffer>();
        output_depth->populate({output->get_texture(), depth});
    }
    return output_depth;
}

/**
 * @brief The scene output of a camera run rendering at `render_size` into `output`.
 *
 * At the output's size the run finishes in the output itself. A scaled run finishes in SCALED_OBUFFER, at the
 * render size like the rest of its targets, which the pipeline resamples into the output last; its targets last
 * for the run only.
 * @param needs_output_depth The output keeps a depth at its size after the run, OBUFFER_DEPTH: the scene's own at
 * the output's size, one the upscale fills otherwise (run_params::needs_output_depth). Without it the output's depth
 * at its size lasts for the run, and a scaled run's output has none.
 */
auto acquire_scene_output(gfx::render_view& rview,
                          const gfx::frame_buffer::ptr& output,
                          const usize32_t& viewport_size,
                          const usize32_t& render_size,
                          bool needs_output_depth) -> scene_output
{
    const auto& depth = rview.tex_get("DEPTH");
    if(render_size == viewport_size)
    {
        rview.tex_remove("OUTPUT_DEPTH");
        if(!needs_output_depth)
        {
            // Nothing draws over the output after the run: its depth lasts for the run, as the scene's does.
            rview.fbo_remove("OBUFFER_DEPTH");
            return {output, rview.fbo_acquire_transient("OBUFFER_DEPTH", {output->get_texture(), depth})};
        }
        auto& output_depth = rview.fbo_acquire("OBUFFER_DEPTH");
        if(gfx::needs_recreate(output_depth, {output->get_texture(), depth}))
        {
            output_depth.reset();
            output_depth = std::make_shared<gfx::frame_buffer>();
            output_depth->populate({output->get_texture(), depth});
        }
        return {output, output_depth};
    }
    // Clamped: the upscale filters across the edge texels.
    const auto& tex = rview.tex_acquire_transient(
        "SCALED_OBUFFER",
        {.size = render_size, .format = get_default_format(), .flags = BGFX_TEXTURE_RT | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP});
    const auto& color = rview.fbo_acquire_transient("SCALED_OBUFFER", {tex});
    const auto& color_depth = rview.fbo_acquire_transient("SCALED_OBUFFER_DEPTH", {tex, depth});
    if(needs_output_depth)
    {
        return {color, color_depth, acquire_output_depth(rview, output, viewport_size)};
    }
    // The scene's DEPTH is at the render size: the output has no depth.
    rview.fbo_remove("OBUFFER_DEPTH");
    rview.tex_remove("OUTPUT_DEPTH");
    return {color, color_depth, {}};
}

/// The targets a run's passes share, at the size it renders at.
void create_or_resize_render_targets(gfx::render_view& rview,
                                     const usize32_t& viewport_size,
                                     const usize32_t& render_size,
                                     const pipeline::run_params& params,
                                     bgfx::TextureFormat::Enum depth_format)
{
    const auto& depth =
        acquire_scene_depth(rview, render_size, scene_depth_outlasts_run(params, viewport_size, render_size), depth_format);
    create_or_resize_g_buffer(rview, render_size, params, depth);
    create_or_resize_l_buffer(rview, render_size, params, depth);
}

/// What resamples a scaled run's finished scene into its output.
auto make_upscale_params(const gfx::render_view& rview, const scene_output& scene, const gfx::frame_buffer::ptr& output)
    -> upscale_pass::run_params
{
    upscale_pass::run_params upscale;
    upscale.input = scene.color;
    upscale.output = output;
    upscale.output_depth = scene.output_depth;
    upscale.input_depth = rview.tex_find("DEPTH");
    return upscale;
}

/// Whether a camera run's next frame reads its scene history (PREV_SCENE_HDR): SSR's trace and the GI's far field do.
auto has_scene_history_reader(const pipeline::run_params& params) -> bool
{
    const bool has_ssr = reflection_screen_stack_enabled(params) && params.fill_ssr_params;
    return has_ssr || params.fill_gi_params;
}

/**
 * @brief Whether a camera run's next frame reads its depth (PREV_DEPTH), as the resources it finished with tell.
 *
 * The passes that march Hi-Z read it. So do the GI and GTAO, whose temporal accumulations reproject against it and treat
 * a missing one as "no history", and TAA, whose disocclusion test compares the reprojected depth against it.
 */
auto has_prev_depth_reader(const gfx::render_view& rview, const pipeline::run_params& params) -> bool
{
    return rview.tex_find("HIZBUFFER") || rview.tex_find("GI_RESOLVE") || rview.tex_find("GTAO") || params.fill_taa_params;
}
} // namespace

auto deferred::run_pipeline(scene& scn,
                            const camera& camera,
                            gfx::render_view& rview,
                            delta_t dt,
                            const run_params& params,
                            const culling_view& culling) -> gfx::frame_buffer::ptr
{
    const auto& obuffer = create_or_resize_o_buffer(rview, camera.get_viewport_size());

    run_pipeline_impl(obuffer, scn, camera, rview, dt, params, culling);

    return obuffer;
}

void deferred::run_pipeline(const gfx::frame_buffer::ptr& output,
                            scene& scn,
                            const camera& camera,
                            gfx::render_view& rview,
                            delta_t dt,
                            const run_params& params,
                            const culling_view& culling)
{
    // A scaled view upscales straight into the caller's target: going through OBUFFER would cost one more pass at
    // the output's size, on the devices the scale is for.
    const auto& viewport_size = camera.get_viewport_size();
    // A Scene Light run writes its float light into the caller's target itself: OBUFFER holds display values.
    if(get_run_render_size(viewport_size, params) != viewport_size || params.finishes_with_scene_light)
    {
        run_pipeline_impl(output, scn, camera, rview, dt, params, culling);
        return;
    }
    auto obuffer = run_pipeline(scn, camera, rview, dt, params, culling);

    blit_to_output(rview, obuffer, output);
}

void deferred::set_debug_pass(int pass)
{
    debug_pass_ = pass;
    is_particle_overdraw_view_ = pass == debug_pass_particle_overdraw;
    decal_pass_.set_overdraw_view(pass == debug_pass_decal_overdraw);
    if(terrain_sun_shadow_debug_program_.program)
    {
        terrain_sun_shadow_debug_program_.program->set_wanted(pass == debug_pass_terrain_sun_shadow);
    }
    if(surface_overdraw_debug_program_.program)
    {
        surface_overdraw_debug_program_.program->set_wanted(is_surface_overdraw_debug_pass(pass));
    }
}

auto deferred::counts_surface_overdraw(const run_context& run) const -> bool
{
    return run.is_camera_run() && is_surface_overdraw_debug_pass(debug_pass_) &&
           gfx::get_device_caps().can_render_to(SURFACE_COUNT_DEPTH_FORMAT);
}

void deferred::set_debug_view_scale(float scale)
{
    debug_view_scale_ = scale > 0.0f ? scale : 1.0f;
}

auto deferred::acquire_reflection_buffer(const hpp::string_view& name) -> const gfx::frame_buffer::ptr&
{
    auto& rview = current_run_->rview;
    if(const auto& fbo = rview.fbo_find(name))
    {
        return fbo;
    }
    const auto format = wants_hdr_buffers(current_run_->params) ? get_default_hdr_format() : get_default_format();
    const auto& tex = rview.tex_acquire_transient(
        name,
        {.size = current_run_->render_size, .format = format, .flags = BGFX_TEXTURE_RT | BGFX_TEXTURE_COMPUTE_WRITE});
    return rview.fbo_acquire_transient(name, {tex});
}

/// Makes a run the current one for as long as it lasts. A probe capture is a run nested in the camera's, so the
/// camera's becomes current again when the capture ends. When the run ends, so does its view's: the transient
/// targets go back to the shared pool.
struct deferred::run_scope
{
    run_scope(deferred& owner, const run_context& run)
        : pipeline(owner)
        , outer_run(std::exchange(owner.current_run_, &run))
    {
        pipeline.camera_cut_ = hpp::nullopt;
    }
    ~run_scope()
    {
        pipeline.current_run_->rview.end_run();
        pipeline.current_run_ = outer_run;
        pipeline.camera_cut_ = hpp::nullopt;
    }
    run_scope(const run_scope&) = delete;
    auto operator=(const run_scope&) -> run_scope& = delete;

    deferred& pipeline;
    const run_context* outer_run;
};

/// The scene a run has lit, which its last steps read.
struct deferred::lit_scene
{
    gfx::frame_buffer::ptr color;
    /// The particles' TAA reactive coverage (run_particle_pass), or null.
    gfx::texture::ptr particle_reactive;
};

void deferred::run_pipeline_impl(const gfx::frame_buffer::ptr& output,
                                 scene& scn,
                                 const camera& camera,
                                 gfx::render_view& rview,
                                 delta_t dt,
                                 const run_params& params,
                                 const culling_view& culling)
{
    APP_SCOPE_PERF("Rendering/Run Pipeline");
    update_light_programs(params.limits);
    update_skinned_batch_programs(batch_collector::is_skinned_mesh_batching_enabled());
    const usize32_t render_size = get_run_render_size(camera.get_viewport_size(), params);
    const run_context run{output, scn, camera, rview, dt, params, culling, render_size};
    const run_scope scope(*this, run);
    update_cluster_pass(run);
    begin_camera_frame(run);
    capture_reflection_probes(run);
    prepare_passes(run);
    render_geometry(run);
    render_reflection_layers(run);
    const gfx::frame_buffer::ptr lighting = render_lighting(run);
    const lit_scene lit = render_sky_fog_and_particles(run, lighting);
    if(run.is_camera_run())
    {
        finish_camera_image(run, lit);
    }
    else
    {
        blit_to_output(rview, lit.color, output);
    }
    finish_run_batches();
}

void deferred::begin_camera_frame(const run_context& run)
{
    if(!run.is_camera_run())
    {
        return;
    }
    stats_ = {};
    render_size_ = run.render_size;
    // The terrains' sun shadow map first: before the passes that read it, and before the frame's draws take the
    // instance buffers its height grid draws from.
    update_terrain_sun_shadow(run);
    // Before the probe captures: they are the frame's first views of the local lights, whose shadow maps every later
    // view reuses, so they render them with the camera's instanced casters too.
    gather_instance_sources(run.scn, run.culling);
    gather_dynamic_shadow_casters(run);
    gather_terrain_shadow_casters(run);
    gather_foliage_shadow_casters(run);
}

void deferred::capture_reflection_probes(const run_context& run)
{
    if(!run.runs_probe_step())
    {
        return;
    }
    // A run outside the frame's budget (an asset preview) bakes its probes whole in this render.
    probe_face_budget own_budget = probe_face_budget::unlimited();
    auto& budget = run.params.shares_probe_face_budget ? reflection_probe_system::get_face_budget() : own_budget;
    build_reflections(run, budget);
}

void deferred::prepare_passes(const run_context& run)
{
    if(run.is_camera_run())
    {
        if(is_cluster_debug_pass(debug_pass_))
        {
            // Those views show how much is drawn beside what it is cut into.
            gpu_counts_.request_print(0);
        }
        // Ahead of the shadow maps, which count first.
        gpu_counts_.begin_run();
    }
    if(run.runs_shadow_step())
    {
        build_shadows(run);
    }
    // Before any pass writes or reads scene lighting (the nested probe captures rendered with their own unit
    // pre-exposure). Stored in the render view; the passes read it back.
    update_pre_exposure(run.rview, run.params);
    // The GI scene: instance residency and this view's global distance field (gating rationale at the definition).
    run_gi_scene_passes(run);
    const auto depth_format = counts_surface_overdraw(run) ? SURFACE_COUNT_DEPTH_FORMAT : get_default_depth_format();
    create_or_resize_render_targets(run.rview, run.render_cam.get_viewport_size(), run.render_size, run.params, depth_format);
    apply_pipeline_taa_jitter_to_camera(run.render_cam, run.render_size, run.params);
}

void deferred::render_geometry(const run_context& run)
{
    begin_velocity_recording(run.params);
    auto visibility_set = collect_visible_models(run);
    collect_dynamic_geometry(run);
    collect_terrain(run);
    collect_foliage(run);
    update_foliage_gi_canopy(run);
    update_foliage_far_canopy(run);
    render_foliage_ground(run);
    decal_pass_.collect(run.scn, run.render_cam, run.culling, run.params.limits);
    const hpp::span<const visibility_data> visible(visibility_set.data(), visibility_set.size());
    auto& records = model_render_records::get_current(*run.scn.registry);
    if(!decal_pass_.has_decals())
    {
        run_g_buffer_pass(run, visible, records, g_buffer_phase::first, true);
    }
    else
    {
        // The renderers that receive decals, the decals over them, then the others over the decals: those keep none.
        const decal_split split = split_decal_receivers(visibility_set);
        const auto receivers = visible.first(split.receiver_count);
        const auto others = visible.subspan(split.receiver_count);
        // Lines, trails and plants draw in the second phase alone.
        const bool has_undecaled = !others.empty() || has_dynamic_opaque_geometry() || foliage_draw_count_ > 0;
        // Plants and clusters are tested for occlusion, the others are not.
        const bool has_tested_undecaled = can_test_foliage_occlusion() || split.has_rigid_others;
        run_g_buffer_pass(run, receivers, records, g_buffer_phase::first, !has_tested_undecaled);
        decal_pass_.run(run.rview, run.render_cam, run.culling, run.params.limits, depth_copy_pass_, mask_pass_, receivers);
        const auto& decal_stats = decal_pass_.get_stats();
        stats_.drawn_decals += decal_stats.decals;
        stats_.decal_draws += decal_stats.draws;
        stats_.decal_buffer_runs += decal_stats.is_full_path ? 1u : 0u;
        if(has_undecaled)
        {
            run_g_buffer_pass(run, others, records, g_buffer_phase::after_decals, has_tested_undecaled);
        }
    }
    drop_stale_occlusion(run);
    run_velocity_pass(run);
    run_screen_ao_pass(run.render_cam, run.rview, run.dt, run.params);
    run_post_process_mask_pass(run, visible);
    if(run.is_camera_run())
    {
        // A probe capture is no view of the statistics.
        count_gpu_draws();
    }
}

void deferred::update_cluster_pass(const run_context& run)
{
    // A probe capture runs inside a camera's run.
    if(!run.is_camera_run())
    {
        return;
    }
    if(!run.params.draws_clusters)
    {
        cluster_pass_.reset();
        want_clustered_programs(false);
        return;
    }
    if(!cluster_pass_)
    {
        auto& ctx = engine::context();
        cluster_pass_ = std::make_unique<cluster_pass>();
        cluster_pass_->init(ctx);
        want_clustered_programs(true);
    }
    const bool shows_clusters = is_cluster_debug_pass(debug_pass_);
    cluster_pass_->set_debug_view_wanted(shows_clusters);
    // The cluster views draw the triangles again and the overdraw views count them, so both need all of them rasterized.
    cluster_pass_->set_fills_wanted(run.params.fills_cluster_triangles && !shows_clusters && !counts_surface_overdraw(run));
}

void deferred::want_clustered_programs(bool is_wanted)
{
    geom_program_clustered_.program->set_wanted(is_wanted);
    geom_program_clustered_material_.program->set_wanted(is_wanted);
    velocity_program_clustered_.program->set_wanted(is_wanted);
}

auto deferred::begin_clustered_programs() const -> bool
{
    return begin_program(geom_program_clustered_.program) && begin_program(geom_program_clustered_material_.program) &&
           begin_program(velocity_program_clustered_.program);
}

auto deferred::find_cluster_store(const run_context& run) const -> cluster_store*
{
    return run.params.draws_clusters ? &engine::context().get_cached<rendering_system>().get_cluster_store() : nullptr;
}

void deferred::count_gpu_draws()
{
    const bool draws_clusters = cluster_pass_ && cluster_pass_->is_running();
    if(draws_clusters)
    {
        stats_.clusters.add(cluster_pass_->count_run());
    }
    stats_.has_gpu_foliage = has_culled_foliage();
    if(gpu_counts_.is_counting())
    {
        const gfx::render_pass pass("GPU Counts/Add");
        if(draws_clusters)
        {
            cluster_pass_->add_counts(gpu_counts_, pass.id);
        }
        add_foliage_counts(pass.id);
        gpu_counts_.read_back();
    }
    stats_.gpu_counts = gpu_counts_.get_last();
}

void deferred::run_post_process_mask_pass(const run_context& run, hpp::span<const visibility_data> visible)
{
    if(!run.is_camera_run())
    {
        return;
    }
    const uint32_t mask_bits = material_scene_texture_custom_mask | material_scene_texture_custom_depth;
    const bool is_read = std::any_of(run.params.post_process_materials.begin(),
                                     run.params.post_process_materials.end(),
                                     [&](const post_process_material_draw& draw)
                                     {
                                         return draw.material && (draw.material->get_scene_textures() & mask_bits) != 0;
                                     });
    if(!is_read)
    {
        return;
    }
    mask_pass_.run(run.rview,
                   run.render_cam,
                   run.culling,
                   visible,
                   [](entt::handle entity) -> hpp::optional<math::vec4>
                   {
                       const int mask = entity.get<model_component>().get_post_process_mask();
                       if(mask == 0)
                       {
                           return hpp::nullopt;
                       }
                       return math::vec4(float(mask) / 255.0f, 0.0f, 0.0f, 0.0f);
                   },
                   {.name = "CUSTOM_MASK", .pass_name = "Post Materials/Custom Mask", .format = bgfx::TextureFormat::R8});
}

void deferred::run_post_process_materials(const run_context& run,
                                          material_post_process_location location,
                                          const gfx::frame_buffer::ptr& color)
{
    if(!run.is_camera_run() || run.params.post_process_materials.empty() || !color)
    {
        return;
    }
    const auto& gbuffer = run.rview.fbo_find("GBUFFER");
    const auto pre_exposure = get_pre_exposure(run.rview);
    post_material_pass::run_params params;
    params.location = location;
    params.color = color;
    params.depth = gbuffer ? gbuffer->get_texture(4) : nullptr;
    params.gbuffer0 = gbuffer ? gbuffer->get_texture(0) : nullptr;
    params.gbuffer1 = gbuffer ? gbuffer->get_texture(1) : nullptr;
    params.gbuffer2 = gbuffer ? gbuffer->get_texture(2) : nullptr;
    params.velocity = run.rview.tex_find("VELOCITY");
    if(const auto& custom = run.rview.fbo_find("CUSTOM_MASK"))
    {
        params.custom_mask = custom->get_texture(0);
        params.custom_depth = custom->get_texture(1);
    }
    params.pre_exposure = location == material_post_process_location::after_tonemapping ? nullptr : &pre_exposure;
    stats_.post_process_material_passes +=
        post_material_pass_.run(run.rview, run.render_cam, run.params.post_process_materials, params, blit_pass_);
}

auto deferred::split_decal_receivers(visibility_set_models_t& visibility_set) -> decal_split
{
    decal_split split;
    const auto others = std::stable_partition(visibility_set.begin(),
                                              visibility_set.end(),
                                              [&](const visibility_data& element)
                                              {
                                                  const auto& model = element.entity.get<model_component>();
                                                  // Without a mode of its own, one that receives none is skinned.
                                                  split.has_rigid_others |=
                                                      model.get_decal_receive() == decal_receive::off && !model.is_skinned();
                                                  return model.receives_decals();
                                              });
    split.receiver_count = size_t(std::distance(visibility_set.begin(), others));
    return split;
}

void deferred::begin_velocity_recording(const run_params& params)
{
    // The velocity buffer is two passes at the render size, so a run without a reader skips it. Consumers receive the
    // texture EXPLICITLY through their run params (this pipeline is the only place that fetches "VELOCITY" from the
    // render view); a valid texture IS their enable - null falls back to their matrix reprojection. Also excludes movers
    // from static-mesh batching so their G-buffer raster matches the velocity pass for the EQUAL depth test.
    velocity_run_active_ = is_velocity_wanted(params);
    if(velocity_run_active_)
    {
        model_component::request_velocity_recording(gfx::get_render_frame());
    }
}

void deferred::render_reflection_layers(const run_context& run)
{
    begin_traced_reflections(run.rview, run.params);
    run_reflection_probe_pass(run.scn,
                              run.render_cam,
                              run.rview,
                              run.runs_probe_step(),
                              gi_reflections_own_view(run.params),
                              run.dt);
    run_hiz_pass(run.rview, run.params, run.render_size);
    // SSR samples last frame's PREV_SCENE_HDR snapshot (post-TAA, scene-referred linear).
    // It must NOT sample the final OBUFFER: that image is tonemapped, sRGB-encoded and has
    // UI composited on it -- display-referred values injected into linear lighting, which
    // auto exposure then meters and re-amplifies (runaway brightening in dark scenes).
    run_ssr_pass(run.render_cam, run.rview, run.params);
}

void deferred::begin_traced_reflections(gfx::render_view& rview, const run_params& params)
{
    gi_reflections_written_ = false;
    traced_reflections_cleared_ = false;
    // SSR composites into RBUFFER from the traced clear. The GI reflections write every pixel of it
    // when they run, and without a traced layer the indirect pass reads the clear value from a
    // constant texture (get_traced_reflection_layer), so only SSR needs the clear.
    if(is_ssr_wanted(params))
    {
        clear_traced_reflections();
    }
}

auto deferred::render_lighting(const run_context& run) -> gfx::frame_buffer::ptr
{
    const feature_limits& limits = run.params.limits;
    // Cloud shadow map before any lighting: the directional light and the irradiance bake read it.
    run_cloud_shadow_pass(run.scn, run.render_cam, run.rview, limits);
    // The sky's irradiance SH, before GI: the radiance cache, the screen probes and the card radiosity read this
    // frame's sky on their misses (a view's first frame included), and the indirect pass composites it.
    const irradiance_pass_result irradiance = run_irradiance_pass(run.scn, run.rview, limits);
    // Direct lighting starts the current frame LBUFFER after SSR has consumed its history source.
    run_direct_lighting_pass(run);
    // GI: the surface cache, the screen probe gather and the reflections. Runs after direct lighting, so this
    // frame's light buffer is populated, and before the indirect pass, which composites the results.
    const bool gi_active = run_gi_pass(run.render_cam, run.rview, run.params);
    run_ssil_pass(run.render_cam, run.rview, run.params, gi_active);
    // Indirect lighting after SSIL so it can use the result.
    return run_indirect_lighting_pass(run.render_cam, run.rview, irradiance, run.runs_probe_step(), limits, run.dt);
}

auto deferred::render_sky_fog_and_particles(const run_context& run, const gfx::frame_buffer::ptr& color) -> lit_scene
{
    if(run.runs_sky_step())
    {
        // A camera's Background Color shows where nothing was drawn, in place of the sky.
        if(run.params.background_color && run.is_camera_run())
        {
            run_background_color_pass(run.render_cam, run.rview, *run.params.background_color);
        }
        else
        {
            run_atmospherics_pass(color, run.scn, run.render_cam, run.rview, run.params.limits);
        }
    }
    // Over the sky and the clouds; the particles drawn next fog themselves with the same fog.
    const fog_pass::shader_params fog = run_fog_pass(run, color);
    // Under what is transparent, before TAA smooths it.
    run_post_process_materials(run, material_post_process_location::before_transparent, color);
    gfx::texture::ptr particle_reactive = render_particles(run, color, fog);
    if(run.is_camera_run())
    {
        run_gi_visualize_scene_color(run.render_cam, run.rview, get_pre_exposure(run.rview));
        release_gi_visualize_card_generation();
    }
    return {color, std::move(particle_reactive)};
}

auto deferred::render_particles(const run_context& run,
                                const gfx::frame_buffer::ptr& target,
                                const fog_pass::shader_params& fog) -> gfx::texture::ptr
{
    // The translucency pass draws the run's translucent meshes among the particles; a probe capture draws its static
    // ones without particles.
    const translucent_mesh_list meshes = collect_translucent_draws(run);
    const bool has_meshes = !meshes.is_empty();
    if(!run.runs_particle_step() && !has_meshes)
    {
        return {};
    }
    const gfx::texture::ptr hiz_depth = run.rview.tex_find("HIZBUFFER");
    const bool wants_reactive = static_cast<bool>(run.params.fill_taa_params);
    // A camera run's lit see-through surfaces read the radiance cache its GI updated this frame.
    forward_gi_cache_ = run.is_camera_run() ? gi_gather_pass_.get_radiance_cache() : nullptr;
    forward_gi_intensity_ = get_gi_resolve_scale(run.rview);
    // And with GI Reflections, the front layer's traced reflections (run_gi_reflection_layer) where the GI's reflections
    // own the view.
    forward_uses_gi_reflections_ = run.is_camera_run() && gi_reflections_written_;
    forward_gi_reflection_ = run.is_camera_run() ? gi_front_reflection_ : nullptr;
    forward_gi_reflection_min_ = gi_reflection_pass_.get_front_written_min();
    forward_gi_reflection_max_ = gi_reflection_pass_.get_front_written_max();
    forward_gi_max_roughness_ = gi_front_max_roughness_;
    forward_gi_roughness_fade_scale_ = 1.0f / gi::GI_ROUGHNESS_FADE_LENGTH;
    auto reactive = run_particle_pass(run.scn,
                             run.render_cam,
                             run.culling,
                             run.rview,
                             target,
                             get_pre_exposure(run.rview),
                             hiz_depth,
                             run.runs_shadow_step(),
                             wants_reactive,
                             run.dt,
                             fog,
                             run.params.limits,
                             has_meshes ? &meshes : nullptr,
                             run.runs_particle_step());
    forward_gi_cache_ = nullptr;
    forward_gi_reflection_ = nullptr;
    forward_uses_gi_reflections_ = false;
    return reactive;
}

void deferred::finish_camera_image(const run_context& run, const lit_scene& lit)
{
    const gfx::frame_buffer::ptr resolved = resolve_lit_image(run, lit);
    if(run.params.finishes_with_scene_light)
    {
        // The light's alpha is temporal AA's data, not coverage.
        blit_pass_.run(run.rview,
                       {.input = resolved->get_texture(), .output = run.output, .alpha = blit_pass::alpha_mode::opaque});
    }
    else
    {
        finish_display_image(run, resolved);
    }
    // After every pass that samples PREV_DEPTH.
    snapshot_prev_depth(run.rview, has_prev_depth_reader(run.rview, run.params));
}

auto deferred::resolve_lit_image(const run_context& run, const lit_scene& lit) -> gfx::frame_buffer::ptr
{
    const gfx::frame_buffer::ptr taa_resolved = run_taa_pass(run.render_cam, run.rview, lit.color, run.params, lit.particle_reactive);
    // Scene-referred history for next frame's SSR trace and GI far-field. Taken after TAA
    // (temporally stable) and before bloom/tonemap/UI (still linear HDR, no display encode,
    // no interface pixels). Only kept while a consumer exists.
    snapshot_prev_scene_color(run.rview, taa_resolved, run.render_cam, has_scene_history_reader(run.params));
    return get_shown_lit_image(run, taa_resolved);
}

void deferred::finish_display_image(const run_context& run, const gfx::frame_buffer::ptr& resolved)
{
    const scene_output scene = acquire_scene_output(run.rview,
                                                    run.output,
                                                    run.render_cam.get_viewport_size(),
                                                    run.render_size,
                                                    run.params.needs_output_depth);
    const bool is_upscaled = scene.color != run.output;
    render_post_processing(run, resolved, scene.color, is_upscaled);
    render_overlays(run, scene.color, scene.color_depth);
    if(is_upscaled)
    {
        run_upscale_pass(make_upscale_params(run.rview, scene, run.output), run.params);
    }
    // After every pass that writes the output: the tone curve, FXAA and the upscale write alpha 1.
    if(run.params.transparent_background)
    {
        run_coverage_alpha_pass(run);
    }
    else
    {
        coverage_alpha_pass::release_resources(run.rview);
    }
}

void deferred::run_coverage_alpha_pass(const run_context& run)
{
    APP_SCOPE_PERF("Rendering/Coverage Alpha Pass");
    coverage_alpha_pass::run_params params{.depth = run.rview.tex_get("DEPTH"), .output = run.output};
    if(run.render_cam.is_jittered())
    {
        const auto& aa_data = run.render_cam.get_aa_data();
        params.jitter_ndc = math::vec2(aa_data.z, aa_data.w);
    }
    coverage_alpha_pass_.run(run.rview, params);
}

void deferred::render_post_processing(const run_context& run,
                                      const gfx::frame_buffer::ptr& resolved,
                                      const gfx::frame_buffer::ptr& output,
                                      bool is_upscaled)
{
    run_auto_exposure_pass(run.rview, run.render_cam, resolved, run.params, run.dt);
    // After the history the reflections read and the exposure meter, so neither feeds back; what they add blooms.
    run_post_process_materials(run, material_post_process_location::before_bloom, resolved);
    // The tonemapper adds the bloom on top of the scene the exposure pass metered, which local exposure measures.
    const bloom_pass::composite bloom = run_bloom_pass(run.rview, resolved, run.params);
    const gfx::frame_buffer::ptr tonemapped = run_tonemapping_pass(run.rview, resolved, bloom, output, run.params, is_upscaled);
    run_post_process_materials(run, material_post_process_location::after_tonemapping, tonemapped);
    run_fxaa_pass(run.rview, tonemapped, output, run.params, is_upscaled);
}

auto deferred::get_shown_lit_image(const run_context& run, const gfx::frame_buffer::ptr& resolved) -> gfx::frame_buffer::ptr
{
    if(!run.params.replace_lit_image)
    {
        return resolved;
    }
    const lit_image lit{resolved, run.scn, run.render_cam, run.rview, run.culling.layers, get_pre_exposure(run.rview), sky_radiance_};
    gfx::frame_buffer::ptr replaced = run.params.replace_lit_image(lit);
    return replaced ? replaced : resolved;
}

void deferred::render_overlays(const run_context& run,
                               const gfx::frame_buffer::ptr& color,
                               const gfx::frame_buffer::ptr& color_depth)
{
    run_ui_pass(run.scn, run.render_cam, run.culling, run.rview, color_depth);
    run_debug_passes(run.render_cam, run.rview, color, run.params);
    // The temporal-stability instrument measures the finished image (the lit frame or the active
    // debug view, before a host draws its overlays) and must read LAST frame's depth, so it
    // runs before the depth snapshot. The text comes after it, as digits that change would count as flicker.
    run_temporal_probe_pass(run.render_cam, run.rview, color);
    // Whatever shaders printed this frame (nothing to draw unless one did).
    shader_print_.draw(color);
}

void deferred::finish_run_batches()
{
    batch_collector_.clear();
    skinned_batch_collector_.clear();
    source_runs_.clear();
    decal_receiver_batches_.clear();
    decal_receiver_skinned_batches_.clear();
    if(cluster_pass_)
    {
        cluster_pass_->end_run();
    }
    // The palettes this run acquired are packed now, while their models certainly hold them: a host may change or
    // delete entities between this run and the frame's upload.
    engine::context().get_cached<renderer>().get_skinning_palettes().pack_pending();
}

deferred::deferred()
{
    APP_SCOPE_PERF("Rendering/Pipeline Init");
    init(engine::context());
}

deferred::~deferred()
{
    deinit(engine::context());
}

auto deferred::init(rtti::context& ctx) -> bool
{
    auto& am = ctx.get_cached<asset_manager>();

    // Before any program, this pipeline's and its passes' alike (pipeline::init runs last).
    shadow_resources_ = ctx.get_cached<rendering_system>().get_shadow_resources();
    pre_exposure_sampler_ = std::make_shared<gfx::uniform>("s_pre_exposure", bgfx::UniformType::Sampler);
    // A mesh's graph reading the terrain under it binds the terrain's uniforms, whether a terrain was ever drawn or not.
    terrain_renderer_.create_uniforms();
    // The FOLIAGE variants' uniforms, before any program that draws a plant.
    foliage_uniforms_.create();
    foliage_impostor_.create();
    {
        uniforms_cache cache;
        cache.cache_uniform(nullptr, s_impostor_capture_color_, "s_capture_color", bgfx::UniformType::Sampler);
        cache.cache_uniform(nullptr, s_impostor_capture_normal_, "s_capture_normal", bgfx::UniformType::Sampler);
        cache.cache_uniform(nullptr, s_impostor_capture_subsurface_, "s_capture_subsurface", bgfx::UniformType::Sampler);
        cache.cache_uniform(nullptr, s_impostor_capture_depth_, "s_capture_depth", bgfx::UniformType::Sampler);
        cache.cache_uniform(nullptr, s_foliage_ground_color_, "s_ground_color", bgfx::UniformType::Sampler);
        cache.cache_uniform(nullptr, s_foliage_ground_normal_, "s_ground_normal", bgfx::UniformType::Sampler);
        cache.cache_uniform(nullptr, s_foliage_ground_depth_, "s_ground_depth", bgfx::UniformType::Sampler);
    }

    constexpr auto default_variant = gfx::shader::DEFAULT_VARIANT;

    auto load_program = [&](const std::string& vs,
                            const std::string& vs_variant,
                            const std::string& fs,
                            const std::string& fs_variant,
                            bool is_wanted = true)
    {
        auto vs_shader = am.get_asset<gfx::shader>("engine:/data/shaders/" + vs + ".eshader");
        auto fs_shadfer = am.get_asset<gfx::shader>("engine:/data/shaders/" + fs + ".eshader");

        return std::make_unique<gpu_program>(vs_shader, vs_variant, fs_shadfer, fs_variant, is_wanted);
    };

    const auto load_geom_program = [&](const std::string& vs_variant, const std::string& fs_variant, bool is_wanted = true)
    {
        return load_program("deferred_geom/vs_deferred_geom", vs_variant, "deferred_geom/fs_deferred_geom", fs_variant, is_wanted);
    };

    const auto load_velocity_program = [&](const std::string& vs_variant, bool is_wanted = true)
    {
        return load_program("velocity/vs_velocity", vs_variant, "velocity/fs_velocity", default_variant, is_wanted);
    };
    // The batched skinned programs build at the first run that has skinned batching on (update_skinned_batch_programs).
    constexpr bool is_built_by_run = false;

    const auto load_screen_program = [&](const std::string& vs, const std::string& fs, const std::string& fs_variant = gfx::shader::DEFAULT_VARIANT)
    {
        return load_program(vs, default_variant, fs, fs_variant);
    };

    geom_program_.cache_uniforms();
    geom_program_.program = load_geom_program(default_variant, default_variant);
    geom_program_.vertex_variant = default_variant;

    geom_program_skinned_.cache_uniforms();
    geom_program_skinned_.program = load_geom_program("skinned", default_variant);
    geom_program_skinned_.vertex_variant = "skinned";

    geom_program_instanced_.cache_uniforms();
    geom_program_instanced_.program = load_geom_program("instanced", default_variant);
    geom_program_instanced_.vertex_variant = "instanced";

    geom_program_instanced_material_.cache_uniforms();
    geom_program_instanced_material_.program = load_geom_program("instanced_material", "instance_material");
    geom_program_instanced_material_.vertex_variant = "instanced_material";
    geom_program_instanced_material_.graph_fragment_variant = "instance_material";

    geom_program_clustered_.cache_uniforms();
    geom_program_clustered_.program = load_geom_program("clustered", default_variant, is_built_by_run);
    geom_program_clustered_.vertex_variant = "clustered";

    geom_program_clustered_material_.cache_uniforms();
    geom_program_clustered_material_.program = load_geom_program("clustered_material", "instance_material", is_built_by_run);
    geom_program_clustered_material_.vertex_variant = "clustered_material";
    geom_program_clustered_material_.graph_fragment_variant = "instance_material";

    geom_program_skinned_instanced_.cache_uniforms();
    geom_program_skinned_instanced_.program = load_geom_program("skinned_instanced", default_variant, is_built_by_run);
    geom_program_skinned_instanced_.vertex_variant = "skinned_instanced";

    geom_program_skinned_instanced_material_.cache_uniforms();
    geom_program_skinned_instanced_material_.program =
        load_geom_program("skinned_instanced_material", "instance_material", is_built_by_run);
    geom_program_skinned_instanced_material_.vertex_variant = "skinned_instanced_material";
    geom_program_skinned_instanced_material_.graph_fragment_variant = "instance_material";

    geom_program_skinned_baked_instanced_.cache_uniforms();
    geom_program_skinned_baked_instanced_.program = load_geom_program("skinned_baked_instanced", default_variant);
    geom_program_skinned_baked_instanced_.vertex_variant = "skinned_baked_instanced";

    geom_program_foliage_.cache_uniforms();
    geom_program_foliage_.program = load_geom_program("foliage", default_variant);
    geom_program_foliage_.vertex_variant = "foliage";

    geom_program_foliage_ground_.cache_uniforms();
    // A graph whose "foliage" variant is not built draws through geom_program_foliage_: this stand-in is never drawn.
    geom_program_foliage_ground_.program = load_geom_program("foliage", default_variant);
    geom_program_foliage_ground_.vertex_variant = "foliage";
    geom_program_foliage_ground_.graph_fragment_variant = "foliage";
    foliage_ground_pack_program_ = load_program("vs_clip_quad", default_variant, "foliage/fs_foliage_ground_pack", default_variant);

    foliage_impostor_program_ = load_program("foliage/vs_foliage_impostor", default_variant, "foliage/fs_foliage_impostor", default_variant);
    foliage_far_impostor_program_ = load_program("foliage/vs_foliage_impostor", default_variant, "foliage/fs_foliage_impostor", "far");
    // Built at the first bake: the game never bakes.
    constexpr bool is_built_by_bake = false;
    impostor_bake_program_ = load_program("vs_clip_quad", default_variant, "foliage/fs_foliage_impostor_bake", default_variant, is_built_by_bake);
    for(int linear = 0; linear < 2; ++linear)
    {
        for(int vsm = 0; vsm < 2; ++vsm)
        {
            static const char* const fragment_variants[2][2] = {{"shadow", "shadow_vsm"}, {"shadow_linear", "shadow_vsm_linear"}};
            // One vertex variant: the fragment shader packs the depth of the surface it shows, linear or not.
            foliage_impostor_shadow_programs_[linear][vsm] = load_program("foliage/vs_foliage_impostor",
                                                                          "shadow",
                                                                          "foliage/fs_foliage_impostor",
                                                                          fragment_variants[linear][vsm]);
        }
    }

    foliage_culler_.init(ctx);
    foliage_gi_canopy_.init(ctx);
    foliage_far_canopy_.init(ctx);
    // Uniforms before programs: the terrain renderer makes the shell's program at its first draw.
    far_canopy_shell_.cache_uniforms();
    far_canopy_shell_.fragment = am.get_asset<gfx::shader>("engine:/data/shaders/foliage/fs_foliage_far_canopy.eshader");

    card_capture_program_.cache_uniforms();
    // The default surface keeps every texel anyway: the default fragment variant.
    card_capture_program_.program = load_geom_program("card_capture", default_variant);
    card_capture_program_.vertex_variant = "card_capture";
    card_capture_program_.graph_fragment_variant = "card_capture";

    // The graph materials' programs are made at their first draw, after these uniforms.
    graph_material_programs_.init(am.get_asset<gfx::shader>("engine:/data/shaders/deferred_geom/vs_deferred_geom.eshader"));
    velocity_fragment_shader_ = am.get_asset<gfx::shader>("engine:/data/shaders/velocity/fs_velocity.eshader");

    velocity_program_.cache_uniforms();
    velocity_program_.program = load_velocity_program(default_variant);

    velocity_program_skinned_.cache_uniforms();
    velocity_program_skinned_.program = load_velocity_program("skinned");

    velocity_program_morph_.cache_uniforms();
    velocity_program_morph_.program = load_velocity_program("morph");

    velocity_program_skinned_morph_.cache_uniforms();
    velocity_program_skinned_morph_.program = load_velocity_program("skinned_morph");

    velocity_program_instanced_.cache_uniforms();
    velocity_program_instanced_.program = load_velocity_program("instanced");
    velocity_program_clustered_.cache_uniforms();
    velocity_program_clustered_.program = load_velocity_program("clustered", is_built_by_run);

    velocity_program_skinned_instanced_.cache_uniforms();
    velocity_program_skinned_instanced_.program = load_velocity_program("skinned_instanced", is_built_by_run);

    velocity_program_skinned_baked_instanced_.cache_uniforms();
    velocity_program_skinned_baked_instanced_.program = load_velocity_program("skinned_baked_instanced");

    velocity_program_foliage_.cache_uniforms();
    velocity_program_foliage_.program = load_velocity_program("foliage");

    velocity_camera_program_.cache_uniforms();
    velocity_camera_program_.program = load_screen_program("vs_clip_quad", "velocity/fs_velocity_camera");

    velocity_debug_program_.cache_uniforms();
    velocity_debug_program_.program = load_screen_program("vs_clip_quad", "velocity/fs_velocity_debug");

    particle_overdraw_debug_program_.cache_uniforms();
    particle_overdraw_debug_program_.program = load_screen_program("vs_clip_quad", "particles/fs_particle_overdraw_debug");

    surface_overdraw_debug_program_.cache_uniforms();
    surface_overdraw_debug_program_.program = load_program("vs_clip_quad",
                                                           default_variant,
                                                           "fs_surface_overdraw",
                                                           default_variant,
                                                           is_surface_overdraw_debug_pass(debug_pass_));

    terrain_sun_shadow_debug_program_.cache_uniforms();
    terrain_sun_shadow_debug_program_.program = load_program("vs_clip_quad",
                                                             default_variant,
                                                             "terrain/fs_terrain_sun_shadow_debug",
                                                             default_variant,
                                                             debug_pass_ == debug_pass_terrain_sun_shadow);

    exposure_debug_program_.cache_uniforms();
    exposure_debug_program_.program = load_screen_program("vs_clip_quad", "exposure/fs_exposure_debug");

    sphere_ref_probe_program_.cache_uniforms();
    sphere_ref_probe_program_.program = load_screen_program("vs_clip_quad", "reflection_probe/fs_sphere_reflection_probe");

    box_ref_probe_program_.cache_uniforms();
    box_ref_probe_program_.program = load_screen_program("vs_clip_quad", "reflection_probe/fs_box_reflection_probe");

    indirect_lighting_program_.cache_uniforms();
    indirect_lighting_program_.program = load_screen_program("vs_clip_quad", "fs_deferred_indirect_light");

    indirect_lighting_probe_program_.cache_uniforms();
    indirect_lighting_probe_program_.program = load_screen_program("vs_clip_quad", "fs_deferred_indirect_light", "probe");

    const auto load_no_screen_inputs_variants = [&](indirect_lighting_no_screen_inputs_variants& variants, const std::string& name)
    {
        const auto load_variant = [&](indirect_lighting_program& variant, const char* suffix)
        {
            variant.cache_uniforms();
            variant.program = load_screen_program("vs_clip_quad", "fs_deferred_indirect_light", name + suffix);
        };
        load_variant(variants.base, "");
        load_variant(variants.no_subsurface, "_no_subsurface");
        load_variant(variants.low_detail, "_low_detail");
        load_variant(variants.no_subsurface_low_detail, "_no_subsurface_low_detail");
    };
    load_no_screen_inputs_variants(indirect_lighting_no_screen_inputs_, "no_screen_inputs");
    load_no_screen_inputs_variants(indirect_lighting_probe_no_screen_inputs_, "probe_no_screen_inputs");

    auto cs_irradiance = am.get_asset<gfx::shader>("engine:/data/shaders/irradiance/cs_irradiance_sh.eshader");
    if(cs_irradiance)
    {
        irradiance_compute_program_.cache_uniforms();
        irradiance_compute_program_.program = std::make_unique<gpu_program>(cs_irradiance);
    }

    debug_visualization_program_.cache_uniforms();
    debug_visualization_program_.program = load_screen_program("vs_clip_quad", "gbuffer/fs_gbuffer_visualize");

    // Color lighting: the programs the project's limits allow on this device. Each run updates them to its view's
    // limits (update_light_programs).
    declare_light_programs();
    const auto device_limits = get_render_feature_support().get_device_limits();
    update_light_programs(ctx.has<settings>() ? intersect_feature_limits(ctx.get<settings>().graphics.limits, device_limits)
                                              : device_limits);

    ibl_brdf_lut_ = am.get_asset<gfx::texture>("engine:/data/textures/ibl_brdf_lut.png");

    return pipeline::init(ctx);
}

void deferred::declare_light_programs()
{
    // Uniforms before programs (the cache_uniform order contract): every slot shares the same uniform set, and the
    // programs a change of limits creates later find them registered.
    const auto cache_light_uniforms = [](const auto& self, auto& programs) -> void
    {
        for(auto& entry : programs)
        {
            if constexpr(std::is_array_v<std::remove_reference_t<decltype(entry)>>)
            {
                self(self, entry);
            }
            else
            {
                entry.full.cache_uniforms();
                entry.no_contact.cache_uniforms();
                entry.no_contact_no_subsurface.cache_uniforms();
            }
        }
    };
    cache_light_uniforms(cache_light_uniforms, color_lighting_no_shadow_);
    cache_light_uniforms(cache_light_uniforms, color_lighting_);
    cache_light_uniforms(cache_light_uniforms, color_lighting_pcf_tent_);
    struct light_shader
    {
        light_type type;
        const char* fragment_shader;
    };
    constexpr light_shader light_shaders[] = {{light_type::spot, "fs_deferred_spot_light"},
                                              {light_type::point, "fs_deferred_point_light"},
                                              {light_type::directional, "fs_deferred_directional_light"}};
    constexpr sm_depth depths[] = {sm_depth::invz, sm_depth::linear};
    light_program_slots_.clear();
    for(const auto& shader : light_shaders)
    {
        const auto type = uint8_t(shader.type);
        light_program_slots_.push_back({&color_lighting_no_shadow_[type], shader.fragment_shader, ""});
        for(const auto depth : depths)
        {
            if(depth == sm_depth::linear && shader.type == light_type::directional)
            {
                // Its maps are linear without it (light::get_shadow_map_depth).
                continue;
            }
            const std::string suffix = depth == sm_depth::linear ? "_linear" : "";
            auto& programs = color_lighting_[type][uint8_t(depth)];
            light_program_slots_.push_back({&programs[uint8_t(sm_impl::hard)], shader.fragment_shader, "hard" + suffix});
            light_program_slots_.push_back({&programs[uint8_t(sm_impl::pcf)], shader.fragment_shader, "pcf" + suffix, shadow_filtering_limit::pcf});
            auto& tents = color_lighting_pcf_tent_[type][uint8_t(depth)];
            light_program_slots_.push_back(
                {&tents[ANONYMOUS::pcf_tent3_slot], shader.fragment_shader, "pcf" + suffix + "_tent3", shadow_filtering_limit::pcf_3x3});
            if(shader.type != light_type::point)
            {
                // Point lights never reach it.
                light_program_slots_.push_back(
                    {&tents[ANONYMOUS::pcf_tent7_slot], shader.fragment_shader, "pcf" + suffix + "_tent7", shadow_filtering_limit::pcf});
            }
            for(const auto& [impl, name] : {std::pair{sm_impl::pcss, "pcss"}, std::pair{sm_impl::vsm, "vsm"}, std::pair{sm_impl::esm, "esm"}})
            {
                light_program_slots_.push_back(
                    {&programs[uint8_t(impl)], shader.fragment_shader, name + suffix, shadow_filtering_limit::pcf, true});
            }
        }
    }
}

auto deferred::is_light_program_allowed(const light_program_slot& slot, const light_program_limits& limits) -> bool
{
    return slot.min_filtering <= limits.max_shadow_filtering && (!slot.is_soft || limits.soft_shadows);
}

void deferred::set_light_program(color_lighting& entry, const std::string& fragment_shader, const std::string& variant, bool is_wanted)
{
    if(!is_wanted)
    {
        entry.program.reset();
        return;
    }
    if(entry.program)
    {
        return;
    }
    auto& assets = engine::context().get_cached<asset_manager>();
    auto vertex = assets.get_asset<gfx::shader>("engine:/data/shaders/vs_clip_quad.eshader");
    auto fragment = assets.get_asset<gfx::shader>("engine:/data/shaders/" + fragment_shader + ".eshader");
    entry.program = std::make_unique<gpu_program>(vertex, gfx::shader::DEFAULT_VARIANT, fragment, variant);
}

void deferred::update_light_programs(const feature_limits& limits)
{
    const light_program_limits wanted{limits.contact_shadows, limits.subsurface, limits.soft_shadows, limits.max_shadow_filtering};
    if(light_program_limits_ == wanted)
    {
        return;
    }
    light_program_limits_ = wanted;
    for(const auto& slot : light_program_slots_)
    {
        const bool is_allowed = is_light_program_allowed(slot, wanted);
        const std::string prefix = slot.shadow_filter.empty() ? std::string{} : slot.shadow_filter + "_";
        const std::string full = slot.shadow_filter.empty() ? std::string(gfx::shader::DEFAULT_VARIANT) : slot.shadow_filter;
        // The full variant holds the contact shadow code, the one without it the subsurface code; the leanest exists
        // whenever the slot does, as the light a run's limits leave both out of draws with it.
        set_light_program(slot.variants->full, slot.fragment_shader, full, is_allowed && wanted.contact_shadows);
        set_light_program(slot.variants->no_contact, slot.fragment_shader, prefix + "no_contact", is_allowed && wanted.subsurface);
        set_light_program(slot.variants->no_contact_no_subsurface, slot.fragment_shader, prefix + "no_contact_no_subsurface", is_allowed);
    }
}

void deferred::update_skinned_batch_programs(bool is_batching)
{
    if(skinned_batch_programs_wanted_ == is_batching)
    {
        return;
    }
    skinned_batch_programs_wanted_ = is_batching;
    geom_program_skinned_instanced_.program->set_wanted(is_batching);
    geom_program_skinned_instanced_material_.program->set_wanted(is_batching);
    velocity_program_skinned_instanced_.program->set_wanted(is_batching);
}

auto deferred::deinit(rtti::context& ctx) -> bool
{
    decal_pass_.deinit();
    foliage_culler_.release();
    foliage_gi_canopy_.release();
    foliage_far_canopy_.release();
    return true;
}

} // namespace rendering
} // namespace unravel
