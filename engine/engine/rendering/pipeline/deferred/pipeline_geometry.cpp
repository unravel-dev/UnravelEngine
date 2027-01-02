#include "pipeline_internal.h"

#include <engine/rendering/lod_screen_sizes.h>
#include <engine/rendering/material_graph/graph_material.h>
#include <engine/rendering/ecs/systems/reflection_probe_system.h>
#include <engine/rendering/ecs/systems/rendering_system.h>
#include <engine/rendering/particles/ps/particle_system_soa.h>
#include <engine/rendering/pipeline/passes/cluster_pass.h>
#include <engine/rendering/pipeline/passes/gi_radiance_cache.h>

#include <limits>

namespace unravel
{

namespace rendering
{

namespace
{
auto create_or_resize_hiz_buffer(gfx::render_view& rview, const usize32_t& render_size) -> const gfx::texture::ptr&
{
    // R32F for precision, a full mip chain, compute-written and point-sampled with clamped UVs.
    return rview.tex_acquire_transient("HIZBUFFER",
                                       {.size = render_size,
                                        .format = bgfx::TextureFormat::R32F,
                                        .flags = BGFX_TEXTURE_RT | BGFX_TEXTURE_COMPUTE_WRITE | BGFX_SAMPLER_MIN_POINT |
                                                 BGFX_SAMPLER_MAG_POINT | BGFX_SAMPLER_MIP_POINT | BGFX_SAMPLER_U_CLAMP |
                                                 BGFX_SAMPLER_V_CLAMP,
                                        .has_mips = true});
}

// Velocity (motion vector) target, at the render size of the G-buffer it pairs with. RGBA16F: RG = total uv-delta
// (uv_curr - uv_prev), BA = the OBJECT-ONLY component (total minus the camera-induced
// part), both computed inside the velocity pass with one consistent matrix set.
//
// TWO framebuffers over the SAME color texture, and the split is load-bearing:
//  - "VELOCITY_FBO_CAMERA" is color-only, for the fullscreen camera sub-pass, which
//    SAMPLES the G-buffer depth. Rendering that sub-pass with DEPTH attached made the
//    same texture SRV and DSV of one draw - D3D11 silently unbinds the SRV and every
//    depth sample returns 0 (the NEAR PLANE), inflating the written camera velocity by
//    the near-plane parallax while keeping its direction plausible, which reads like a
//    cross-pass "previous view-projection mismatch".
//  - "VELOCITY_FBO" carries the shared DEPTH attachment for the movers sub-pass, which
//    depth-tests EQUAL and never samples depth - no conflict there.
auto create_or_resize_v_buffer(gfx::render_view& rview, const usize32_t& render_size)
    -> const gfx::frame_buffer::ptr&
{
    const auto& depth = rview.tex_find("DEPTH");

    const auto& tex = rview.tex_acquire_transient("VELOCITY",
                                                  {.size = render_size,
                                                   .format = bgfx::TextureFormat::RGBA16F,
                                                   .flags = BGFX_TEXTURE_RT | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP});
    rview.fbo_acquire_transient("VELOCITY_FBO_CAMERA", {tex});
    return rview.fbo_acquire_transient("VELOCITY_FBO", {tex, depth});
}

/// The name of the G-buffer that a run with @p params draws into.
auto get_g_buffer_name(const pipeline::run_params& params) -> const char*
{
    return params.limits.subsurface ? "GBUFFER" : "GBUFFER_NO_SUBSURFACE";
}
} // namespace

auto deferred::get_g_buffer_graph(const material& mat) -> const graph_material*
{
    const auto* graph = mat.safe_cast<graph_material>();
    // A terrain's layers exist only on a terrain (get_terrain_graph).
    return graph != nullptr && !graph->is_forward() && !graph->uses_terrain_layers() ? graph : nullptr;
}

auto deferred::get_terrain_graph(const material& mat) -> const graph_material*
{
    const auto* graph = mat.safe_cast<graph_material>();
    return graph != nullptr && !graph->is_forward() ? graph : nullptr;
}

void deferred::set_g_buffer_state(uint64_t state) const
{
    bgfx::setState(state);
    bgfx::setStencil(g_buffer_stencil_);
}

auto deferred::submit_geometry_material(geom_program& program, const material& mat, bool is_mirrored)
    -> gfx::program::handle_type_t
{
    if(const auto* graph = get_g_buffer_graph(mat))
    {
        if(auto* graph_program = graph_material_programs_.begin(*graph, program.vertex_variant, program.graph_fragment_variant))
        {
            draws_animated_offsets_ = draws_animated_offsets_ || graph->is_world_position_offset_animated();
            submit_graph_material(program, *graph, is_mirrored);
            return graph_program->native_handle();
        }
    }
    // The stand-in (fs_deferred_geom.eshader) draws the default surface with the material's sidedness.
    set_g_buffer_state(mat.get_render_states(is_mirrored));
    return program.program->native_handle();
}

auto deferred::draws_instance_values(geom_program& program, const material& mat) -> bool
{
    const auto* graph = get_g_buffer_graph(mat);
    return graph == nullptr || graph_material_programs_.begin(*graph, program.vertex_variant, program.graph_fragment_variant) != nullptr;
}

void deferred::submit_graph_material(geom_program& program, const graph_material& mat, bool is_mirrored)
{
    graph_material_programs_.submit_values(mat);
    if(mat.uses_terrain_blend())
    {
        bind_terrain_blend();
    }
    set_g_buffer_state(mat.get_render_states(is_mirrored));
}

auto deferred::begin_offset_velocity_program(const material& mat, const std::string& vertex_variant, const math::vec3& camera_position)
    -> gpu_program*
{
    // Most draws are of other materials: they name no velocity variant.
    const auto* graph = mat.safe_cast<graph_material>();
    if(graph == nullptr || !graph->uses_world_position_offset())
    {
        return nullptr;
    }
    return graph_material_programs_.begin_moved_vertices(mat,
                                                         graph_material_programs::get_velocity_variant(vertex_variant),
                                                         velocity_fragment_shader_,
                                                         camera_position);
}

auto deferred::get_model_velocity_program(bool skinned, bool morphed) -> velocity_geom_program&
{
    auto& morph_program = skinned ? velocity_program_skinned_morph_ : velocity_program_morph_;
    if(morphed && morph_program.program && morph_program.program->is_valid())
    {
        return morph_program;
    }
    return skinned ? velocity_program_skinned_ : velocity_program_;
}

auto deferred::begin_model_offset_velocity_program(const material& mat,
                                                   bool skinned,
                                                   bool morphed,
                                                   const math::vec3& camera_position) -> gpu_program*
{
    if(morphed)
    {
        if(auto* program = begin_offset_velocity_program(mat, skinned ? "skinned_morph" : "morph", camera_position))
        {
            return program;
        }
    }
    return begin_offset_velocity_program(mat, skinned ? "skinned" : gfx::shader::DEFAULT_VARIANT, camera_position);
}

namespace
{
/// What a draw of the G-buffer does to the stencil that surface overdraw view @p debug_pass shows: one more where it is in
/// front of what is drawn, and for the layers where it is behind it too.
auto get_surface_count_stencil(int debug_pass) -> uint32_t
{
    const uint32_t behind =
        debug_pass == deferred::debug_pass_surface_layers ? BGFX_STENCIL_OP_FAIL_Z_INCRSAT : BGFX_STENCIL_OP_FAIL_Z_KEEP;
    return BGFX_STENCIL_TEST_ALWAYS | BGFX_STENCIL_FUNC_RMASK(0xff) | BGFX_STENCIL_OP_FAIL_S_KEEP | behind | BGFX_STENCIL_OP_PASS_Z_INCRSAT;
}

/// u_lod_params of the draws whose instances say themselves how far they fade.
const math::vec3 WHOLE_LOD_PARAMS{0.0f, -1.0f, 1.0f};

/// Whether a model is drawn at both of its levels of detail: it fades from one to the other.
auto is_lod_fading(const lod_data& data) -> bool
{
    return math::epsilonNotEqual(data.current_time, 0.0f, math::epsilon<float>());
}

/// Calls @p visit with each level of detail a model shows and how far its draw there is dithered
/// (batch_instance::lod_params): the current one, which fades out from 1 to 0, and the target one, which fades in from 0
/// to -1.
template<typename Visitor>
void for_each_shown_lod(const lod_data& data, Visitor&& visit)
{
    const float progress = data.transition_time > 0.0f ? data.current_time / data.transition_time : 1.0f;
    visit(data.current_lod_index, 1.0f - progress);
    if(is_lod_fading(data))
    {
        visit(data.target_lod_index, -progress);
    }
}

/// Whether the batches of @p mat draw every instance in the velocity pass: its World Position Offset animates.
auto is_offset_animated(const material* mat) -> bool
{
    const auto* graph = mat != nullptr ? mat->safe_cast<graph_material>() : nullptr;
    return graph != nullptr && graph->is_world_position_offset_animated();
}
} // namespace

auto deferred::collect_visible_models(const run_context& run) -> visibility_set_models_t
{
    if(!runs_step(run.params, geometry_pass))
    {
        return {};
    }
    const bool is_counting = run.is_camera_run() && pipeline_stats::are_view_counts_requested();
    return gather_visible_models(run.scn, run.culling, run.params.vflags, run.dt, is_counting ? &stats_ : nullptr);
}

auto deferred::collect_model_batches(const visibility_data& element,
                                     const drawn_model& drawn,
                                     const model_draw_ways& ways,
                                     const camera& culling_cam,
                                     cluster_pass* clusters) -> bool
{
    if(!ways.draws_batched())
    {
        return false;
    }
    skinning_palette_buffer::model_rows palette_rows;
    if(ways.batches_skinned)
    {
        palette_rows = drawn.acquire_palette_rows(velocity_run_active_);
    }
    bool is_drawn = false;
    const auto& lods = element.lod_data;
    // What the model draws at the level of detail @p model_lod, faded by @p fade_param.
    const auto collect_level = [&](uint32_t model_lod, float fade_param)
    {
        const auto collect = [&](const model_draw& draw)
        {
            if(!ways.batches(draw))
            {
                return;
            }
            batch_instance instance(draw.world);
            instance.lod_params.x = fade_param;
            instance.material_override = draw.material->material_override;
            if(draw.is_skinned)
            {
                instance.palette_row = palette_rows.get_current(draw.submesh_index);
                instance.prev_palette_row = palette_rows.get_previous(draw.submesh_index);
                if(instance.palette_row == skinning_palette_rows::INVALID_ROW)
                {
                    return;
                }
            }
            else if(velocity_run_active_)
            {
                // A mover stays in the shared batch and carries its matrix of the last frame: the velocity pass draws
                // the batch again with the same instanced matrix math, so its EQUAL depth test holds.
                instance.prev_world_transform_ptr = draw.prev_world;
            }
            if(clusters != nullptr && clusters->takes(drawn, draw))
            {
                // Its clusters pick their detail themselves, so it does not fade from one level to another.
                if(model_lod == lods.current_lod_index)
                {
                    instance.model_slot = drawn.get_slot();
                    instance.submesh_index = draw.submesh_index;
                    is_drawn = clusters->add(drawn, draw, instance) || is_drawn;
                }
                return;
            }
            auto& collector = draw.is_skinned ? skinned_batch_collector_ : batch_collector_;
            const auto key = draw.get_key();
            auto* batch = collector.find_or_add_batch(key,
                                                      batch_collector::get_key_hash(key),
                                                      [&]()
                                                      {
                                                          return drawn.make_batch_key(draw, key);
                                                      });
            if(batch != nullptr)
            {
                batch->add_instance(instance);
                is_drawn = true;
            }
        };
        drawn.for_each_drawn(model_lod, culling_cam, collect);
    };
    for_each_shown_lod(lods, collect_level);
    return is_drawn;
}

void deferred::draw_lone_model(gfx::render_pass& pass, const lone_model& lone, const run_context& run)
{
    const auto& entity = lone.element.entity;
    const auto& model_comp = entity.get<model_component>();
    const auto& model = model_comp.get_drawn_model();
    if(!model.is_valid())
    {
        return;
    }
    const auto& world_transform = entity.get<transform_component>().get_transform_global();
    // Surfaces of the translucency pass leave the G-buffer.
    auto extras = model_comp.get_submit_extras(false);
    extras.material_pass = model_material_pass::deferred;

    const auto camera_pos = run.render_cam.get_position();
    const auto clip_planes = pipeline::get_material_clip_planes(run.render_cam);
    const camera& culling_cam = run.culling.cam;
    math::vec3 lod_params{0.0f};
    model::submit_callbacks callbacks;
    callbacks.setup_begin = [&](const model::submit_callbacks::params& submit_params)
    {
        if(submit_params.skinned)
        {
            stats_.drawn_skinned_models++;
        }
        else
        {
            stats_.drawn_models++;
        }
        geom_program& prog = submit_params.skinned ? geom_program_skinned_ : geom_program_;
        prog.program->begin();
        gfx::set_uniform(prog.u_camera_wpos, camera_pos);
        gfx::set_uniform(prog.u_camera_clip_planes, clip_planes);
    };
    callbacks.setup_params_per_instance = [&](const model::submit_callbacks::params& submit_params)
    {
        geom_program& prog = submit_params.skinned ? geom_program_skinned_ : geom_program_;

        gfx::set_uniform(prog.u_lod_params, lod_params);
    };
    callbacks.setup_params_per_submesh = [&](const model::submit_callbacks::params& submit_params, const material& mat)
    {
        if(submit_params.skinned)
        {
            stats_.drawn_skinned_submeshes++;
        }
        else
        {
            stats_.drawn_static_submeshes++;
        }
        geom_program& prog = submit_params.skinned ? geom_program_skinned_ : geom_program_;
        const auto program_handle = submit_geometry_material(prog, mat, submit_params.mirrored);
        bgfx::submit(pass.id, program_handle, 0, submit_params.preserve_state ? BGFX_DISCARD_NONE : BGFX_DISCARD_ALL);
    };
    callbacks.setup_end = [&](const model::submit_callbacks::params& submit_params)
    {
        geom_program& prog = submit_params.skinned ? geom_program_skinned_ : geom_program_;

        prog.program->end();
    };

    const auto submit_level = [&](uint32_t model_lod, float fade_param)
    {
        lod_params.x = fade_param;
        model.submit(world_transform,
                     model_comp.get_submesh_transforms(),
                     lone.ways.get_lone_skinning(model_comp),
                     model_lod,
                     callbacks,
                     &culling_cam.get_frustum(),
                     &culling_cam,
                     extras);
    };
    terrain_blend_point_ = math::vec3(world_transform.get_position());
    for_each_shown_lod(lone.element.lod_data, submit_level);
    terrain_blend_point_.reset();
}

auto deferred::begin_cluster_phase(const run_context& run, g_buffer_phase phase) -> cluster_pass*
{
    // The batches of a probe capture, which runs inside a camera's run, are levels of detail.
    if(!cluster_pass_ || !run.is_camera_run())
    {
        return nullptr;
    }
    cluster_store* store = phase == g_buffer_phase::first ? find_cluster_store(run) : nullptr;
    if(store != nullptr && begin_clustered_programs())
    {
        // The debug views may allow an error that shows.
        const float allowed_pixels = run.params.cluster_pixel_error * std::max(1.0f, float(run.render_size.height) / UNSEEN_ERROR_VIEW_HEIGHT) *
                                     (is_cluster_debug_pass(debug_pass_) ? debug_view_scale_ : 1.0f);
        cluster_pass_->begin_run(*store, run.render_cam, run.culling, run.render_size, allowed_pixels);
    }
    if(!cluster_pass_->is_running())
    {
        return nullptr;
    }
    cluster_pass_->begin_phase();
    return cluster_pass_.get();
}

void deferred::bind_g_buffer_view(const run_context& run, gfx::render_pass& pass) const
{
    // Offsets from the camera (camera::set_pass_view_proj); the velocity pass draws these meshes again from the same.
    run.render_cam.set_pass_view_proj(pass, run.render_cam.get_projection());
    pass.bind(run.rview.fbo_get(get_g_buffer_name(run.params)).get());
}

void deferred::run_g_buffer_pass(const run_context& run,
                                 hpp::span<const visibility_data> visibility_set,
                                 model_render_records& records,
                                 g_buffer_phase phase,
                                 bool keeps_pyramid)
{
    APP_SCOPE_PERF("Rendering/G-Buffer Pass");

    const camera& camera = run.render_cam;
    const bool has_subsurface = run.params.limits.subsurface;

    const bool is_first_phase = phase == g_buffer_phase::first;
    has_run_pyramid_ = has_run_pyramid_ && !is_first_phase;
    // Its dispatches run before the draws of this pass.
    cluster_pass* clusters = begin_cluster_phase(run, phase);
    gfx::render_pass pass(is_first_phase ? "G-Buffer/Pass" : "G-Buffer/After Decals");
    if(is_first_phase)
    {
        pass.clear(BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH | BGFX_CLEAR_STENCIL, 0x000000FF, gfx::camera_far_depth, 0);
    }
    bind_g_buffer_view(run, pass);
    // Lines and trails draw after the decals, which they keep none of, and so do plants.
    const bool draws_undecaled = phase == g_buffer_phase::after_decals || !decal_pass_.has_decals();
    const occlusion_test occlusion = begin_occlusion_test(run, clusters, draws_undecaled);
    g_buffer_stencil_ = counts_surface_overdraw(run) ? get_surface_count_stencil(debug_pass_) : BGFX_STENCIL_NONE;

    if(is_first_phase)
    {
        // Clear batch collector for this frame
        batch_collector_.clear();
        skinned_batch_collector_.clear();
        source_runs_.clear();
        decal_receiver_batches_.clear();
        decal_receiver_skinned_batches_.clear();
        translucent_models_.clear();
        translucent_reads_.clear();
        lone_models_.clear();
        has_batched_movers_ = false;
        // The limits alone decide it: checking every drawn material would cost a scene with many of them on the CPU.
        gbuffer_has_subsurface_ = has_subsurface;
        skinned_batching_run_ = is_skinned_batching_active();
        draws_animated_offsets_ = false;
        graph_material_programs_.release_unused();
    }
    else
    {
        // The first phase's batches are drawn: they wait for the velocity pass while this phase collects its own. A
        // swap with the empty stash, which the first phase cleared, leaves both collectors whole.
        std::swap(decal_receiver_batches_, batch_collector_);
        std::swap(decal_receiver_skinned_batches_, skinned_batch_collector_);
    }
    const uint64_t frame = gfx::get_render_frame();
    const bool is_batching = batch_collector::is_static_mesh_batching_enabled();

    const auto get_slot = [&](size_t index)
    {
        return index < visibility_set.size() ? visibility_set[index].slot : model_render_records::NO_SLOT;
    };
    for(size_t i = 0; i < visibility_set.size(); ++i)
    {
        records.prefetch_draws(get_slot, i);
        const auto& element = visibility_set[i];
        const auto& lods = element.lod_data;
        const auto drawn = records.open(element.slot,
                                        lods.current_lod_index,
                                        is_lod_fading(lods) ? lods.target_lod_index : lods.current_lod_index);
        const auto traits = drawn.get_traits();
        const auto ways = drawn.pick_ways(is_batching, skinned_batching_run_);
        records.mark_rendered(element.slot, frame);
        // A model whose every submesh was culled draws nothing.
        if(collect_model_batches(element, drawn, ways, run.culling.cam, clusters))
        {
            (traits.is_skinned ? stats_.drawn_skinned_models : stats_.drawn_models)++;
            has_batched_movers_ = has_batched_movers_ || traits.is_moving;
        }
        if(ways.draws_alone())
        {
            const lone_model lone{element, ways};
            draw_lone_model(pass, lone, run);
            if(velocity_run_active_)
            {
                lone_models_.push_back(lone);
            }
        }
        // The G-buffer left those surfaces out: the translucency pass draws them.
        if(traits.has_forward)
        {
            translucent_models_.push_back(element);
            translucent_reads_.push_back(get_translucent_reads(element));
        }
    }

    // Instanced sources (mesh particles, scripted instance draws): drawn with the batches whatever the batching setting.
    // A probe capture only keeps the frame's sources for the shadow maps it shares with the camera.
    if(is_first_phase)
    {
        has_source_instances_ = false;
    }
    if(is_first_phase && run.is_camera_run())
    {
        for(const auto* source : instance_sources_)
        {
            source->collect_mesh_instances(batch_collector_, velocity_run_active_);
            source->collect_mesh_runs(source_runs_, instanced_layout::base);
            has_source_instances_ = true;
        }
    }

    // Submit all collected batches
    if (batch_collector::is_static_mesh_batching_enabled() || has_source_instances_)
    {
        submit_batched_geometry(pass, camera);
    }
    if(clusters != nullptr)
    {
        clusters->dispatch_phase(occlusion.input, [&](const batch_group& batch) { return begin_cluster_surface(batch); });
        submit_cluster_geometry(pass, camera, occlusion);
        clusters->submit_filled(pass.id, occlusion.draws, g_buffer_stencil_);
    }
    if(skinned_batching_run_)
    {
        submit_batched_skinned_geometry(pass, camera);
    }
    submit_source_runs(pass, camera);
    if(draws_undecaled)
    {
        submit_dynamic_geometry(pass, camera);
        submit_foliage(pass, run, occlusion);
        // The far canopy's shell stands for plants, and takes no decal either. It rises over the terrains, whichever
        // draws first.
        submit_foliage_far_canopy(pass, run);
    }
    // Terrains take decals: they draw with the receivers, after the models, which hide much of them from the depth test.
    if(phase != g_buffer_phase::after_decals)
    {
        submit_terrain(pass, camera);
    }
    g_buffer_stencil_ = BGFX_STENCIL_NONE;
    finish_occlusion_test(run, occlusion, clusters, keeps_pyramid);
    if(clusters != nullptr)
    {
        submit_cluster_surfaces(run);
    }
    bgfx::discard();
}

namespace
{
/// The instance data of batches whose instances the shaders find themselves (cluster_pass): none comes with their draws.
struct no_instance_data
{
};

/// The instance data of @p instance in a batch drawn with @p batch_material: a layout that carries per-instance
/// material values takes them from the instance's material, else the batch's.
template<typename InstanceData>
auto make_instance_data(const batch_instance& instance, const material& batch_material) -> InstanceData
{
    if constexpr(std::is_constructible_v<InstanceData, const batch_instance&, const material&>)
    {
        return InstanceData(instance, batch_material);
    }
    else
    {
        return InstanceData(instance);
    }
}

/// Packs the @p count instances of @p batch that @p should_include takes DIRECTLY into a transient bgfx instance buffer as
/// @p InstanceData (which supplies packed_size() and a batch_instance conversion) and sets it for the next draw. Returns how
/// many it holds: what bgfx allocated, so a short transient pool is never overrun.
template<typename InstanceData, typename Filter>
auto set_instance_data(const batch_group& batch, const material& batch_material, Filter&& should_include, uint32_t count) -> uint32_t
{
    if constexpr(std::is_same_v<InstanceData, no_instance_data>)
    {
        return count;
    }
    else
    {
        bgfx::InstanceDataBuffer instance_buffer;
        bgfx::allocInstanceDataBuffer(&instance_buffer, count, static_cast<uint16_t>(InstanceData::packed_size()));
        if(!instance_buffer.data)
        {
            return 0;
        }
        count = std::min(count, instance_buffer.num);

        auto* buffer_data = reinterpret_cast<InstanceData*>(instance_buffer.data);
        uint32_t packed = 0;
        for(const auto& instance : batch.instances)
        {
            if(packed >= count)
            {
                break;
            }
            if(should_include(instance))
            {
                buffer_data[packed] = make_instance_data<InstanceData>(instance, batch_material);
                ++packed;
            }
        }
        bgfx::setInstanceDataBuffer(&instance_buffer);
        return count;
    }
}

/**
 * Shared core of the instanced batch submits (G-buffer geometry and velocity movers).
 * Iterates the prepared batches, selects instances via @p should_include, sets their
 * @p InstanceData (two passes, count then pack, so the filtered case allocates exactly
 * what it draws), and hands the draw to @p submit_batch - program, uniform, state
 * and stats differences live in the callers, and so do the buffers of the mesh
 * (bind_batch_mesh, or a cluster draw's own).
 */
template<typename InstanceData, typename BatchList, typename Filter, typename SubmitFn>
void submit_prepared_batches_instanced(const BatchList& prepared_batches,
                                       Filter&& should_include,
                                       SubmitFn&& submit_batch)
{
    for(const auto* batch : prepared_batches)
    {
        if(!batch->is_valid() || batch->instances.empty())
        {
            continue;
        }

        const auto mesh_ptr = batch->key.mesh_ptr;
        const auto material_ptr = batch->key.material_ptr;
        if(!mesh_ptr || !material_ptr)
        {
            continue;
        }

        const auto submesh = mesh_ptr->get_submesh(batch->key.submesh_index, batch->key.lod_index);
        if(!submesh)
        {
            continue;
        }

        uint32_t instance_count = 0;
        for(const auto& instance : batch->instances)
        {
            if(should_include(instance))
            {
                ++instance_count;
            }
        }
        if(instance_count == 0)
        {
            continue;
        }

        instance_count = set_instance_data<InstanceData>(*batch, *material_ptr, should_include, instance_count);
        if(instance_count == 0)
        {
            continue;
        }
        submit_batch(*batch, *material_ptr, instance_count);
    }
}

/// Binds the vertices and the indices of the submesh that @p batch, which submit_prepared_batches_instanced hands out, draws
/// at its level of detail.
void bind_batch_mesh(const batch_group& batch)
{
    auto& shape = *batch.key.mesh_ptr;
    shape.bind_render_buffers_for_submesh(shape.get_submesh(batch.key.submesh_index, batch.key.lod_index), batch.key.lod_index);
}
} // namespace

void deferred::set_terrain_blend_point(const batch_group& batch)
{
    const auto* world = batch.instances.empty() ? nullptr : batch.instances[0].world_transform_ptr;
    if(world != nullptr)
    {
        terrain_blend_point_ = math::vec3((*world)[3]);
    }
    else
    {
        terrain_blend_point_.reset();
    }
}

template<typename PlainLayout, typename MaterialLayout, typename Submit>
void deferred::submit_prepared_geometry(const batch_collector& collector,
                                        const camera& camera,
                                        geom_program& plain_program,
                                        geom_program& material_program,
                                        Submit&& submit)
{
    const auto& prepared_batches = collector.get_prepared_batches();
    if(prepared_batches.empty())
    {
        return;
    }
    const auto camera_pos = camera.get_position();
    const auto clip_planes = pipeline::get_material_clip_planes(camera);
    // A batch whose instances carry per-instance material values (material instances sharing the draw) uses the
    // layout and program that read them; the others keep the matrix-only layout.
    plain_batches_.clear();
    material_value_batches_.clear();
    for(const auto* batch : prepared_batches)
    {
        const bool draws_values =
            batch->has_material_overrides && batch->key.material_ptr && draws_instance_values(material_program, *batch->key.material_ptr);
        (draws_values ? material_value_batches_ : plain_batches_).push_back(batch);
    }
    const auto draw_batches = [&](geom_program& program, const std::vector<const batch_group*>& batches, auto layout)
    {
        using instance_data = decltype(layout);
        if(batches.empty())
        {
            return;
        }
        program.program->begin();
        gfx::set_uniform(program.u_camera_wpos, camera_pos);
        gfx::set_uniform(program.u_camera_clip_planes, clip_planes);
        submit_prepared_batches_instanced<instance_data>(
            batches,
            [](const batch_instance&) { return true; },
            [&](const auto& batch, const material& mat, uint32_t instance_count)
            {
                set_terrain_blend_point(batch);
                const auto program_handle = submit_geometry_material(program, mat, batch.key.is_mirrored);
                submit(program, program_handle, batch, instance_count);
            });
        terrain_blend_point_.reset();
        program.program->end();
    };
    draw_batches(plain_program, plain_batches_, PlainLayout{});
    draw_batches(material_program, material_value_batches_, MaterialLayout{});
    stats_.add_batch_stats(collector.get_stats());
}

void deferred::submit_batched_geometry(gfx::render_pass& pass, const camera& camera)
{
    APP_SCOPE_PERF("Rendering/Submit Batched Geometry");
    // Opaque geometry needs no distance sorting.
    batch_collector_.prepare_batches({});
    submit_prepared_geometry<instance_vertex_data, instance_material_vertex_data>(
        batch_collector_,
        camera,
        geom_program_instanced_,
        geom_program_instanced_material_,
        [&](geom_program& program, bgfx::ProgramHandle handle, const batch_group& batch, uint32_t instance_count)
        {
            stats_.drawn_static_submeshes += instance_count;
            bind_batch_mesh(batch);
            gfx::set_uniform(program.u_lod_params, WHOLE_LOD_PARAMS);
            bgfx::submit(pass.id, handle, 0, BGFX_DISCARD_ALL);
        });

    // NOT cleared here: the velocity pass reuses the prepared batches (mover instances
    // carry their previous transforms) in the same frame. run_pipeline_impl clears the
    // collector at the end of the run, which also invalidates the transform pointers.
}

void deferred::submit_cluster_geometry(gfx::render_pass& pass, const camera& camera, const occlusion_test& occlusion)
{
    APP_SCOPE_PERF("Rendering/Submit Cluster Geometry");
    const size_t phase = cluster_pass_->get_phase_count() - 1;
    for(const bool moves : {false, true})
    {
        submit_prepared_geometry<no_instance_data, no_instance_data>(
            cluster_pass_->get_batches(phase, moves),
            camera,
            geom_program_clustered_,
            geom_program_clustered_material_,
            [&](geom_program& /*program*/, bgfx::ProgramHandle handle, const batch_group& batch, uint32_t instance_count)
            {
                stats_.drawn_static_submeshes += instance_count;
                cluster_pass_->submit(pass.id, occlusion.draws, handle, phase, batch);
            });
    }
}

auto deferred::begin_cluster_surface(const batch_group& batch) -> gpu_program*
{
    const auto* graph = get_g_buffer_graph(*batch.key.material_ptr);
    if(graph == nullptr)
    {
        return nullptr;
    }
    // Each instance that brings values of its own may fade by them.
    const bool is_whole = !batch.has_material_overrides ||
                          std::all_of(batch.instances.begin(),
                                      batch.instances.end(),
                                      [&](const batch_instance& instance)
                                      {
                                          const auto* own = instance.get_material(*graph).safe_cast<graph_material>();
                                          return own != nullptr && own->draws_cluster_surface();
                                      });
    return is_whole ? graph_material_programs_.begin_cluster_surface(*graph, cluster_pass_->get_surface_shader()) : nullptr;
}

void deferred::submit_cluster_surfaces(const run_context& run)
{
    if(!cluster_pass_->has_surfaces())
    {
        return;
    }
    APP_SCOPE_PERF("Rendering/Submit Cluster Surfaces");
    // The targets of the G-buffer, but for its depth.
    const auto owners = cluster_pass_->draw_surface_owners(run.rview, run.rview.tex_get("DEPTH"));
    const auto& g_buffer = run.rview.fbo_get(get_g_buffer_name(run.params));
    std::vector<gfx::texture::ptr> targets;
    for(size_t i = 0; i + 1 < g_buffer->get_attachment_count(); ++i)
    {
        targets.push_back(g_buffer->get_texture(uint32_t(i)));
    }
    targets.push_back(owners);
    gfx::render_pass pass("G-Buffer/Surfaces");
    run.render_cam.set_pass_view_proj(pass, run.render_cam.get_projection());
    pass.bind(run.rview.fbo_acquire_transient("GBUFFER_SURFACES", targets).get());
    // What moves is rasterized.
    for(const auto* batch : cluster_pass_->get_batches(cluster_pass_->get_phase_count() - 1, false).get_prepared_batches())
    {
        if(cluster_pass_->get_surface_program(*batch) == nullptr)
        {
            continue;
        }
        const auto* graph = get_g_buffer_graph(*batch->key.material_ptr);
        graph_material_programs_.submit_values(*graph);
        graph_material_programs_.submit_camera_position(run.render_cam.get_position());
        cluster_pass_->submit_surfaces(pass.id, *batch, graph->get_render_states(batch->key.is_mirrored));
    }
}

auto deferred::is_skinned_batching_active() const -> bool
{
    const auto is_usable = [](const auto& program) { return program.program && program.program->is_valid(); };
    return batch_collector::is_skinned_mesh_batching_enabled() && is_usable(geom_program_skinned_instanced_) &&
           is_usable(geom_program_skinned_instanced_material_) && is_usable(velocity_program_skinned_instanced_);
}

void deferred::submit_batched_skinned_geometry(gfx::render_pass& pass, const camera& camera)
{
    APP_SCOPE_PERF("Rendering/Submit Batched Skinned Geometry");
    auto& skinning_palettes = engine::context().get_cached<renderer>().get_skinning_palettes();
    skinned_batch_collector_.prepare_batches({});
    submit_prepared_geometry<skinned_instance_vertex_data, skinned_instance_material_vertex_data>(
        skinned_batch_collector_,
        camera,
        geom_program_skinned_instanced_,
        geom_program_skinned_instanced_material_,
        [&](geom_program& /*program*/, bgfx::ProgramHandle handle, const batch_group& batch, uint32_t instance_count)
        {
            stats_.drawn_skinned_submeshes += instance_count;
            bind_batch_mesh(batch);
            skinning_palettes.bind();
            bgfx::submit(pass.id, handle, 0, BGFX_DISCARD_ALL);
        });
    // NOT cleared here: the velocity pass draws these batches again (submit_batched_skinned_velocity).
}

auto deferred::is_baked_animation_active() const -> bool
{
    const auto is_usable = [](const auto& program) { return program.program && program.program->is_valid(); };
    return is_usable(geom_program_skinned_baked_instanced_) && is_usable(velocity_program_skinned_baked_instanced_);
}

namespace
{
/// Binds @p run's submesh and instances. Returns how many instances it draws: none past the end of the frame's
/// instance memory.
auto bind_instanced_run(const instanced_run& run) -> uint32_t
{
    if(run.first >= run.buffer->num)
    {
        return 0;
    }
    const auto& part = *run.part;
    const auto submesh = part.mesh_ptr->get_submesh(part.submesh, 0);
    if(!submesh)
    {
        return 0;
    }
    part.mesh_ptr->bind_render_buffers_for_submesh(submesh, 0);
    bgfx::setInstanceDataBuffer(run.buffer, run.first, run.count);
    return std::min(run.count, run.buffer->num - run.first);
}
} // namespace

void deferred::submit_source_runs(gfx::render_pass& pass, const camera& camera)
{
    if(source_runs_.empty())
    {
        return;
    }
    APP_SCOPE_PERF("Rendering/Submit Instanced Runs");
    source_runs_.merge();
    auto& baked_animations = engine::context().get_cached<rendering_system>().get_baked_animations();
    const auto camera_pos = camera.get_position();
    const auto clip_planes = pipeline::get_material_clip_planes(camera);
    const auto draw_runs = [&](geom_program& program, bool is_baked)
    {
        program.program->begin();
        gfx::set_uniform(program.u_camera_wpos, camera_pos);
        gfx::set_uniform(program.u_camera_clip_planes, clip_planes);
        for(const auto& run : source_runs_.get_runs())
        {
            if(run.part->is_baked != is_baked)
            {
                continue;
            }
            const uint32_t instance_count = bind_instanced_run(run);
            if(instance_count == 0)
            {
                continue;
            }
            const auto program_handle = submit_geometry_material(program, *run.part->material_ptr, run.is_mirrored);
            if(is_baked)
            {
                stats_.drawn_skinned_submeshes += instance_count;
                baked_animations.bind(run.part->palette_offset, run.part->is_rigid);
            }
            else
            {
                stats_.drawn_static_submeshes += instance_count;
                gfx::set_uniform(program.u_lod_params, WHOLE_LOD_PARAMS);
            }
            bgfx::submit(pass.id, program_handle, 0, BGFX_DISCARD_ALL);
        }
        program.program->end();
    };
    draw_runs(geom_program_instanced_, false);
    if(is_baked_animation_active())
    {
        draw_runs(geom_program_skinned_baked_instanced_, true);
    }
    // Drawn: the G-buffer's phase after the decals does not draw them again.
    source_runs_.clear();
}

auto deferred::is_velocity_wanted(const run_params& params) const -> bool
{
    // The step bit is the opt-out lever: probe captures build pflags from 0 and never set it, and a custom caller can
    // clear it.
    if(!is_camera_run(params) || !runs_step(params, velocity_pass))
    {
        return false;
    }
    const bool has_temporal_effect = params.fill_taa_params || params.fill_gtao_params || params.fill_ssr_params ||
                                     params.fill_ssil_params || params.fill_gi_params;
    return has_temporal_effect || debug_pass_ == debug_pass_velocity || temporal_probe_pass_.is_busy();
}

void deferred::run_velocity_pass(const run_context& run)
{
    if(!velocity_run_active_)
    {
        return;
    }
    if(!velocity_camera_program_.program || !velocity_camera_program_.program->is_valid())
    {
        return;
    }

    APP_SCOPE_PERF("Rendering/Velocity Pass");

    const camera& camera = run.render_cam;
    auto& rview = run.rview;
    const auto& fbo = create_or_resize_v_buffer(rview, run.render_size);
    const auto& gbuffer = rview.fbo_get("GBUFFER");

    // Jittered, deliberately: the movers sub-pass must rasterize exactly like the G-buffer for
    // the EQUAL depth test, and the fullscreen reconstruction mirrors the TAA formulation
    // (jittered current unprojection + unjittered previous reprojection, camera.h:267-275).
    const auto& proj = camera.get_projection();
    // Last frame's view-projection for offsets from this frame's camera: the passes below draw from it.
    const math::transform prev_vp(camera.get_prev_view_projection_from_current_unjittered());

    // 1) Camera-derived velocity for every pixel, reconstructed from depth. Makes the buffer
    //    complete so consumers never branch on "does this pixel have object velocity".
    //    MUST render into the color-only FBO: this pass SAMPLES the depth texture, and with
    //    DEPTH attached the SRV/DSV conflict silently zeroes every depth read on D3D11
    //    (near-plane reconstruction -> inflated camera velocity; see create_or_resize_v_buffer).
    {
        const auto& camera_fbo = rview.fbo_get("VELOCITY_FBO_CAMERA");
        gfx::render_pass pass("Velocity/Camera Pass");
        pass.bind(camera_fbo.get());
        // Every pixel is drawn below: a clear instead of a load spares a tile-based GPU reading the old contents.
        pass.clear(BGFX_CLEAR_COLOR, 0, 1.0f, 0);
        camera.set_pass_view_proj(pass, proj);

        if(velocity_camera_program_.program->begin())
        {
            gfx::set_texture(velocity_camera_program_.s_depth,
                             0,
                             gbuffer->get_texture(4),
                             BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP | BGFX_SAMPLER_MIN_POINT |
                                 BGFX_SAMPLER_MAG_POINT);
            gfx::set_uniform(velocity_camera_program_.u_prev_view_proj, prev_vp.get_matrix());

            const auto topology = gfx::clip_quad(1.0f);
            bgfx::setState(topology | BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_ALWAYS);
            bgfx::submit(pass.id, velocity_camera_program_.program->native_handle());
            bgfx::setState(BGFX_STATE_DEFAULT);
            velocity_camera_program_.program->end();
        }
    }

    // 2) Movers over the top with true per-object motion. Depth EQUAL against the shared
    //    G-buffer depth also re-creates alpha-cutout coverage for free: texels the geometry
    //    FS discarded hold another surface's depth and fail the test here.
    if(velocity_program_.program && velocity_program_.program->is_valid() && velocity_program_skinned_.program &&
       velocity_program_skinned_.program->is_valid())
    {
        gfx::render_pass pass("Velocity/Geometry Pass");
        pass.bind(fbo.get());
        camera.set_pass_view_proj(pass, proj);

        // The submeshes the G-buffer drew: the same camera culls them.
        const auto& culling_cam = run.culling.cam;
        const auto& view_frustum = culling_cam.get_frustum();
        const auto camera_position = camera.get_position();

        // The batched movers are drawn by submit_batched_velocity and submit_batched_skinned_velocity.
        if(has_batched_movers_)
        {
            velocity_movers_frame_ = gfx::get_render_frame();
        }
        for(const auto& lone : lone_models_)
        {
            const auto& element = lone.element;
            const auto& entity = element.entity;
            auto& model_comp = entity.get<model_component>();
            const auto& model = model_comp.get_drawn_model();
            if(!model.is_valid())
            {
                continue;
            }
            // A still model moves too while a World Position Offset of its materials animates.
            if(!model_comp.has_motion() && !(draws_animated_offsets_ && draws_with(model, &graph_material::is_world_position_offset_animated)))
            {
                continue;
            }
            velocity_movers_frame_ = gfx::get_render_frame();
            const auto* morph_deform = model_comp.get_morph_deform_binding();
            const bool is_morphed = morph_deform != nullptr;

            const auto& transform_comp = entity.get<transform_component>();
            const auto& world_transform = transform_comp.get_transform_global();
            const auto& submesh_transforms = model_comp.get_submesh_transforms();
            // Batched skinned submeshes are submit_batched_skinned_velocity's; the model's other submeshes stay here.
            const auto& skinning_matrices = lone.ways.get_lone_skinning(model_comp);

            auto extras = model_comp.get_submit_extras(false);
            extras.material_pass = model_material_pass::deferred;
            extras.prev_world_transform = &model_comp.get_prev_world_transform();
            extras.prev_submesh_transforms = &model_comp.get_prev_submesh_transforms();
            extras.prev_skinning_transforms = &model_comp.get_prev_skinning_transforms();
            // A morphed model's previous deformed positions are a stream of their own, read by the morph programs. Only
            // the mesh its streams deform has them: another LOD's mesh draws at rest with the plain programs.
            const uint32_t lod_index = element.lod_data.current_lod_index;
            const bool draws_morph_motion = is_morphed && morph_deform->deforms(model.get_lod(lod_index).get(false).get());
            extras.morph_previous_positions = draws_morph_motion;

            model::submit_callbacks callbacks;
            callbacks.setup_begin = [&](const model::submit_callbacks::params& submit_params)
            {
                velocity_geom_program& prog = get_model_velocity_program(submit_params.skinned, draws_morph_motion);
                prog.program->begin();
                gfx::set_uniform(prog.u_prev_view_proj, prev_vp.get_matrix());
            };
            callbacks.setup_params_per_submesh =
                [&](const model::submit_callbacks::params& submit_params, const material& mat)
            {
                velocity_geom_program& prog = get_model_velocity_program(submit_params.skinned, draws_morph_motion);
                // A material whose World Position Offset moves the vertices draws with its own vertex shader.
                auto* offset_program =
                    begin_model_offset_velocity_program(mat, submit_params.skinned, draws_morph_motion, camera_position);
                // Match the material's cull so two-sided surfaces keep velocity coverage, but
                // own the depth/write bits: EQUAL test, no depth write, color only.
                const uint64_t cull_state = mat.get_cull_state(submit_params.mirrored);
                bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_EQUAL | cull_state);
                bgfx::submit(pass.id,
                             offset_program != nullptr ? offset_program->native_handle() : prog.program->native_handle(),
                             0,
                             submit_params.preserve_state ? BGFX_DISCARD_NONE : BGFX_DISCARD_ALL);
            };
            callbacks.setup_end = [&](const model::submit_callbacks::params& submit_params)
            {
                velocity_geom_program& prog = get_model_velocity_program(submit_params.skinned, draws_morph_motion);
                prog.program->end();
            };

            // Only the settled LOD, no crossfade second submit: dithered-out texels of the
            // fading LOD fail the EQUAL test and keep their camera-derived velocity, which is
            // a one-transition-long approximation not worth a second draw.
            model.submit(world_transform,
                         submesh_transforms,
                         skinning_matrices,
                         lod_index,
                         callbacks,
                         &view_frustum,
                         &culling_cam,
                         extras);
        }

        // Batched movers: instanced over the SAME prepared batches the G-buffer drew,
        // with the doubled per-instance stream (current + previous world matrix). Instanced sources are movers too.
        if(has_source_instances_)
        {
            velocity_movers_frame_ = gfx::get_render_frame();
        }
        if(batch_collector::is_static_mesh_batching_enabled() || has_source_instances_)
        {
            submit_batched_velocity(pass, prev_vp, camera_position);
        }
        submit_batched_skinned_velocity(pass, prev_vp, camera_position);
        submit_source_velocity_runs(pass, prev_vp, camera_position);
        submit_foliage_velocity(pass, prev_vp, camera_position);
        bgfx::discard();
    }
}

void deferred::submit_batched_velocity(gfx::render_pass& pass, const math::transform& prev_vp, const math::vec3& camera_position)
{
    if(!velocity_program_instanced_.program || !velocity_program_instanced_.program->is_valid())
    {
        return;
    }

    // The batches (and their prepare_batches sorting) are the ones submit_batched_geometry
    // built this frame, in both G-buffer phases; the collectors are not cleared until the end of the run.
    const bool draws_batches = split_velocity_batches(decal_receiver_batches_, batch_collector_);
    const size_t cluster_phases = cluster_pass_ && has_batched_movers_ ? cluster_pass_->get_phase_count() : 0;
    if(!draws_batches && cluster_phases == 0)
    {
        return;
    }

    APP_SCOPE_PERF("Rendering/Velocity Batched Geometry");

    velocity_program_instanced_.program->begin();
    gfx::set_uniform(velocity_program_instanced_.u_prev_view_proj, prev_vp.get_matrix());
    const bgfx::ProgramHandle plain_program = velocity_program_instanced_.program->native_handle();
    const auto set_batch_state = [](const batch_group& batch, const material& mat)
    {
        // Match the material's cull (two-sided coverage), own the depth/write bits:
        // EQUAL test against the G-buffer depth, no depth write, color only.
        const uint64_t cull_state = mat.get_cull_state(batch.key.is_mirrored);
        bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_EQUAL | cull_state);
    };
    const auto submit_batch = [&](const batch_group& batch, const material& mat, uint32_t /*instance_count*/)
    {
        auto* offset_program = begin_offset_velocity_program(mat, "instanced", camera_position);
        bind_batch_mesh(batch);
        set_batch_state(batch, mat);
        bgfx::submit(pass.id, offset_program != nullptr ? offset_program->native_handle() : plain_program, 0, BGFX_DISCARD_ALL);
    };
    // Only mover instances carry a previous transform; batches without any skip free.
    const auto is_mover = [](const batch_instance& instance)
    {
        return instance.prev_world_transform_ptr != nullptr;
    };
    submit_prepared_batches_instanced<velocity_instance_vertex_data>(mover_batches_, is_mover, submit_batch);
    // Still instances draw at their transform of both frames (velocity_instance_vertex_data).
    submit_prepared_batches_instanced<velocity_instance_vertex_data>(
        offset_batches_,
        [](const batch_instance&) { return true; },
        submit_batch);
    if(cluster_phases > 0)
    {
        velocity_program_clustered_.program->begin();
        gfx::set_uniform(velocity_program_clustered_.u_prev_view_proj, prev_vp.get_matrix());
    }
    for(size_t phase = 0; phase < cluster_phases; ++phase)
    {
        submit_prepared_batches_instanced<no_instance_data>(
            cluster_pass_->get_batches(phase, true).get_prepared_batches(),
            [](const batch_instance&) { return true; },
            [&](const batch_group& batch, const material& mat, uint32_t /*instance_count*/)
            {
                set_batch_state(batch, mat);
                cluster_pass_->submit(pass.id, pass.id, velocity_program_clustered_.program->native_handle(), phase, batch);
            });
    }

