#include "cluster_draw_writer.h"
#include "pass_helpers.h"

#include <engine/assets/asset_manager.h>
#include <engine/engine.h>
#include <engine/rendering/gpu_resource_utils.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/render_feature_support.h>

#include <graphics/vertex_buffer.h>

#include <algorithm>
#include <array>
#include <string>

namespace unravel
{
namespace
{

/// The least rows the CPU's buffers are made for.
constexpr uint32_t cluster_least_rows = 256;
/// Threads a group of cs_cluster_draw_args.eshader.
constexpr uint32_t cluster_args_group_size = 64;

/// The share of its triangles that the first of two passes may take: what it hides wrongly needs room too.
constexpr float cluster_first_pass_share = 0.75f;

/// The stages of cluster_cull.sh.
constexpr uint8_t cluster_cull_records_stage = 0;
constexpr uint8_t cluster_cull_instances_stage = 1;
constexpr uint8_t cluster_cull_chunks_stage = 2;
constexpr uint8_t cluster_cull_counters_stage = 3;
constexpr uint8_t cluster_cull_drawn_stage = 4;
constexpr uint8_t cluster_cull_hidden_stage = 5;
/// Of cs_cluster_coarsen.eshader.
constexpr uint8_t cluster_coarsen_counters_stage = 0;
/// Of cs_cluster_draw_args.eshader.
constexpr uint8_t cluster_args_instances_stage = 0;
constexpr uint8_t cluster_args_counters_stage = 1;
constexpr uint8_t cluster_args_draws_stage = 2;
constexpr uint8_t cluster_args_dispatch_stage = 3;
/// Of cs_cluster_indices.eshader.
constexpr uint8_t cluster_indices_words_stage = 0;
constexpr uint8_t cluster_indices_drawn_stage = 1;
constexpr uint8_t cluster_indices_counters_stage = 2;
constexpr uint8_t cluster_indices_output_stage = 3;
constexpr uint8_t cluster_indices_triangles_stage = 4;

} // namespace

auto get_cluster_shader(const char* name) -> asset_handle<gfx::shader>
{
    return engine::context().get_cached<asset_manager>().get_asset<gfx::shader>(std::string("engine:/data/shaders/clusters/") + name + ".eshader");
}

static_assert(cluster_counter_triangles == cluster_counter_clusters + gpu_count_triangles &&
                  cluster_counter_lost == cluster_counter_clusters + gpu_count_lost &&
                  cluster_counter_coarsening == cluster_counter_clusters + gpu_count_error,
              "The first counters of the clusters are in the order of gpu_count_*.");

void add_cluster_counts(gpu_frame_counts& counts,
                        bgfx::ViewId view,
                        gpu_count_source source,
                        const cluster_draw_buffers& buffers,
                        const cluster_draw_list& list)
{
    counts.add(view,
               source,
               {.counters = buffers.counters,
                .first = cluster_counter_clusters,
                .has_all = true,
                .tested = list.get_cluster_count()});
}

void cluster_draw_writer::cluster_programs::cache_uniforms()
{
    cache_uniform(cull.get(), u_cluster_view, "u_cluster_view", bgfx::UniformType::Vec4, 8);
    cache_uniform(draw_args.get(), u_cluster_args, "u_cluster_args", bgfx::UniformType::Vec4);
    cache_uniform(draw_args.get(), u_cluster_pass, "u_cluster_pass", bgfx::UniformType::Vec4);
    occlusion.cache_uniforms();
}

void cluster_draw_writer::cpu_rows::upload(const void* rows, uint32_t row_count)
{
    const uint32_t current_frame = gfx::get_render_frame();
    if(frame != current_frame)
    {
        frame = current_frame;
        used = 0;
    }
    if(used == buffers.size())
    {
        buffers.emplace_back();
    }
    buffer& next = buffers[used++];
    gpu_resource::reserve_buffer(next.handle, next.capacity, {row_count, cluster_least_rows}, &gpu_resource::make_dynamic_uint4_buffer);
    bgfx::update(next.handle, 0, bgfx::copy(rows, row_count * uint32_t(sizeof(cluster_row))));
}

void cluster_draw_writer::cpu_rows::bind(uint8_t stage) const
{
    bgfx::setBuffer(stage, buffers[used - 1].handle, bgfx::Access::Read);
}

cluster_draw_writer::cpu_rows::~cpu_rows()
{
    for(auto& held : buffers)
    {
        gpu_resource::destroy_handle(held.handle);
    }
}

void cluster_draw_writer::init(rtti::context& ctx, bool tests_occlusion)
{
    // Uniforms before programs: the OpenGL renderer wires a program's uniforms at link time.
    programs_.cache_uniforms();
    programs_.cull = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_cull"));
    programs_.count = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_cull"), "count");
    programs_.coarsen = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_coarsen"));
    programs_.draw_args = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_draw_args"));
    programs_.indices = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_indices"));
    if(tests_occlusion && get_render_feature_support().is_available(render_feature::cluster_occlusion))
    {
        programs_.cull_occlusion = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_occlusion"));
        programs_.count_occlusion = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_occlusion"), "count");
        programs_.cull_revealed = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_occlusion"), "revealed");
    }
    counter_clear_.init(ctx);
}

void cluster_draw_writer::set_writes_triangles(bool writes_triangles)
{
    if(writes_triangles_ == writes_triangles)
    {
        return;
    }
    writes_triangles_ = writes_triangles;
    programs_.indices_triangles.reset();
    if(writes_triangles)
    {
        programs_.indices_triangles = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_indices"), "triangles");
    }
}

auto cluster_draw_writer::begin() const -> bool
{
    return counter_clear_.begin() && begin_program(programs_.cull) && begin_program(programs_.count) &&
           begin_program(programs_.coarsen) && begin_program(programs_.draw_args) &&
           begin_program(writes_triangles_ ? programs_.indices_triangles : programs_.indices);
}

auto cluster_draw_writer::can_test_occlusion() const -> bool
{
    return begin_program(programs_.cull_occlusion) && begin_program(programs_.count_occlusion) && begin_program(programs_.cull_revealed);
}

void cluster_draw_writer::bind_cull(const cluster_draw_list& list, const cluster_draw_buffers& buffers, const cluster_store& store) const
{
    const cluster_view& seen = list.get_view();
    std::array<math::vec4, 8> uniform{};
    std::copy(seen.planes.begin(), seen.planes.end(), uniform.begin());
    uniform[6] = math::vec4(math::vec3(seen.viewpoint), seen.error_scale);
    uniform[7] = math::vec4(seen.near_distance, float(list.get_chunks().size()), float(buffers.drawn_capacity), list.get_most_coarsening());
    gfx::set_uniform(programs_.u_cluster_view, uniform.data(), uint16_t(uniform.size()));
    store.bind_clusters(cluster_cull_records_stage);
    instance_rows_.bind(cluster_cull_instances_stage);
    chunk_rows_.bind(cluster_cull_chunks_stage);
    bgfx::setBuffer(cluster_cull_counters_stage, buffers.counters, bgfx::Access::ReadWrite);
    // The counting variants leave this one alone, and the clusters put aside.
    bgfx::setBuffer(cluster_cull_drawn_stage, buffers.drawn, bgfx::Access::Write);
}

void cluster_draw_writer::bind_occlusion(const cluster_draw_list& list,
                                         const cluster_draw_buffers& buffers,
                                         const occlusion_pyramid* pyramid,
                                         bool is_revealed) const
{
    set_pass(buffers, is_revealed);
    bgfx::setBuffer(cluster_cull_hidden_stage, buffers.hidden, bgfx::Access::ReadWrite);
    programs_.occlusion.bind(pyramid, list.get_origin());
}

void cluster_draw_writer::set_pass(const cluster_draw_buffers& buffers, bool is_revealed) const
{
    const uint32_t first_draw = is_revealed ? buffers.draw_count : 0;
    gfx::set_uniform(programs_.u_cluster_pass, math::vec4(float(first_draw), float(buffers.get_aside_capacity()), 0.0f, 0.0f));
}

void cluster_draw_writer::dispatch_draws(bgfx::ViewId view, const cluster_draw_buffers& buffers, const cluster_store& store, bool is_revealed) const
{
    const math::vec4 args(float(buffers.draw_count), float(buffers.triangle_capacity), float(buffers.drawn_capacity), 0.0f);
    gfx::set_uniform(programs_.u_cluster_args, args);
    set_pass(buffers, is_revealed);
    instance_rows_.bind(cluster_args_instances_stage);
    bgfx::setBuffer(cluster_args_counters_stage, buffers.counters, bgfx::Access::ReadWrite);
    bgfx::setBuffer(cluster_args_draws_stage, buffers.args, bgfx::Access::Write);
    bgfx::setBuffer(cluster_args_dispatch_stage, buffers.dispatch_args, bgfx::Access::Write);
    gfx::dispatch(view, programs_.draw_args->native_handle(), compute_group_count(buffers.draw_count, cluster_args_group_size), 1, 1);

    const auto& indices = writes_triangles_ ? programs_.indices_triangles : programs_.indices;
    gfx::set_uniform(programs_.u_cluster_args, args);
    set_pass(buffers, is_revealed);
    store.bind_words(cluster_indices_words_stage);
    bgfx::setBuffer(cluster_indices_drawn_stage, buffers.drawn, bgfx::Access::Read);
    bgfx::setBuffer(cluster_indices_counters_stage, buffers.counters, bgfx::Access::Read);
    bgfx::setBuffer(cluster_indices_output_stage, buffers.indices, bgfx::Access::Write);
    if(writes_triangles_)
    {
        bgfx::setBuffer(cluster_indices_triangles_stage, buffers.triangles, bgfx::Access::Write);
    }
    gfx::dispatch_indirect(view,
                           indices->native_handle(),
                           buffers.dispatch_args,
                           is_revealed ? cluster_dispatch_revealed_indices : cluster_dispatch_indices);
}

auto cluster_draw_writer::dispatch(bgfx::ViewId view,
                                   const cluster_draw_list& list,
                                   cluster_store& store,
                                   size_t phase,
                                   const occlusion_input& occlusion) -> const cluster_draw_buffers&
{
    cluster_draw_buffers& buffers = store.get_draw_buffers(phase, writes_triangles_);
    const occlusion_input tested = can_test_occlusion() ? occlusion : occlusion_input{};
    const bool tests_occlusion = tested.pyramid != nullptr;
    buffers.reserve(list, tested, writes_triangles_);
    const auto chunk_count = uint32_t(list.get_chunks().size());
    instance_rows_.upload(list.get_draws().data(), buffers.draw_count * cluster_instance_rows);
    // A view that sees none of a draw's clusters still empties its indirect draw.
    const cluster_chunk_draw no_chunk;
    chunk_rows_.upload(chunk_count > 0 ? list.get_chunks().data() : &no_chunk, std::max(chunk_count, 1u));

    const auto dispatch_cull = [&](const gpu_program& program)
    {
        bind_cull(list, buffers, store);
        if(tests_occlusion)
        {
            bind_occlusion(list, buffers, tested.pyramid, false);
        }
        dispatch_folded_groups(view, program.native_handle(), chunk_count);
    };
    // The dispatches of a view run one after another.
    counter_clear_.dispatch(view, buffers.counters, 0, cluster_counter_draws + buffers.get_draw_count());
    if(buffers.may_coarsen)
    {
        dispatch_cull(tests_occlusion ? *programs_.count_occlusion : *programs_.count);
        const float share = buffers.has_second_pass ? cluster_first_pass_share : 1.0f;
        gfx::set_uniform(programs_.u_cluster_args,
                         math::vec4(float(buffers.draw_count),
                                    float(buffers.triangle_capacity) * share,
                                    float(buffers.drawn_capacity),
                                    list.get_most_coarsening()));
        bgfx::setBuffer(cluster_coarsen_counters_stage, buffers.counters, bgfx::Access::ReadWrite);
        gfx::dispatch(view, programs_.coarsen->native_handle(), 1, 1, 1);
    }
    dispatch_cull(tests_occlusion ? *programs_.cull_occlusion : *programs_.cull);
    dispatch_draws(view, buffers, store, false);
    return buffers;
}

void cluster_draw_writer::dispatch_revealed(bgfx::ViewId view,
                                            const cluster_draw_list& list,
                                            const cluster_store& store,
                                            const cluster_draw_buffers& buffers,
                                            const occlusion_pyramid* pyramid)
{
    bind_cull(list, buffers, store);
    bind_occlusion(list, buffers, pyramid, true);
    gfx::dispatch_indirect(view, programs_.cull_revealed->native_handle(), buffers.dispatch_args, cluster_dispatch_revealed);
    dispatch_draws(view, buffers, store, true);
}

void cluster_draw_writer::submit(bgfx::ViewId view,
                                 bgfx::ViewId revealed_view,
                                 bgfx::ProgramHandle program,
                                 const mesh& shape,
                                 const cluster_draw_buffers& buffers,
                                 uint32_t first_draw,
                                 uint32_t count)
{
    bgfx::setVertexBuffer(0, shape.get_hardware_vb()->native_handle());
    bgfx::setIndexBuffer(buffers.indices, 0, buffers.triangle_capacity * 3);
    if(revealed_view == UINT16_MAX || !buffers.has_second_pass)
    {
        gfx::submit_indirect(view, program, buffers.args, first_draw, count);
        return;
    }
    // The second pass's draws keep the bindings, the state and the uniforms of the first's, which are what costs to set up.
    gfx::submit_indirect(view, program, buffers.args, first_draw, count, 0, BGFX_DISCARD_NONE);
    gfx::submit_indirect(revealed_view, program, buffers.args, buffers.draw_count + first_draw, count);
}

} // namespace unravel
