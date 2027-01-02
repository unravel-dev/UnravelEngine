#include "cluster_pass.h"
#include "gpu_frame_counts.h"
#include "pass_helpers.h"

#include <engine/assets/asset_manager.h>
#include <engine/engine.h>
#include <engine/profiler/profiler.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/gpu_resource_utils.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/model_render_records.h>
#include <engine/rendering/pipeline/culling_view.h>

#include <graphics/device_caps.h>
#include <graphics/render_pass.h>
#include <logging/logging.h>

#include <algorithm>
#include <utility>

namespace unravel
{
namespace
{

/// Of fs_cluster.eshader.
constexpr uint8_t cluster_debug_shown_stage = 0;
constexpr uint8_t cluster_debug_records_stage = 1;

/// Whether the compute shaders are to draw small triangles of @p list: there are enough of them, and the tiles know all draws.
auto should_fill(const cluster_draw_list& list) -> bool
{
    return pays_to_fill(list) && list.get_draw_count() <= cluster_tile_draws;
}

} // namespace

void cluster_pass::cluster_programs::cache_uniforms()
{
    cache_uniform(debug_draw.get(), u_cluster_debug, "u_cluster_debug", bgfx::UniformType::Vec4);
    cache_uniform(debug.get(), s_cluster_colors, "s_cluster_colors", bgfx::UniformType::Sampler);
}

cluster_pass::~cluster_pass() = default;

void cluster_pass::init(rtti::context& ctx)
{
    // Uniforms before programs: the OpenGL renderer wires a program's uniforms at link time.
    programs_.cache_uniforms();
    writer_.init(ctx);
}

void cluster_pass::set_debug_view_wanted(bool is_wanted)
{
    if(is_debug_view_wanted_ == is_wanted)
    {
        return;
    }
    is_debug_view_wanted_ = is_wanted;
    programs_.debug_draw.reset();
    programs_.debug.reset();
    if(is_wanted)
    {
        programs_.debug_draw = std::make_unique<gpu_program>(get_cluster_shader("vs_cluster"), get_cluster_shader("fs_cluster"));
        const auto quad = engine::context().get_cached<asset_manager>().get_asset<gfx::shader>("engine:/data/shaders/vs_clip_quad.eshader");
        programs_.debug = std::make_unique<gpu_program>(quad, get_cluster_shader("fs_cluster_debug"));
    }
}

void cluster_pass::set_fills_wanted(bool is_wanted)
{
    writer_.set_fill(is_wanted ? cluster_fill::surfaces : cluster_fill::nothing);
    if(is_wanted != bool(surface_shader_))
    {
        surface_shader_ = is_wanted ? get_cluster_shader("vs_cluster_tiles") : asset_handle<gfx::shader>();
    }
}

void cluster_pass::begin_run(cluster_store& store,
                             const camera& cam,
                             const rendering::culling_view& culling,
                             const usize32_t& size,
                             float allowed_pixels)
{
    if(!writer_.begin())
    {
        return;
    }
    view_ = cluster_view::make(culling.cam, cam, size, allowed_pixels);
    store.update();
    store_ = &store;
}

void cluster_pass::begin_phase()
{
    if(phase_count_ == phases_.size())
    {
        phases_.push_back(std::make_unique<phase_draws>());
    }
    phases_[phase_count_++]->view = gfx::render_pass("Clusters/Cull").id;
}

auto cluster_pass::takes(const drawn_model& drawn, const model_draw& draw) -> bool
{
    return draws_from_clusters(*store_, drawn, draw);
}

auto cluster_pass::add(const drawn_model& drawn, const model_draw& draw, const batch_instance& instance) -> bool
{
    const auto key = draw.get_cluster_key();
    auto& batches = phases_[phase_count_ - 1]->batches[instance.prev_world_transform_ptr != nullptr];
    auto* batch = batches.find_or_add_batch(key,
                                            batch_collector::get_key_hash(key),
                                            [&]()
                                            {
                                                return drawn.make_batch_key(draw, key);
                                            });
    if(batch != nullptr)
    {
        batch->add_instance(instance);
    }
    return batch != nullptr;
}

auto cluster_pass::list_draws(phase_draws& phase, const surface_program_finder& find_surface_program) const -> bool
{
    phase.surface_programs.clear();
    const bool fills = bool(surface_shader_);
    for(auto& batches : phase.batches)
    {
        // Opaque geometry needs no distance sorting.
        batches.prepare_batches({});
    }
    phase.list.fill(view_,
                    cluster_draw_buffers::get_room(view_),
                    [&]()
                    {
                        for(const bool moves : {false, true})
                        {
                            for(auto* batch : phase.batches[moves].get_prepared_batches())
                            {
                                const cull_type cull = get_drawn_cull(batch->key.material_ptr->get_cull_type(), batch->key.is_mirrored);
                                // The velocity pass finds what moves by the depth that the rasterizer gave it.
                                gpu_program* surface_program = fills && !moves ? find_surface_program(*batch) : nullptr;
                                phase.list.add_batch(*store_, *batch, cull, surface_program != nullptr);
                                if(fills)
                                {
                                    phase.surface_programs.resize(phase.list.get_draw_count(), surface_program);
                                }
                            }
                        }
                    });
    return phase.list.get_draw_count() > 0;
}

void cluster_pass::dispatch_phase(const occlusion_input& occlusion, const surface_program_finder& find_surface_program)
{
    APP_SCOPE_PERF("Rendering/Clusters");
    phase_draws& phase = *phases_[phase_count_ - 1];
    if(list_draws(phase, find_surface_program))
    {
        phase.buffers = &writer_.dispatch(phase.view, phase.list, *store_, phase_count_ - 1, occlusion, should_fill(phase.list));
    }
}

auto cluster_pass::has_draws() const -> bool
{
    return std::any_of(phases_.begin(),
                       phases_.begin() + ptrdiff_t(phase_count_),
                       [](const std::unique_ptr<phase_draws>& phase)
                       {
                           return phase->buffers != nullptr;
                       });
}

auto cluster_pass::has_phase_draws() const -> bool
{
    return phases_[phase_count_ - 1]->buffers != nullptr;
}

void cluster_pass::dispatch_revealed(bgfx::ViewId view, const occlusion_pyramid* pyramid)
{
    const phase_draws& phase = *phases_[phase_count_ - 1];
    if(phase.buffers != nullptr && phase.buffers->has_second_pass)
    {
        writer_.dispatch_revealed(view, phase.list, *store_, *phase.buffers, pyramid);
    }
}

void cluster_pass::end_run()
{
    for(size_t i = 0; i < phase_count_; ++i)
    {
        for(auto& batches : phases_[i]->batches)
        {
            batches.clear();
        }
        phases_[i]->list.clear();
        phases_[i]->buffers = nullptr;
    }
    phase_count_ = 0;
    store_ = nullptr;
}

void cluster_pass::submit(bgfx::ViewId view, bgfx::ViewId revealed_view, bgfx::ProgramHandle program, size_t phase, const batch_group& batch) const
{
    writer_.submit(view, revealed_view, program, *batch.key.mesh_ptr, *store_, *phases_[phase]->buffers, batch.draw);
}

void cluster_pass::submit_filled(bgfx::ViewId view, bgfx::ViewId revealed_view, uint32_t stencil) const
{
    const phase_draws& phase = *phases_[phase_count_ - 1];
    if(phase.buffers != nullptr)
    {
        writer_.submit_filled(view, revealed_view, BGFX_STATE_WRITE_Z | gfx::depth_test_nearer, stencil, *phase.buffers);
    }
}

auto cluster_pass::draw_surface_owners(gfx::render_view& rview, const gfx::texture::ptr& depth) const -> gfx::texture::ptr
{
    constexpr const char* TARGET = "CLUSTER_SURFACE_OWNERS";
    // ClusterDrawDepth of clusters/clusters.sh is made for 16 bits.
    const auto owners =
        rview.tex_acquire_transient(TARGET, {.size = depth->get_size(), .format = bgfx::TextureFormat::D16, .flags = BGFX_TEXTURE_RT});
    gfx::render_pass pass("G-Buffer/Surface Owners");
    pass.bind(rview.fbo_acquire_transient(TARGET, {owners}).get());
    pass.clear(BGFX_CLEAR_DEPTH, 0, 0.0f, 0);
    writer_.submit_surface_owners(pass.id, *phases_[phase_count_ - 1]->buffers, depth);
    return owners;
}

auto cluster_pass::has_surfaces() const -> bool
{
    const phase_draws& phase = *phases_[phase_count_ - 1];
    return phase.buffers != nullptr && phase.buffers->fill == cluster_fill::surfaces;
}

auto cluster_pass::get_surface_program(const batch_group& batch) const -> gpu_program*
{
    return phases_[phase_count_ - 1]->surface_programs[batch.draw];
}

void cluster_pass::submit_surfaces(bgfx::ViewId view, const batch_group& batch, uint64_t state) const
{
    constexpr uint64_t REPLACED_STATES = BGFX_STATE_DEPTH_TEST_MASK | BGFX_STATE_WRITE_Z | BGFX_STATE_CULL_MASK;
    bgfx::setState((state & ~REPLACED_STATES) | BGFX_STATE_DEPTH_TEST_EQUAL);
    const cluster_draw_buffers& buffers = *phases_[phase_count_ - 1]->buffers;
    writer_.submit_surfaces(view,
                            get_surface_program(batch)->native_handle(),
                            *batch.key.mesh_ptr,
                            *store_,
                            buffers,
                            batch.draw,
                            batch.has_material_overrides);
}

auto cluster_pass::count_run() -> const cluster_stats&
{
    stats_ = {};
    for(size_t i = 0; i < phase_count_; ++i)
    {
        stats_.submeshes += uint32_t(phases_[i]->list.get_instances().size());
        stats_.candidate_clusters += phases_[i]->list.get_cluster_count();
    }
    stats_.opening_meshes = store_->get_opening_meshes();
    return stats_;
}

void cluster_pass::add_counts(gpu_frame_counts& counts, bgfx::ViewId view) const
{
    for(size_t i = 0; i < phase_count_; ++i)
    {
        if(phases_[i]->buffers != nullptr)
        {
            add_cluster_counts(counts, view, gpu_count_source::clusters, *phases_[i]->buffers, phases_[i]->list);
        }
    }
}

void cluster_pass::draw_debug_batch(bgfx::ViewId view, const phase_draws& phase, const batch_group& batch, debug_view shows) const
{
    if(batch.instances.empty())
    {
        return;
    }
    bgfx::setBuffer(cluster_debug_shown_stage, phase.buffers->drawn, bgfx::Access::Read);
    store_->bind(cluster_array::clusters, cluster_debug_records_stage);
    gfx::set_uniform(programs_.u_cluster_debug, math::vec4(float(shows), 0.0f, 0.0f, 0.0f));
    bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_WRITE_Z | gfx::depth_test_nearer |
                   batch.key.material_ptr->get_cull_state(batch.key.is_mirrored));
    writer_.submit(view, view, programs_.debug_draw->native_handle(), *batch.key.mesh_ptr, *store_, *phase.buffers, batch.draw);
}