    velocity_program_instanced_.program->end();
}

auto deferred::split_velocity_batches(const batch_collector& decal_receivers, const batch_collector& others) -> bool
{
    // The batches of a material whose World Position Offset animates draw every instance: a still one moves too.
    mover_batches_.clear();
    offset_batches_.clear();
    for(const auto* collector : {&decal_receivers, &others})
    {
        for(const auto* batch : collector->get_prepared_batches())
        {
            const bool is_offset = draws_animated_offsets_ && is_offset_animated(batch->key.material_ptr.get());
            (is_offset ? offset_batches_ : mover_batches_).push_back(batch);
        }
    }
    if(!offset_batches_.empty())
    {
        velocity_movers_frame_ = gfx::get_render_frame();
    }
    return !mover_batches_.empty() || !offset_batches_.empty();
}

void deferred::submit_batched_skinned_velocity(gfx::render_pass& pass, const math::transform& prev_vp, const math::vec3& camera_position)
{
    auto& program = velocity_program_skinned_instanced_;
    if(!program.program || !program.program->is_valid())
    {
        return;
    }
    // The batches submit_batched_skinned_geometry drew this run, in both G-buffer phases; their instances carry the
    // previous palette rows.
    if(!split_velocity_batches(decal_receiver_skinned_batches_, skinned_batch_collector_))
    {
        return;
    }

    APP_SCOPE_PERF("Rendering/Velocity Batched Skinned Geometry");

    auto& skinning_palettes = engine::context().get_cached<renderer>().get_skinning_palettes();
    program.program->begin();
    gfx::set_uniform(program.u_prev_view_proj, prev_vp.get_matrix());
    const auto submit_batch = [&](const auto& batch, const material& mat, uint32_t /*instance_count*/)
    {
        // Match the material's cull (two-sided coverage), own the depth/write bits: EQUAL test against the
        // G-buffer depth, no depth write, color only.
        auto* offset_program = begin_offset_velocity_program(mat, "skinned_instanced", camera_position);
        const uint64_t cull_state = mat.get_cull_state(batch.key.is_mirrored);
        bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_EQUAL | cull_state);
        bind_batch_mesh(batch);
        skinning_palettes.bind();
        bgfx::submit(pass.id,
                     offset_program != nullptr ? offset_program->native_handle() : program.program->native_handle(),
                     0,
                     BGFX_DISCARD_ALL);
    };
    // Palettes hold world matrices, so a skinned model moved exactly when its previous palettes are not its current
    // ones (model_component::has_motion gives a model previous rows of its own only then).
    submit_prepared_batches_instanced<skinned_instance_vertex_data>(
        mover_batches_,
        [](const batch_instance& instance) { return instance.prev_palette_row != instance.palette_row; },
        submit_batch);
    submit_prepared_batches_instanced<skinned_instance_vertex_data>(
        offset_batches_,
        [](const batch_instance&) { return true; },
        submit_batch);
    program.program->end();
}

