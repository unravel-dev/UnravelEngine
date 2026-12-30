#include "cluster_pass.h"
#include "pass_helpers.h"

#include <engine/assets/asset_manager.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/engine.h>
#include <engine/profiler/profiler.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/gpu_resource_utils.h>
#include <engine/rendering/pipeline/culling_view.h>
#include <engine/rendering/pipeline/pipeline.h>
#include <engine/threading/threader.h>

#include <graphics/render_pass.h>

#include <algorithm>
#include <array>
#include <string>

namespace unravel
{
namespace
{

/// The words of the counters (CLUSTER_COUNTER_* in clusters/clusters.sh).
constexpr uint32_t cluster_counter_count = 2;

constexpr const char* cluster_ids_target = "CLUSTER_IDS";

/// The stages of cs_cluster_cull.eshader.
constexpr uint8_t cluster_cull_records_stage = 0;
constexpr uint8_t cluster_cull_instances_stage = 1;
constexpr uint8_t cluster_cull_chunks_stage = 2;
constexpr uint8_t cluster_cull_counters_stage = 3;
constexpr uint8_t cluster_cull_drawn_stage = 4;
/// Of cs_cluster_draw_args.eshader.
constexpr uint8_t cluster_args_counters_stage = 0;
constexpr uint8_t cluster_args_output_stage = 1;
/// Of vs_cluster.eshader.
constexpr uint8_t cluster_draw_rows_stage = 0;
constexpr uint8_t cluster_draw_instances_stage = 1;
constexpr uint8_t cluster_draw_drawn_stage = 2;
/// Of fs_cluster_debug.eshader.
constexpr uint8_t cluster_debug_ids_stage = 0;
constexpr uint8_t cluster_debug_drawn_stage = 1;
/// Of cs_cluster_stats.eshader.
constexpr uint8_t cluster_stats_print_stage = 0;
constexpr uint8_t cluster_stats_counters_stage = 1;

} // namespace

void cluster_pass::cluster_programs::cache_uniforms()
{
    cache_uniform(cull.get(), u_cluster_view, "u_cluster_view", bgfx::UniformType::Vec4, 8);
    cache_uniform(debug.get(), u_cluster_debug, "u_cluster_debug", bgfx::UniformType::Vec4);
    cache_uniform(stats.get(), u_cluster_stats, "u_cluster_stats", bgfx::UniformType::Vec4);
    cache_uniform(debug.get(), s_cluster_ids, "s_cluster_ids", bgfx::UniformType::Sampler);
}

cluster_pass::~cluster_pass()
{
    gpu_resource::destroy_handle(counters_);
    gpu_resource::destroy_handle(drawn_);
    gpu_resource::destroy_handle(args_);
}

void cluster_pass::init(rtti::context& ctx)
{
    auto& am = ctx.get_cached<asset_manager>();
    const auto get_shader = [&](const char* name)
    {
        return am.get_asset<gfx::shader>(std::string("engine:/data/shaders/") + name + ".eshader");
    };
    // Uniforms before programs: the OpenGL renderer wires a program's uniforms at link time.
    programs_.cache_uniforms();
    programs_.cull = std::make_unique<gpu_program>(get_shader("clusters/cs_cluster_cull"));
    programs_.draw_args = std::make_unique<gpu_program>(get_shader("clusters/cs_cluster_draw_args"));
    programs_.stats = std::make_unique<gpu_program>(get_shader("clusters/cs_cluster_stats"));
    programs_.draw = std::make_unique<gpu_program>(get_shader("clusters/vs_cluster"), get_shader("clusters/fs_cluster"));
    programs_.debug = std::make_unique<gpu_program>(get_shader("vs_clip_quad"), get_shader("clusters/fs_cluster_debug"));
    counter_clear_.init(ctx);

    counters_ = gpu_resource::make_uint_buffer(cluster_counter_count);
    drawn_ = gpu_resource::make_compute_uint4_buffer(cluster_max_drawn);
    args_ = bgfx::createIndirectBuffer(1);
}

auto cluster_pass::begin_programs() const -> bool
{
    return counter_clear_.begin() && begin_program(programs_.cull) && begin_program(programs_.draw_args) &&
           begin_program(programs_.draw);
}

void cluster_pass::run(gfx::render_view& rview,
                       const camera& cam,
                       const rendering::culling_view& culling,
                       hpp::span<const rendering::visibility_data> models,
                       const usize32_t& size,
                       float allowed_pixels)
{
    if(!begin_programs())
    {
        return;
    }
    APP_SCOPE_PERF("Rendering/Clusters");
    // The origin camera::set_pass_view_proj draws around.
    const math::vec3& origin = cam.get_position();
    const auto view = cluster_view::make(culling.cam, origin, float(size.height), allowed_pixels);
    auto& pool = *engine::context().get_cached<threader>().pool;
    scene_.begin_view(view, origin);
    for(const rendering::visibility_data& element : models)
    {
        const auto& component = element.entity.get<model_component>();
        const auto& transform = element.entity.get<transform_component>();
        scene_.add_model(pool, component.get_drawn_model(), component.get_submesh_transforms(), transform.get_transform_global().get_matrix());
    }
    if(!scene_.end_view())
    {
        return;
    }
    cull(view);
    draw(rview, cam, size);
}

void cluster_pass::cull(const cluster_view& view)
{
    // Its dispatches run one after another.
    gfx::render_pass pass("Clusters/Cull");
    counter_clear_.dispatch(pass.id, counters_, 0, cluster_counter_count);

    std::array<math::vec4, 8> uniform{};
    std::copy(view.planes.begin(), view.planes.end(), uniform.begin());
    uniform[6] = math::vec4(view.eye, view.error_scale);
    uniform[7] = math::vec4(view.near_distance, float(scene_.get_chunk_count()), 0.0f, 0.0f);
    gfx::set_uniform(programs_.u_cluster_view, uniform.data(), uint16_t(uniform.size()));
    scene_.bind_clusters(cluster_cull_records_stage);
    scene_.bind_instances(cluster_cull_instances_stage);
    scene_.bind_chunks(cluster_cull_chunks_stage);
    bgfx::setBuffer(cluster_cull_counters_stage, counters_, bgfx::Access::ReadWrite);
    bgfx::setBuffer(cluster_cull_drawn_stage, drawn_, bgfx::Access::Write);
    dispatch_folded_groups(pass.id, programs_.cull->native_handle(), scene_.get_chunk_count());

    bgfx::setBuffer(cluster_args_counters_stage, counters_, bgfx::Access::Read);
    bgfx::setBuffer(cluster_args_output_stage, args_, bgfx::Access::Write);
    gfx::dispatch(pass.id, programs_.draw_args->native_handle(), 1, 1, 1);
}

void cluster_pass::draw(gfx::render_view& rview, const camera& cam, const usize32_t& size)
{
    // Read texel by texel: a mean of two numbers is a third triangle.
    constexpr uint64_t target_flags = BGFX_TEXTURE_RT | BGFX_SAMPLER_POINT | BGFX_SAMPLER_UVW_CLAMP;
    const auto ids = rview.tex_acquire_transient(cluster_ids_target,
                                                 {.size = size, .format = bgfx::TextureFormat::RGBA8, .flags = target_flags});
    const auto depth = rview.tex_acquire_transient("CLUSTER_DEPTH",
                                                   {.size = size, .format = bgfx::TextureFormat::D32F, .flags = target_flags});
    const auto& target = rview.fbo_acquire_transient(cluster_ids_target, {ids, depth});

    gfx::render_pass pass("Clusters/Draw");
    pass.bind(target.get());
    pass.clear(BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH, 0x00000000, gfx::camera_far_depth, 0);
    cam.set_pass_view_proj(pass, cam.get_projection());
    scene_.bind_rows(cluster_draw_rows_stage);
    scene_.bind_instances(cluster_draw_instances_stage);
    bgfx::setBuffer(cluster_draw_drawn_stage, drawn_, bgfx::Access::Read);
    bgfx::setVertexCount(cluster_max_triangles * 3);
    bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_WRITE_Z | gfx::depth_test_nearer |
                   get_cull_state(cull_type::counter_clockwise, false));
    gfx::submit_indirect(pass.id, programs_.draw->native_handle(), args_);
    bgfx::setState(BGFX_STATE_DEFAULT);
    bgfx::discard();
}