auto cluster_pass::draw_debug(gfx::render_view& rview,
                              const camera& cam,
                              const usize32_t& size,
                              const gfx::frame_buffer::ptr& output,
                              debug_view view) -> std::string
{
    if(!gfx::get_device_caps().has_primitive_id)
    {
        return "This device does not tell pixels their triangle, which the cluster views need.";
    }
    if(!output || !begin_program(programs_.debug_draw) || !begin_program(programs_.debug))
    {
        return "The cluster views' shaders are loading.";
    }
    const char* target_name = "CLUSTER_COLORS";
    const auto colors =
        rview.tex_acquire_transient(target_name, {.size = size, .format = bgfx::TextureFormat::RGBA8, .flags = BGFX_TEXTURE_RT | BGFX_SAMPLER_UVW_CLAMP});
    const auto depth = rview.tex_acquire_transient("CLUSTER_DEPTH", {.size = size, .format = bgfx::TextureFormat::D32F, .flags = BGFX_TEXTURE_RT});
    const auto& target = rview.fbo_acquire_transient(target_name, {colors, depth});

    gfx::render_pass draw_pass("Debug/Clusters Draw");
    draw_pass.bind(target.get());
    draw_pass.clear(BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH, 0x00000000, gfx::camera_far_depth, 0);
    cam.set_pass_view_proj(draw_pass, cam.get_projection());
    for(size_t i = 0; i < phase_count_; ++i)
    {
        const phase_draws& phase = *phases_[i];
        for(const auto& batches : phase.batches)
        {
            for(const auto* batch : batches.get_prepared_batches())
            {
                draw_debug_batch(draw_pass.id, phase, *batch, view);
            }
        }
    }

    gfx::render_pass pass("Debug/Clusters Pass");
    pass.bind(output.get());
    const auto output_size = output->get_size();
    gfx::set_texture(programs_.s_cluster_colors, 0, colors);
    bgfx::setScissor(0, 0, uint16_t(output_size.width), uint16_t(output_size.height));
    bgfx::setState(gfx::clip_quad(1.0f) | BGFX_STATE_WRITE_RGB | BGFX_STATE_BLEND_ALPHA);
    bgfx::submit(pass.id, programs_.debug->native_handle());
    bgfx::setState(BGFX_STATE_DEFAULT);
    bgfx::discard();

    std::string message;
    if(stats_.opening_meshes > 0)
    {
        message = fmt::format("Building the clusters of {} meshes. ", stats_.opening_meshes);
    }
    if(stats_.submeshes == 0)
    {
        message += "No mesh in view is drawn from clusters.";
    }
    return message;
}

} // namespace unravel