void deferred::submit_source_velocity_runs(gfx::render_pass& pass, const math::transform& prev_vp, const math::vec3& camera_position)
{
    source_runs_.clear();
    for(const auto* source : instance_sources_)
    {
        source->collect_mesh_runs(source_runs_, instanced_layout::velocity);
    }
    if(source_runs_.empty())
    {
        return;
    }
    APP_SCOPE_PERF("Rendering/Velocity Instanced Runs");
    const bool is_baked_run = is_baked_animation_active();
    engine::context().get_cached<rendering_system>().get_instanced_draws().prepare(instanced_layout::velocity,
                                                                                    is_baked_run);
    source_runs_.merge();
    auto& baked_animations = engine::context().get_cached<rendering_system>().get_baked_animations();
    const auto draw_runs = [&](velocity_geom_program& program, bool is_baked)
    {
        if(!program.program || !program.program->is_valid())
        {
            return;
        }
        program.program->begin();
        gfx::set_uniform(program.u_prev_view_proj, prev_vp.get_matrix());
        for(const auto& run : source_runs_.get_runs())
        {
            if(run.part->is_baked != is_baked || bind_instanced_run(run) == 0)
            {
                continue;
            }
            // Match the material's cull (two-sided coverage), own the depth/write bits: EQUAL test against the
            // G-buffer depth, no depth write, color only.
            const auto& mat = *run.part->material_ptr;
            auto* offset_program = begin_offset_velocity_program(mat, is_baked ? "skinned_baked_instanced" : "instanced", camera_position);
            const uint64_t cull_state = mat.get_cull_state(run.is_mirrored);
            bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_DEPTH_TEST_EQUAL | cull_state);
            if(is_baked)
            {
                baked_animations.bind(run.part->palette_offset, run.part->is_rigid);
            }
            bgfx::submit(pass.id,
                         offset_program != nullptr ? offset_program->native_handle() : program.program->native_handle(),
                         0,
                         BGFX_DISCARD_ALL);
        }
        program.program->end();
    };
    draw_runs(velocity_program_instanced_, false);
    if(is_baked_run)
    {
        draw_runs(velocity_program_skinned_baked_instanced_, true);
    }
}