void cluster_pass::print_counts(shader_print& print, const usize32_t& size)
{
    gfx::render_pass pass("Clusters/Counts");
    print.bind(cluster_stats_print_stage, size);
    bgfx::setBuffer(cluster_stats_counters_stage, counters_, bgfx::Access::Read);
    gfx::set_uniform(programs_.u_cluster_stats, math::vec4(float(scene_.get_cluster_count()), 0.0f, 0.0f, 0.0f));
    gfx::dispatch(pass.id, programs_.stats->native_handle(), 1, 1, 1);
}

auto cluster_pass::draw_debug(gfx::render_view& rview, const gfx::frame_buffer::ptr& output, debug_view view, shader_print& print)
    -> std::string
{
    const uint32_t opening_meshes = scene_.get_opening_meshes();
    std::string message = opening_meshes > 0 ? "Building the clusters of " + std::to_string(opening_meshes) + " meshes." : std::string();
    const auto& ids = rview.tex_find(cluster_ids_target);
    if(!output || !ids || !begin_program(programs_.debug) || !begin_program(programs_.stats))
    {
        return message.empty() ? "No model here is drawn from clusters, or their shaders are loading." : message;
    }
    const auto output_size = output->get_size();
    print_counts(print, output_size);
    gfx::render_pass pass("Debug/Clusters Pass");
    pass.bind(output.get());
    gfx::set_texture(programs_.s_cluster_ids, cluster_debug_ids_stage, ids);
    bgfx::setBuffer(cluster_debug_drawn_stage, drawn_, bgfx::Access::Read);
    gfx::set_uniform(programs_.u_cluster_debug, math::vec4(float(view), 0.0f, 0.0f, 0.0f));
    bgfx::setScissor(0, 0, uint16_t(output_size.width), uint16_t(output_size.height));
    bgfx::setState(gfx::clip_quad(1.0f) | BGFX_STATE_WRITE_RGB | BGFX_STATE_BLEND_ALPHA);
    bgfx::submit(pass.id, programs_.debug->native_handle());
    bgfx::setState(BGFX_STATE_DEFAULT);
    bgfx::discard();
    return message;
}

} // namespace unravel
