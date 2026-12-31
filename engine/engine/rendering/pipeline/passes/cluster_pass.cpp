#include "cluster_pass.h"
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
constexpr uint8_t cluster_debug_counters_stage = 0;
constexpr uint8_t cluster_debug_triangles_stage = 1;
constexpr uint8_t cluster_debug_drawn_stage = 2;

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
    writer_.init(ctx, true);
    counts_.init(ctx);
}

void cluster_pass::set_debug_view_wanted(bool is_wanted)
{
    if(is_debug_view_wanted_ == is_wanted)
    {
        return;
    }
    is_debug_view_wanted_ = is_wanted;
    writer_.set_writes_triangles(is_wanted);
    programs_.debug_draw.reset();
    programs_.debug.reset();
    if(is_wanted)
    {
        programs_.debug_draw = std::make_unique<gpu_program>(get_cluster_shader("vs_cluster"), get_cluster_shader("fs_cluster"));
        const auto quad = engine::context().get_cached<asset_manager>().get_asset<gfx::shader>("engine:/data/shaders/vs_clip_quad.eshader");
        programs_.debug = std::make_unique<gpu_program>(quad, get_cluster_shader("fs_cluster_debug"));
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
    // The origin camera::set_pass_view_proj draws around.
    origin_ = cam.get_position();
    view_ = cluster_view::make(culling.cam, origin_, float(size.height), allowed_pixels);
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

auto cluster_pass::takes(const drawn_model& drawn, const model_draw& draw, uint32_t finest_lod) -> bool
{
    return draws_from_clusters(*store_, drawn, draw, finest_lod);
}

auto cluster_pass::add(const drawn_model& drawn, const model_draw& draw, const batch_instance& instance) -> bool
{
    // The clusters are those of every level of detail, so one batch takes the model whichever it asks for.
    model_draw full = draw;
    full.lod_index = 0;
    const auto key = full.get_key();
    auto* batch = phases_[phase_count_ - 1]->batches.find_or_add_batch(key,
                                                                       batch_collector::get_key_hash(key),
                                                                       [&]()
                                                                       {
                                                                           return drawn.make_batch_key(full);
                                                                       });
    if(batch != nullptr)
    {
        batch->add_instance(instance);
    }
    return batch != nullptr;
}

auto cluster_pass::list_draws(phase_draws& phase) const -> bool
{
    // Opaque geometry needs no distance sorting.
    phase.batches.prepare_batches({});
    for(auto* batch : phase.batches.get_prepared_batches())
    {
        // The velocity pass draws those that move alone.
        std::partition(batch->instances.begin(),
                       batch->instances.end(),
                       [](const batch_instance& instance)
                       {
                           return instance.prev_world_transform_ptr != nullptr;
                       });
    }
    phase.list.fill(view_,
                    origin_,
                    cluster_draw_buffers::get_most_room(),
                    [&]()
                    {
                        for(auto* batch : phase.batches.get_prepared_batches())
                        {
                            const cull_type cull = get_drawn_cull(batch->key.material_ptr->get_cull_type(), batch->key.is_mirrored);
                            phase.list.add_batch(*store_, *batch, cull);
                        }
                    });
    return !phase.list.get_draws().empty();
}

void cluster_pass::dispatch_phase(const occlusion_input& occlusion)
{
    APP_SCOPE_PERF("Rendering/Clusters");
    phase_draws& phase = *phases_[phase_count_ - 1];
    if(!list_draws(phase))
    {
        return;
    }
    phase.buffers = &writer_.dispatch(phase.view, phase.list, *store_, phase_count_ - 1, occlusion);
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
        phases_[i]->batches.clear();
        phases_[i]->list.clear();
        phases_[i]->buffers = nullptr;
    }
    phase_count_ = 0;
    store_ = nullptr;
}

void cluster_pass::submit(bgfx::ViewId view,
                          bgfx::ViewId revealed_view,
                          bgfx::ProgramHandle program,
                          size_t phase,
                          const batch_group& batch,
                          uint32_t count) const
{
    cluster_draw_writer::submit(view, revealed_view, program, *batch.key.mesh_ptr, *phases_[phase]->buffers, batch.first_draw, count);
}

auto cluster_pass::count_run(bool counts_drawn) -> const cluster_stats&
{
    stats_ = {};
    if(counts_drawn || is_debug_view_wanted_)
    {
        read_back_counts();
    }
    for(size_t i = 0; i < phase_count_; ++i)
    {
        stats_.submeshes += uint32_t(phases_[i]->list.get_draws().size());
        stats_.tested_clusters += phases_[i]->list.get_cluster_count();
    }
    if(stats_.submeshes > 0)
    {
        stats_.add(counts_.get_last());
    }
    stats_.opening_meshes = store_->get_opening_meshes();
    return stats_;
}

void cluster_pass::read_back_counts()
{
    // Every frame makes them, or the passes after them would change their places in the frame.
    const gfx::render_pass copy_pass("Clusters/Counts");
    const gfx::render_pass read_pass("Clusters/Count Readback");
    counts_.begin_run(true);
    for(size_t i = 0; i < phase_count_; ++i)
    {
        if(phases_[i]->buffers != nullptr)
        {
            counts_.copy(copy_pass.id, *phases_[i]->buffers);
        }
    }
    counts_.read(read_pass.id);
}

void cluster_pass::draw_debug_batch(bgfx::ViewId view, const phase_draws& phase, const batch_group& batch, uint32_t pass_draw, debug_view shows) const
{
    const auto count = uint32_t(batch.instances.size());
    const uint32_t first_draw = pass_draw + batch.first_draw;
    if(count == 0 || !bgfx::isValid(phase.buffers->triangles))
    {
        return;
    }
    bgfx::InstanceDataBuffer instances;
    bgfx::allocInstanceDataBuffer(&instances, count, uint16_t(instance_vertex_data::packed_size()));
    if(instances.num < count)
    {
        return;
    }
    // Every instance carries its draw, which the pixels find their triangles by, and in the matrix's constant last row its
    // model's slot, which tells the places of a mesh apart whatever else the view shows.
    auto* data = reinterpret_cast<instance_vertex_data*>(instances.data);
    uint32_t draw = first_draw;
    for(const batch_instance& instance : batch.instances)
    {
        *data = instance_vertex_data(*instance.world_transform_ptr, float(draw++));
        data->world_matrix[0][3] = float(instance.model_slot);
        ++data;
    }
    bgfx::setInstanceDataBuffer(&instances);
    bgfx::setBuffer(cluster_debug_counters_stage, phase.buffers->counters, bgfx::Access::Read);
    bgfx::setBuffer(cluster_debug_triangles_stage, phase.buffers->triangles, bgfx::Access::Read);
    bgfx::setBuffer(cluster_debug_drawn_stage, phase.buffers->drawn, bgfx::Access::Read);
    gfx::set_uniform(programs_.u_cluster_debug, math::vec4(float(shows), 0.0f, 0.0f, 0.0f));
    bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_WRITE_Z | gfx::depth_test_nearer |
                   batch.key.material_ptr->get_cull_state(batch.key.is_mirrored));
    cluster_draw_writer::submit(view, UINT16_MAX, programs_.debug_draw->native_handle(), *batch.key.mesh_ptr, *phase.buffers, first_draw, count);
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
        for(const auto* batch : phase.batches.get_prepared_batches())
        {
            draw_debug_batch(draw_pass.id, phase, *batch, 0, view);
            if(phase.buffers->has_second_pass)
            {
                draw_debug_batch(draw_pass.id, phase, *batch, phase.buffers->draw_count, view);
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
        return message + "No mesh in view is drawn from clusters.";
    }
    return message + fmt::format("{} of the {} clusters tested are drawn, {} triangles.",
                                 stats_.drawn_clusters,
                                 stats_.tested_clusters,
                                 stats_.drawn_triangles);
}

} // namespace unravel