void deferred::run_hiz_pass(gfx::render_view& rview, const run_params& params, const usize32_t& viewport_size)
{
    // The GI's screen traces march this same pyramid, so GI with screen traces on is a producer
    // condition of its own, whether or not the screen-space reflection stack runs.
    gi_settings gi;
    const bool gi_wants_hiz = is_camera_run(params) && resolve_gi_settings(params, gi) &&
                              (gi.diffuse.screen_traces || (gi.reflections.enabled && gi.reflections.screen_traces));
    const bool want_hiz =
        ((reflection_screen_stack_enabled(params) && (params.fill_ssr_params || params.fill_ssil_params)) ||
         gi_wants_hiz) &&
        get_render_feature_support().is_available(render_feature::hiz);
    const auto& gbuffer = rview.fbo_find("GBUFFER");

    // The texture existing is what the run's readers take as built: it lasts for the run, so no pyramid means no
    // texture.
    if(!want_hiz || !gbuffer)
    {
        // PREV_DEPTH deliberately survives. It is a SHARED history resource with more than one
        // consumer -- the GI validates reprojected history against it -- and this pass
        // runs before them, so dropping it here would destroy the next consumer's input before
        // it runs. Its lifetime belongs to the one place that decides whether to produce it,
        // at the end of the frame.
        return;
    }

    create_or_resize_hiz_buffer(rview, viewport_size);

    APP_SCOPE_PERF("Rendering/SSR/Hi-Z Pass");

    hiz_pass::run_params hp;
    hp.depth_buffer = gbuffer->get_texture(4);
    hp.output_hiz = rview.tex_get("HIZBUFFER");

    hiz_pass_.run(rview, hp);
}

auto deferred::collect_translucent_draws(const run_context& run) -> translucent_mesh_list
{
    translucent_mesh_list list;
    translucent_order_.clear();
    translucent_order_independent_.clear();
    translucent_velocity_.clear();
    translucent_probes_.clear();
    dynamic_forward_probes_.clear();
    if(translucent_models_.empty() && dynamic_forward_count_ == 0)
    {
        return list;
    }
    APP_SCOPE_PERF("Rendering/Translucency/Collect");
    stats_.drawn_translucent_models += uint32_t(translucent_models_.size());
    const math::vec3 eye = run.render_cam.get_position();
    // The models' keys, then the ones of the lines and trails: an index past the models names one of those.
    const size_t model_count = translucent_models_.size();
    std::vector<translucent_mesh_list::key> keys;
    keys.reserve(model_count + dynamic_forward_count_);
    for(size_t i = 0; i < translucent_models_.size(); ++i)
    {
        const auto& model_comp = translucent_models_[i].entity.get<model_component>();
        keys.push_back({model_comp.get_sort_priority(), math::distance2(eye, model_comp.get_world_bounds().get_center())});
        const auto& reads = translucent_reads_[i];
        if(reads.has_sorted)
        {
            translucent_order_.push_back(i);
        }
        if(reads.has_order_independent)
        {
            translucent_order_independent_.push_back(i);
        }
        if(reads.writes_velocity)
        {
            translucent_velocity_.push_back(i);
        }
        list.has_depth_prepass = list.has_depth_prepass || reads.has_depth_prepass;
        list.scene_textures |= reads.scene_textures;
    }
    for(size_t i = 0; i < dynamic_forward_count_; ++i)
    {
        const auto& draw = dynamic_forward_[i];
        keys.push_back({draw.sort_priority, math::distance2(eye, draw.world_bounds.get_center())});
        translucent_order_.push_back(model_count + i);
        list.has_depth_prepass = list.has_depth_prepass || draw.graph->has_depth_prepass();
        list.scene_textures |= draw.graph->get_scene_textures();
    }
    std::stable_sort(translucent_order_.begin(),
                     translucent_order_.end(),
                     [&keys](size_t a, size_t b)
                     {
                         return is_drawn_before(keys[a], keys[b]);
                     });
    list.keys.reserve(translucent_order_.size());
    for(const size_t index : translucent_order_)
    {
        list.keys.push_back(keys[index]);
    }
    // A probe capture's surfaces reflect no probe: one would read the cube being written.
    if(run.is_camera_run())
    {
        const bool are_probes_replaced = gi_reflections_replace_probes(run.params);
        run.scn.registry->view<transform_component, reflection_probe_component, active_component>().each(
            [&](auto e, auto&& transform_comp, auto&& probe_comp, auto&& active)
            {
                if(probe_comp.has_capture() && probe_comp.get_cubemap_prefiltered() &&
                   reflection_probe_system::is_used_in_view(probe_comp.get_probe(), are_probes_replaced))
                {
                    translucent_probes_.push_back(e);
                }
            });
    }
    translucent_model_probes_.clear();
    translucent_model_probes_.reserve(translucent_models_.size());
    for(const auto& element : translucent_models_)
    {
        translucent_model_probes_.push_back(find_forward_probe(run, element.entity.get<model_component>().get_world_bounds().get_center()));
    }
    dynamic_forward_probes_.reserve(dynamic_forward_count_);
    for(size_t i = 0; i < dynamic_forward_count_; ++i)
    {
        dynamic_forward_probes_.push_back(find_forward_probe(run, dynamic_forward_[i].world_bounds.get_center()));
    }
    list.draw = [this, &run, model_count](bgfx::ViewId view, size_t index)
    {
        const size_t entry = translucent_order_[index];
        if(entry < model_count)
        {
            draw_translucent_model(view, entry, run, false);
        }
        else
        {
            draw_translucent_dynamic(view, entry - model_count, run);
        }
    };
    list.has_order_independent = !translucent_order_independent_.empty();
    if(list.has_order_independent)
    {
        list.order_independent_key = get_order_independent_key(eye);
    }
    list.draw_order_independent = [this, &run](bgfx::ViewId view)
    {
        for(const size_t index : translucent_order_independent_)
        {
            draw_translucent_model(view, index, run, true);
        }
    };
    if(!translucent_velocity_.empty())
    {
        list.draw_velocity = [this, &run](bgfx::ViewId view)
        {
            for(const size_t index : translucent_velocity_)
            {
                draw_translucent_velocity(view, translucent_models_[index], run);
            }
        };
    }
    return list;
}

void deferred::draw_translucent_velocity(bgfx::ViewId view, const visibility_data& element, const run_context& run)
{
    const auto& entity = element.entity;
    if(!entity.valid() || !entity.all_of<model_component, transform_component>() || !velocity_program_.program ||
       !velocity_program_skinned_.program)
    {
        return;
    }
    auto& model_comp = entity.get<model_component>();
    const auto& model = model_comp.get_drawn_model();
    if(!model.is_valid())
    {
        return;
    }
    const auto& camera = run.render_cam;
    const auto camera_position = camera.get_position();
    // For offsets from the camera: the translucency velocity pass draws from it (camera::set_pass_view_proj).
    const math::transform prev_vp(camera.get_prev_view_projection_from_current_unjittered());
    auto extras = model_comp.get_submit_extras(false);
    extras.material_pass = model_material_pass::forward;
    extras.prev_world_transform = &model_comp.get_prev_world_transform();
    extras.prev_submesh_transforms = &model_comp.get_prev_submesh_transforms();
    extras.prev_skinning_transforms = &model_comp.get_prev_skinning_transforms();
    // A morphed model's motion includes its shape's, as in the velocity pass.
    const auto* morph_deform = model_comp.get_morph_deform_binding();
    const bool draws_morph_motion =
        morph_deform != nullptr && morph_deform->deforms(model.get_lod(element.lod_data.current_lod_index).get(false).get());
    extras.morph_previous_positions = draws_morph_motion;

    model::submit_callbacks callbacks;
    callbacks.setup_begin = [&](const model::submit_callbacks::params& submit_params)
    {
        velocity_geom_program& prog = get_model_velocity_program(submit_params.skinned, draws_morph_motion);
        prog.program->begin();
        gfx::set_uniform(prog.u_prev_view_proj, prev_vp.get_matrix());
    };
    callbacks.setup_params_per_submesh = [&](const model::submit_callbacks::params& submit_params, const material& mat)
    {
        const uint8_t discard = submit_params.preserve_state ? BGFX_DISCARD_NONE : BGFX_DISCARD_ALL;
        const auto* graph = mat.safe_cast<graph_material>();
        if(graph == nullptr || !writes_translucent_velocity(*graph))
        {
            bgfx::discard(discard);
            return;
        }
        velocity_geom_program& prog = get_model_velocity_program(submit_params.skinned, draws_morph_motion);
        // A World Position Offset moves the vertices in the material's own vertex shader, as in the velocity pass.
        auto* offset_program = begin_model_offset_velocity_program(mat, submit_params.skinned, draws_morph_motion, camera_position);
        // The scene's depth decides what the surface covers; the surface writes none.
        const uint64_t cull_state = mat.get_cull_state(submit_params.mirrored);
        bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | gfx::depth_test_nearer_or_equal | cull_state);
        bgfx::submit(view, offset_program != nullptr ? offset_program->native_handle() : prog.program->native_handle(), 0, discard);
    };
    callbacks.setup_end = [&](const model::submit_callbacks::params& submit_params)
    {
        velocity_geom_program& prog = get_model_velocity_program(submit_params.skinned, draws_morph_motion);
        prog.program->end();
    };
    const auto& culling_cam = run.culling.cam;
    model.submit(entity.get<transform_component>().get_transform_global(),
                 model_comp.get_submesh_transforms(),
                 model_comp.get_skinning_transforms(),
                 element.lod_data.current_lod_index,
                 callbacks,
                 &culling_cam.get_frustum(),
                 &culling_cam,
                 extras);
}

auto deferred::collect_translucent_gi_points(const math::vec3& eye) -> const std::vector<math::vec4>*
{
    translucent_gi_points_.clear();
    translucent_gi_marked_.assign(translucent_models_.size(), 0);
    particle_gi_candidates_.clear();
    particle_gi_marked_.clear();
    particle_gi_marks_.clear();
    // The nearest models first: past the budget, the farthest get no points and their lookups take the sky's light. Every
    // model with GI variants draws them, its traced reflections with them, near or far: a lake past the radiance cache's
    // reach keeps its reflections, and none switches between the two looks as the camera moves.
    auto& order = translucent_gi_order_;
    order.clear();
    for(size_t i = 0; i < translucent_models_.size(); ++i)
    {
        if(translucent_reads_[i].has_gi_variant)
        {
            const auto center = translucent_models_[i].entity.get<model_component>().get_world_bounds().get_center();
            order.emplace_back(math::distance2(eye, center), i);
        }
    }
    std::sort(order.begin(), order.end());
    for(const auto& [distance, index] : order)
    {
        const auto& bounds = translucent_models_[index].entity.get<model_component>().get_world_bounds();
        add_translucent_gi_points(bounds, eye);
        translucent_gi_marked_[index] = 1;
    }
    collect_particle_gi_points(eye);
    return translucent_gi_points_.empty() ? nullptr : &translucent_gi_points_;
}

auto deferred::has_translucent_gi_readers() const -> bool
{
    return std::any_of(translucent_gi_marked_.begin(),
                       translucent_gi_marked_.end(),
                       [](char is_marked)
                       {
                           return is_marked != 0;
                       });
}

void deferred::collect_particle_gi_points(const math::vec3& eye)
{
    if(current_run_->runs_particle_step())
    {
        collect_particle_gi_emitters(current_run_->scn, current_run_->culling, current_run_->dt, particle_gi_candidates_);
    }
    // The nearest emitters first, as the models: the ones past what the models left, or past the emitters' own share,
    // go without, whole.
    auto& order = translucent_gi_order_;
    order.clear();
    for(size_t i = 0; i < particle_gi_candidates_.size(); ++i)
    {
        order.emplace_back(math::distance2(eye, particle_gi_candidates_[i].bounds.get_center()), i);
    }
    std::sort(order.begin(), order.end());
    for(const auto& [distance, index] : order)
    {
        const auto& emitter = particle_gi_candidates_[index];
        if(add_particle_gi_points(emitter.bounds, eye))
        {
            particle_gi_marked_.push_back(emitter.handle);
        }
    }
    set_particle_gi_emitters(particle_gi_marked_);
}

auto deferred::add_particle_gi_points(const math::bbox& bounds, const math::vec3& eye) -> bool
{
    auto& candidates = translucent_gi_model_points_;
    candidates.clear();
    // A box no clipmap reaches has no point: its particles read no probe and take the sky's light.
    if(!gi_radiance_cache::make_volume_points(bounds, eye, max_gi_points_per_model, candidates) || candidates.empty())
    {
        return false;
    }
    const size_t points_left = gi_radiance_cache::max_surface_points - translucent_gi_points_.size();
    return particle_gi_marks_.add(candidates, points_left, max_particle_gi_probes, translucent_gi_points_);
}

void deferred::add_translucent_gi_points(const math::bbox& bounds, const math::vec3& eye)
{
    // A cell apart, else two or four cells apart for a model too large for its share. A model larger still (a lake)
    // keeps the points of the widest spacing that fit, the finest clipmap's first: the radiance cache lights its part
    // near the camera, the rest takes the sky's light.
    const size_t budget = std::min(gi_radiance_cache::max_surface_points - translucent_gi_points_.size(), max_gi_points_per_model);
    for(const float spacing : {1.0f, 2.0f, 4.0f})
    {
        translucent_gi_model_points_.clear();
        if(gi_radiance_cache::make_surface_points(bounds, eye, budget, spacing, translucent_gi_model_points_))
        {
            break;
        }
    }
    translucent_gi_points_.insert(translucent_gi_points_.end(), translucent_gi_model_points_.begin(), translucent_gi_model_points_.end());
}

auto deferred::get_order_independent_key(const math::vec3& eye) const -> translucent_mesh_list::key
{
    // The composite sorts as one object: the box around every model with an Order Independent surface.
    math::bbox bounds;
    int32_t sort_priority = std::numeric_limits<int32_t>::max();
    for(size_t i = 0; i < translucent_order_independent_.size(); ++i)
    {
        const auto& model_comp = translucent_models_[translucent_order_independent_[i]].entity.get<model_component>();
        const math::bbox& model_bounds = model_comp.get_world_bounds();
        if(i == 0)
        {
            bounds = model_bounds;
        }
        else
        {
            bounds.add_point(model_bounds.min);
            bounds.add_point(model_bounds.max);
        }
        sort_priority = std::min(sort_priority, model_comp.get_sort_priority());
    }
    return {sort_priority, math::distance2(eye, bounds.get_center())};
}

auto deferred::draws_with_gi(const graph_material& graph, size_t index) const -> bool
{
    const auto* cache = get_forward_gi_cache();
    const bool is_marked = index < translucent_gi_marked_.size() && translucent_gi_marked_[index] != 0;
    return graph.has_gi_variant() && is_marked && cache != nullptr && cache->has_surface_sh();
}

auto deferred::draws_with_gi_reflections(const graph_material& graph, size_t index) const -> bool
{
    return graph.has_gi_reflection_variant() && forward_uses_gi_reflections_ && draws_with_gi(graph, index);
}

auto deferred::draw_gi_reflection_layer_model(bgfx::ViewId view,
                                              size_t index,
                                              const run_context& run,
                                              const gfx::texture::ptr& opaque_depth,
                                              const math::vec4& layer_target) -> bool
{
    const auto& element = translucent_models_[index];
    const auto& entity = element.entity;
    if(!entity.valid() || !entity.all_of<model_component, transform_component>())
    {
        return false;
    }
    auto& model_comp = entity.get<model_component>();
    const auto& model = model_comp.get_drawn_model();
    if(!model.is_valid())
    {
        return false;
    }
    const auto& camera = run.render_cam;
    const auto& world_transform = entity.get<transform_component>().get_transform_global();
    const auto camera_pos = camera.get_position();
    const auto clip_planes = pipeline::get_material_clip_planes(camera);
    auto extras = model_comp.get_submit_extras(false);
    extras.material_pass = model_material_pass::forward;
    math::vec3 lod_params{0.0f};
    bool drew = false;

    model::submit_callbacks callbacks;
    callbacks.setup_begin = [&](const model::submit_callbacks::params& submit_params)
    {
        geom_program& prog = submit_params.skinned ? geom_program_skinned_ : geom_program_;
        gfx::set_uniform(prog.u_camera_wpos, camera_pos);
        gfx::set_uniform(prog.u_camera_clip_planes, clip_planes);
    };
    callbacks.setup_params_per_instance = [&](const model::submit_callbacks::params& submit_params)
    {
        geom_program& prog = submit_params.skinned ? geom_program_skinned_ : geom_program_;
        gfx::set_uniform(prog.u_lod_params, lod_params);
    };
    callbacks.setup_params_per_submesh = [&](const model::submit_callbacks::params& submit_params, const material& mat)
    {
        const uint8_t discard = submit_params.preserve_state ? BGFX_DISCARD_NONE : BGFX_DISCARD_ALL;
        const auto* graph = mat.safe_cast<graph_material>();
        geom_program& prog = submit_params.skinned ? geom_program_skinned_ : geom_program_;
        const bool is_drawn = graph != nullptr && graph->has_gi_reflection_variant();
        gpu_program* program = is_drawn ? graph_material_programs_.begin(*graph, prog.vertex_variant, "gi_layer") : nullptr;
        if(program == nullptr)
        {
            // Not such a surface, or its layer variant is not compiled yet: it reads no traced reflection either.
            bgfx::discard(discard);
            return;
        }
        graph_material_programs_.submit_values(*graph);
        bind_forward_gi_layer(graph->get_scene_textures(), opaque_depth, layer_target);
        // The nearest such surface wins; both faces of a two-sided one take part.
        const uint64_t cull = graph->get_cull_state(submit_params.mirrored);
        bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_WRITE_Z | gfx::depth_test_nearer | cull);
        bgfx::submit(view, program->native_handle(), 0, discard);
        drew = true;
    };
    callbacks.setup_end = [&](const model::submit_callbacks::params&)
    {
    };

    const auto& submesh_transforms = model_comp.get_submesh_transforms();
    const auto& skinning_matrices = model_comp.get_skinning_transforms();
    const auto& culling_cam = run.culling.cam;
    for_each_shown_lod(element.lod_data,
                       [&](uint32_t model_lod, float fade_param)
                       {
                           lod_params.x = fade_param;
                           model.submit(world_transform,
                                        submesh_transforms,
                                        skinning_matrices,
                                        model_lod,
                                        callbacks,
                                        &culling_cam.get_frustum(),
                                        &culling_cam,
                                        extras);
                       });
    return drew;
}

auto deferred::writes_translucent_velocity(const graph_material& graph) -> bool
{
    // A prepass puts the surface's depth in the scene's: its motion goes with it, so TAA reprojects the two alike.
    return graph.writes_velocity() || graph.has_depth_prepass();
}

auto deferred::get_translucent_reads(const visibility_data& element) -> translucent_reads
{
    translucent_reads reads;
    const auto& model = element.entity.get<model_component>().get_drawn_model();
    for(uint32_t slot = 0; slot < uint32_t(model.get_shared_materials().size()); ++slot)
    {
        const auto mat = model.get_render_material(slot);
        const auto* graph = mat ? mat->safe_cast<graph_material>() : nullptr;
        if(graph != nullptr && graph->is_forward())
        {
            reads.has_order_independent = reads.has_order_independent || graph->is_order_independent();
            reads.has_sorted = reads.has_sorted || !graph->is_order_independent();
            reads.has_depth_prepass = reads.has_depth_prepass || graph->has_depth_prepass();
            reads.has_gi_variant = reads.has_gi_variant || graph->has_gi_variant();
            reads.has_gi_reflections = reads.has_gi_reflections || graph->has_gi_reflection_variant();
            reads.writes_velocity = reads.writes_velocity || writes_translucent_velocity(*graph);
            reads.scene_textures |= graph->get_scene_textures();
        }
    }
    return reads;
}

auto deferred::find_forward_probe(const run_context& run, const math::vec3& position) const -> forward_probe
{
    forward_probe result;
    float best_radius = std::numeric_limits<float>::max();
    entt::entity environment = entt::null;
    entt::entity best = entt::null;
    for(const auto e : translucent_probes_)
    {
        const auto& probe_comp = run.scn.registry->get<reflection_probe_component>(e);
        const auto& probe = probe_comp.get_probe();
        if(probe.method == reflect_method::environment)
        {
            environment = environment == entt::null ? e : environment;
            continue;
        }
        const auto& world = run.scn.registry->get<transform_component>(e).get_transform_global();
        float radius = 0.0f;
        bool is_inside = false;
        if(probe.type == probe_type::sphere)
        {
            radius = probe.get_sphere_radius(world.get_scale());
            is_inside = math::distance(position, world.get_position()) < radius;
        }
        else
        {
            math::transform box = world;
            box.scale(probe.box_data.extents);
            const math::vec3 local = math::inverse(box).transform_coord(position);
            radius = probe.get_box_influence_radius(world.get_scale());
            is_inside = math::abs(local.x) <= 1.0f && math::abs(local.y) <= 1.0f && math::abs(local.z) <= 1.0f;
        }
        if(is_inside && radius < best_radius)
        {
            best_radius = radius;
            best = e;
        }
    }
    const entt::entity chosen = best != entt::null ? best : environment;
    if(chosen == entt::null)
    {
        return result;
    }
    auto& probe_comp = run.scn.registry->get<reflection_probe_component>(chosen);
    const auto& probe = probe_comp.get_probe();
    const auto& cubemap = probe_comp.get_cubemap_prefiltered();
    const auto& world = run.scn.registry->get<transform_component>(chosen).get_transform_global();
    const auto& scale = world.get_scale();
    const float intensity = probe.intensity * get_pre_exposure(run.rview).value;
    const float prefiltered = probe_comp.get_apply_prefilter() ? 1.0f : 0.0f;
    result.cubemap = cubemap->native_handle();
    result.data[1] = math::vec4(float(cubemap->info.numMips), intensity, prefiltered, 0.0f);
    result.data[3] = math::vec4(probe_comp.get_captured_offset(), 0.0f);
    // The translucency pass draws around the camera (camera::set_pass_view_proj): the probe as offsets from it.
    const math::vec3& camera_position = run.render_cam.get_position();
    const math::vec3 probe_offset = world.get_position() - camera_position;
    if(probe.type == probe_type::sphere)
    {
        result.type = forward_probe::kind::sphere;
        result.data[0] = math::vec4(probe_offset, probe.get_sphere_radius(scale));
        return result;
    }
    math::transform box = world;
    box.scale(probe.box_data.extents);
    result.type = forward_probe::kind::box;
    result.data[0] = math::vec4(probe_offset, probe.get_box_influence_radius(scale));
    result.data[2] = math::vec4(probe.box_data.extents, probe.box_data.transition_distance);
    // Inverted and moved by the camera in double, so neither large position is rounded into it.
    result.inv_world = math::mat4(glm::inverse(glm::dmat4(box.get_matrix())) *
                                  glm::translate(glm::dmat4(1.0), glm::dvec3(camera_position)));
    return result;
}

namespace
{
/// The blend state of a surface of the translucency pass (fs_material_graph_forward.sh), with the reactive target's MAX
/// blend when @p has_reactive_target.
auto get_translucent_blend_state(material_blend_mode mode, bool has_reactive_target) -> uint64_t
{
    uint64_t blend = BGFX_STATE_BLEND_FUNC(BGFX_STATE_BLEND_ONE, BGFX_STATE_BLEND_INV_SRC_ALPHA);
    if(mode == material_blend_mode::additive)
    {
        blend = BGFX_STATE_BLEND_ADD;
    }
    else if(mode == material_blend_mode::modulate)
    {
        blend = BGFX_STATE_BLEND_MULTIPLY;
    }
    return blend | (has_reactive_target ? BGFX_STATE_BLEND_INDEPENDENT : 0);
}
} // namespace

auto deferred::submit_forward_surface(bgfx::ViewId view,
                                      const graph_material& graph,
                                      geom_program& prog,
                                      const math::bbox& bounds,
                                      const forward_probe& probe,
                                      bool uses_gi_reflections,
                                      bool uses_gi,
                                      bool order_independent,
                                      bool is_mirrored,
                                      uint8_t discard) -> uint32_t
{
    // Until a variant is compiled the surface draws the next one down.
    const char* plain_variant = order_independent ? "oit" : gfx::shader::DEFAULT_VARIANT;
    gpu_program* program =
        uses_gi_reflections ? graph_material_programs_.begin(graph, prog.vertex_variant, order_independent ? "oit_gi_reflect" : "gi_reflect")
                            : nullptr;
    if(program == nullptr)
    {
        uses_gi_reflections = false;
        program = uses_gi ? graph_material_programs_.begin(graph, prog.vertex_variant, order_independent ? "oit_gi" : "gi") : nullptr;
    }
    if(program == nullptr)
    {
        uses_gi = false;
        program = graph_material_programs_.begin(graph, prog.vertex_variant, plain_variant);
    }
    if(program == nullptr)
    {
        // Not compiled yet: the surface draws once its shader is there.
        bgfx::discard(discard);
        return 0;
    }
    const bool has_reactive_target = forward_has_reactive_target_;
    graph_material_programs_.submit_values(graph);
    bind_forward_lighting(bounds,
                          graph.get_shading_model() == material_shading_model::default_lit,
                          probe,
                          graph.get_scene_textures(),
                          uses_gi,
                          uses_gi_reflections);
    if(order_independent)
    {
        // Weighed sums in any order (fs_material_graph_forward.sh FORWARD_OIT): one blend serves both targets.
        const uint64_t sums = BGFX_STATE_BLEND_FUNC_SEPARATE(BGFX_STATE_BLEND_ONE,
                                                             BGFX_STATE_BLEND_ONE,
                                                             BGFX_STATE_BLEND_ZERO,
                                                             BGFX_STATE_BLEND_INV_SRC_ALPHA);
        bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | gfx::depth_test_nearer | sums |
                       graph.get_cull_state(is_mirrored));
        bgfx::submit(view, program->native_handle(), 0, discard);
        return 1;
    }
    const uint32_t blend_rgba = has_reactive_target ? ps_soa::reactive_blend_rgba : 0u;
    if(graph.has_depth_prepass())
    {
        // The depth first, then the colour where it is the nearest layer: both faces of a two-sided surface at once.
        const uint64_t cull = graph.get_cull_state(is_mirrored);
        bgfx::setState(BGFX_STATE_WRITE_Z | gfx::depth_test_nearer | BGFX_STATE_MSAA | cull);
        bgfx::submit(view, program->native_handle(), 0, BGFX_DISCARD_NONE);
        bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | gfx::depth_test_nearer_or_equal | BGFX_STATE_MSAA | cull |
                           get_translucent_blend_state(graph.get_blend_mode(), has_reactive_target),
                       blend_rgba);
        bgfx::submit(view, program->native_handle(), 0, discard);
        return 1;
    }
    const uint64_t base = BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | gfx::depth_test_nearer | BGFX_STATE_MSAA |
                          get_translucent_blend_state(graph.get_blend_mode(), has_reactive_target);
    const bool is_two_sided = graph.get_cull_type() == cull_type::none;
    if(is_two_sided)
    {
        // Two sided: the back faces first, then the front ones over them.
        bgfx::setState(base | get_cull_state(cull_type::clockwise, is_mirrored), blend_rgba);
        bgfx::submit(view, program->native_handle(), 0, BGFX_DISCARD_NONE);
        bgfx::setState(base | get_cull_state(cull_type::counter_clockwise, is_mirrored), blend_rgba);
    }
    else
    {
        bgfx::setState(base | graph.get_cull_state(is_mirrored), blend_rgba);
    }
    bgfx::submit(view, program->native_handle(), 0, discard);
    return is_two_sided ? 2 : 1;
}

void deferred::draw_translucent_model(bgfx::ViewId view, size_t index, const run_context& run, bool order_independent)
{
    const auto& element = translucent_models_[index];
    const auto& entity = element.entity;
    if(!entity.valid() || !entity.all_of<model_component, transform_component>())
    {
        return;
    }
    auto& model_comp = entity.get<model_component>();
    const auto& model = model_comp.get_drawn_model();
    if(!model.is_valid())
    {
        return;
    }
    const auto& camera = run.render_cam;
    const auto& world_transform = entity.get<transform_component>().get_transform_global();
    const math::bbox bounds = model_comp.get_world_bounds();
    const forward_probe& probe = translucent_model_probes_[index];
    const auto camera_pos = camera.get_position();
    const auto clip_planes = pipeline::get_material_clip_planes(camera);
    auto extras = model_comp.get_submit_extras(false);
    extras.material_pass = model_material_pass::forward;
    math::vec3 lod_params{0.0f};

    model::submit_callbacks callbacks;
    callbacks.setup_begin = [&](const model::submit_callbacks::params& submit_params)
    {
        geom_program& prog = submit_params.skinned ? geom_program_skinned_ : geom_program_;
        gfx::set_uniform(prog.u_camera_wpos, camera_pos);
        gfx::set_uniform(prog.u_camera_clip_planes, clip_planes);
    };
    callbacks.setup_params_per_instance = [&](const model::submit_callbacks::params& submit_params)
    {
        geom_program& prog = submit_params.skinned ? geom_program_skinned_ : geom_program_;
        gfx::set_uniform(prog.u_lod_params, lod_params);
    };
    callbacks.setup_params_per_submesh = [&](const model::submit_callbacks::params& submit_params, const material& mat)
    {
        const uint8_t discard = submit_params.preserve_state ? BGFX_DISCARD_NONE : BGFX_DISCARD_ALL;
        const auto* graph = mat.safe_cast<graph_material>();
        geom_program& prog = submit_params.skinned ? geom_program_skinned_ : geom_program_;
        // The sorted draws and the order-independent ones each take their own surfaces.
        const bool is_drawn = graph != nullptr && graph->is_forward() && graph->is_order_independent() == order_independent;
        if(!is_drawn)
        {
            bgfx::discard(discard);
            return;
        }
        // Lit surfaces take the GI's light in their "gi" variants where the run's GI updated its radiance cache, and with
        // GI Reflections the traced reflections of their front layer in their "gi_reflect" variants.
        stats_.drawn_translucent_submeshes += submit_forward_surface(view,
                                                                     *graph,
                                                                     prog,
                                                                     bounds,
                                                                     probe,
                                                                     draws_with_gi_reflections(*graph, index),
                                                                     draws_with_gi(*graph, index),
                                                                     order_independent,
                                                                     submit_params.mirrored,
                                                                     discard);
    };
    callbacks.setup_end = [&](const model::submit_callbacks::params&)
    {
    };

    const auto& submesh_transforms = model_comp.get_submesh_transforms();
    const auto& skinning_matrices = model_comp.get_skinning_transforms();
    const auto& culling_cam = run.culling.cam;
    for_each_shown_lod(element.lod_data,
                       [&](uint32_t model_lod, float fade_param)
                       {
                           lod_params.x = fade_param;
                           model.submit(world_transform,
                                        submesh_transforms,
                                        skinning_matrices,
                                        model_lod,
                                        callbacks,
                                        &culling_cam.get_frustum(),
                                        &culling_cam,
                                        extras);
                       });
}

} // namespace rendering
} // namespace unravel
