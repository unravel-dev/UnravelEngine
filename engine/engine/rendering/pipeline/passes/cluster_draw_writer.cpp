#include "cluster_draw_writer.h"
#include "pass_helpers.h"

#include <engine/assets/asset_manager.h>
#include <engine/engine.h>
#include <engine/rendering/gpu_resource_utils.h>
#include <engine/rendering/material_graph/graph_material.h>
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

/// The share of its room that the first of two passes may take: what it hides wrongly needs room too.
constexpr float cluster_first_pass_share = 0.8f;

/// Of cluster_tests.sh.
constexpr uint8_t cluster_tests_instances_stage = 1;
constexpr uint8_t cluster_tests_counters_stage = 3;
constexpr uint8_t cluster_tests_hidden_stage = 6;
/// Of cluster_chunks.sh.
constexpr uint8_t cluster_chunks_chunks_stage = 0;
constexpr uint8_t cluster_chunks_ranges_stage = 2;
constexpr uint8_t cluster_chunks_listed_stage = 4;
/// Of cluster_cull.sh.
constexpr uint8_t cluster_cull_records_stage = 0;
constexpr uint8_t cluster_cull_listed_stage = 2;
constexpr uint8_t cluster_cull_drawn_stage = 4;
constexpr uint8_t cluster_cull_groups_stage = 5;
/// Of cs_cluster_dispatches.eshader and cs_cluster_coarsen.eshader.
constexpr uint8_t cluster_dispatches_counters_stage = 0;
constexpr uint8_t cluster_dispatches_args_stage = 1;
/// Of cs_cluster_triangles.eshader.
constexpr uint8_t cluster_triangles_words_stage = 0;
constexpr uint8_t cluster_triangles_records_stage = 1;
constexpr uint8_t cluster_triangles_drawn_stage = 2;
constexpr uint8_t cluster_triangles_counters_stage = 3;
constexpr uint8_t cluster_triangles_instances_stage = 4;
constexpr uint8_t cluster_triangles_filled_stage = 5;
/// Of fs_cluster_filled.eshader.
constexpr uint8_t cluster_filled_words_stage = 0;
/// Of cs_cluster_draw_args.eshader.
constexpr uint8_t cluster_args_instances_stage = 0;
constexpr uint8_t cluster_args_counters_stage = 1;
constexpr uint8_t cluster_args_draws_stage = 2;
/// Of cs_cluster_indices.eshader.
constexpr uint8_t cluster_indices_words_stage = 0;
constexpr uint8_t cluster_indices_records_stage = 1;
constexpr uint8_t cluster_indices_drawn_stage = 2;
constexpr uint8_t cluster_indices_counters_stage = 3;
constexpr uint8_t cluster_indices_output_stage = 4;
constexpr uint8_t cluster_indices_triangles_stage = 5;
/// Of cluster_vertex.sh. The textures of a material lie below the first of them.
constexpr uint8_t cluster_vertex_counters_stage = 11;
constexpr uint8_t cluster_vertex_shown_stage = 12;
constexpr uint8_t cluster_vertex_records_stage = 13;
constexpr uint8_t cluster_vertex_words_stage = 14;
constexpr uint8_t cluster_vertex_vertices_stage = 15;

} // namespace

auto get_cluster_shader(const char* name) -> asset_handle<gfx::shader>
{
    return engine::context().get_cached<asset_manager>().get_asset<gfx::shader>(std::string("engine:/data/shaders/clusters/") + name + ".eshader");
}

auto can_read_cluster_data(const mesh& shape, const material* mat) -> bool
{
    // A mesh with bones has longer vertices, those of its rigid submeshes too.
    if(shape.get_vertex_format().getStride() != gfx::mesh_vertex::get_layout().getStride())
    {
        return false;
    }
    const auto* graph = mat != nullptr ? mat->safe_cast<graph_material>() : nullptr;
    if(graph == nullptr)
    {
        return true;
    }
    const auto& textures = graph->get_textures();
    return !graph->has_vertex_stage() && !graph->uses_terrain_blend() &&
           std::all_of(textures.begin(),
                       textures.end(),
                       [](const material_graph_texture& texture)
                       {
                           return texture.stage < cluster_vertex_counters_stage;
                       });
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
                .drawn_otherwise = cluster_counter_filled,
                .tested = list.get_cluster_count()});
}

void cluster_draw_writer::cluster_programs::cache_uniforms()
{
    cache_uniform(cull.get(), u_cluster_view, "u_cluster_view", bgfx::UniformType::Vec4, 8);
    cache_uniform(draw_args.get(), u_cluster_pass, "u_cluster_pass", bgfx::UniformType::Vec4, 2);
    cache_uniform(triangles.get(), u_cluster_raster, "u_cluster_raster", bgfx::UniformType::Vec4);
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

void cluster_draw_writer::init(rtti::context& ctx, bool may_fill)
{
    // Uniforms before programs: the OpenGL renderer wires a program's uniforms at link time.
    programs_.cache_uniforms();
    programs_.chunks = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_chunks"));
    programs_.listed = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_dispatches"), "listed");
    programs_.cull = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_cull"));
    programs_.count = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_cull"), "count");
    programs_.picked = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_dispatches"));
    programs_.triangles = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_triangles"));
    programs_.room = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_dispatches"), "room");
    programs_.coarsen = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_coarsen"));
    programs_.draw_args = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_draw_args"));
    programs_.indices = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_indices"));
    constexpr bool is_built_by_draw = false;
    programs_.draw_args_data = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_draw_args"), "data", is_built_by_draw);
    programs_.indices_data = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_indices"), "data", is_built_by_draw);
    if(get_render_feature_support().is_available(render_feature::cluster_occlusion))
    {
        programs_.chunks_occlusion = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_occlusion"), "chunks");
        programs_.cull_occlusion = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_occlusion"));
        programs_.count_occlusion = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_occlusion"), "count");
        programs_.cull_revealed = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_occlusion"), "revealed");
    }
    if(may_fill)
    {
        const auto quad = ctx.get_cached<asset_manager>().get_asset<gfx::shader>("engine:/data/shaders/vs_clip_quad.eshader");
        programs_.triangles_fill = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_triangles"), "fill");
        programs_.filled = std::make_unique<gpu_program>(quad, get_cluster_shader("fs_cluster_filled"));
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

auto cluster_draw_writer::can_read_data() const -> bool
{
    programs_.draw_args_data->set_wanted(true);
    programs_.indices_data->set_wanted(true);
    return begin_program(programs_.draw_args_data) && begin_program(programs_.indices_data);
}

auto cluster_draw_writer::can_fill() const -> bool
{
    return begin_program(programs_.triangles_fill) && begin_program(programs_.filled);
}

auto cluster_draw_writer::begin() const -> bool
{
    return counter_clear_.begin() && begin_program(programs_.chunks) && begin_program(programs_.listed) &&
           begin_program(programs_.cull) && begin_program(programs_.count) &&
           begin_program(programs_.picked) && begin_program(programs_.triangles) &&
           begin_program(programs_.room) && begin_program(programs_.coarsen) && begin_program(programs_.draw_args) &&
           begin_program(writes_triangles_ ? programs_.indices_triangles : programs_.indices);
}

auto cluster_draw_writer::can_test_occlusion() const -> bool
{
    return begin_program(programs_.chunks_occlusion) && begin_program(programs_.cull_occlusion) &&
           begin_program(programs_.count_occlusion) && begin_program(programs_.cull_revealed);
}

void cluster_draw_writer::set_pass(const pass_context& pass) const
{
    const cluster_draw_buffers& buffers = pass.buffers;
    const float share = buffers.has_second_pass ? cluster_first_pass_share : 1.0f;
    const std::array<math::vec4, 2> uniform{math::vec4(pass.is_revealed ? float(buffers.draw_count) : 0.0f,
                                                       buffers.has_second_pass ? 1.0f : 0.0f,
                                                       float(buffers.draw_count),
                                                       float(pass.list.get_ranges().size())),
                                            math::vec4(float(buffers.triangle_capacity),
                                                       float(buffers.drawn_capacity),
                                                       share,
                                                       pass.list.get_most_coarsening())};
    gfx::set_uniform(programs_.u_cluster_pass, uniform.data(), uint16_t(uniform.size()));
}

void cluster_draw_writer::bind_tests(const pass_context& pass) const
{
    const cluster_view& seen = pass.list.get_view();
    std::array<math::vec4, 8> uniform{};
    std::copy(seen.planes.begin(), seen.planes.end(), uniform.begin());
    uniform[6] = math::vec4(math::vec3(seen.viewpoint), seen.error_scale);
    uniform[7] = math::vec4(seen.near_distance, 0.0f, 0.0f, 0.0f);
    gfx::set_uniform(programs_.u_cluster_view, uniform.data(), uint16_t(uniform.size()));
    set_pass(pass);
    instance_rows_.bind(cluster_tests_instances_stage);
    bgfx::setBuffer(cluster_tests_counters_stage, pass.buffers.counters, bgfx::Access::ReadWrite);
    if(pass.tests_occlusion())
    {
        // The counting variants leave it alone.
        bgfx::setBuffer(cluster_tests_hidden_stage, pass.buffers.hidden, bgfx::Access::ReadWrite);
        programs_.occlusion.bind(pass.pyramid, seen.origin);
    }
}

void cluster_draw_writer::dispatch_chunks(const pass_context& pass, bool lists_again) const
{
    bind_tests(pass);
    pass.store.bind(cluster_array::chunks, cluster_chunks_chunks_stage);
    range_rows_.bind(cluster_chunks_ranges_stage);
    bgfx::setBuffer(cluster_chunks_listed_stage, pass.buffers.listed, bgfx::Access::Write);
    const bgfx::ProgramHandle program = (pass.tests_occlusion() ? programs_.chunks_occlusion : programs_.chunks)->native_handle();
    if(lists_again)
    {
        gfx::dispatch_indirect(pass.view, program, pass.buffers.dispatch_args, cluster_dispatch_ranges_again);
    }
    else
    {
        dispatch_folded_groups(pass.view, program, pass.list.get_view_range_count());
    }
    dispatch_args(pass, *programs_.listed);
}

void cluster_draw_writer::dispatch_cull(const pass_context& pass, const gpu_program& program, uint32_t listed) const
{
    bind_tests(pass);
    pass.store.bind(cluster_array::clusters, cluster_cull_records_stage);
    pass.store.bind(cluster_array::groups, cluster_cull_groups_stage);
    bgfx::setBuffer(cluster_cull_listed_stage, pass.buffers.listed, bgfx::Access::Read);
    // The counting variants leave it alone.
    bgfx::setBuffer(cluster_cull_drawn_stage, pass.buffers.drawn, bgfx::Access::Write);
    gfx::dispatch_indirect(pass.view, program.native_handle(), pass.buffers.dispatch_args, listed);
}

void cluster_draw_writer::dispatch_pick(const pass_context& pass, uint32_t listed, uint32_t picked) const
{
    dispatch_cull(pass, get_cull(pass), listed);
    dispatch_args(pass, *programs_.picked);
    dispatch_triangles(pass, picked);
}

auto cluster_draw_writer::get_cull(const pass_context& pass) const -> const gpu_program&
{
    if(pass.is_revealed)
    {
        return *programs_.cull_revealed;
    }
    return pass.tests_occlusion() ? *programs_.cull_occlusion : *programs_.cull;
}

auto cluster_draw_writer::get_picked_dispatch(const pass_context& pass) -> uint32_t
{
    return pass.is_revealed ? cluster_dispatch_revealed_picked : cluster_dispatch_picked;
}

void cluster_draw_writer::dispatch_args(const pass_context& pass, const gpu_program& program) const
{
    set_pass(pass);
    bgfx::setBuffer(cluster_dispatches_counters_stage, pass.buffers.counters, bgfx::Access::ReadWrite);
    bgfx::setBuffer(cluster_dispatches_args_stage, pass.buffers.dispatch_args, bgfx::Access::Write);
    gfx::dispatch(pass.view, program.native_handle(), 1, 1, 1);
}

void cluster_draw_writer::dispatch_triangles(const pass_context& pass, uint32_t picked_dispatch) const
{
    const cluster_draw_buffers& buffers = pass.buffers;
    const cluster_raster& raster = pass.list.get_view().raster;
    gfx::set_uniform(programs_.u_cluster_raster, math::vec4(raster.size, raster.slack, 0.0f));
    set_pass(pass);
    pass.store.bind(cluster_array::words, cluster_triangles_words_stage);
    pass.store.bind(cluster_array::clusters, cluster_triangles_records_stage);
    bgfx::setBuffer(cluster_triangles_drawn_stage, buffers.drawn, bgfx::Access::ReadWrite);
    bgfx::setBuffer(cluster_triangles_counters_stage, buffers.counters, bgfx::Access::ReadWrite);
    instance_rows_.bind(cluster_triangles_instances_stage);
    if(buffers.is_filled)
    {
        bgfx::setBuffer(cluster_triangles_filled_stage, buffers.filled.handle, bgfx::Access::ReadWrite);
    }
    const auto& triangles = buffers.is_filled ? programs_.triangles_fill : programs_.triangles;
    gfx::dispatch_indirect(pass.view, triangles->native_handle(), buffers.dispatch_args, picked_dispatch);
}

void cluster_draw_writer::dispatch_again(const pass_context& pass) const
{
    const cluster_draw_buffers& buffers = pass.buffers;
    dispatch_args(pass, *programs_.room);
    dispatch_chunks(pass, true);

    dispatch_cull(pass, pass.tests_occlusion() ? *programs_.count_occlusion : *programs_.count, cluster_dispatch_listed);
    set_pass(pass);
    bgfx::setBuffer(cluster_dispatches_counters_stage, buffers.counters, bgfx::Access::ReadWrite);
    gfx::dispatch_indirect(pass.view, programs_.coarsen->native_handle(), buffers.dispatch_args, cluster_dispatch_coarsen);
    dispatch_pick(pass, cluster_dispatch_listed, cluster_dispatch_picked_again);
}

void cluster_draw_writer::dispatch_draws(const pass_context& pass) const
{
    const cluster_draw_buffers& buffers = pass.buffers;
    set_pass(pass);
    instance_rows_.bind(cluster_args_instances_stage);
    bgfx::setBuffer(cluster_args_counters_stage, buffers.counters, bgfx::Access::ReadWrite);
    bgfx::setBuffer(cluster_args_draws_stage, buffers.args, bgfx::Access::Write);
    const auto& draw_args = buffers.draws_from_data ? programs_.draw_args_data : programs_.draw_args;
    gfx::dispatch(pass.view, draw_args->native_handle(), compute_group_count(buffers.draw_count, cluster_args_group_size), 1, 1);

    const auto& indices = buffers.draws_from_data ? programs_.indices_data : writes_triangles_ ? programs_.indices_triangles : programs_.indices;
    set_pass(pass);
    pass.store.bind(cluster_array::words, cluster_indices_words_stage);
    pass.store.bind(cluster_array::clusters, cluster_indices_records_stage);
    bgfx::setBuffer(cluster_indices_drawn_stage, buffers.drawn, bgfx::Access::Read);
    bgfx::setBuffer(cluster_indices_counters_stage, buffers.counters, bgfx::Access::Read);
    bgfx::setBuffer(cluster_indices_output_stage, buffers.indices, bgfx::Access::Write);
    if(writes_triangles_)
    {
        bgfx::setBuffer(cluster_indices_triangles_stage, buffers.triangles.handle, bgfx::Access::Write);
    }
    gfx::dispatch_indirect(pass.view, indices->native_handle(), buffers.dispatch_args, get_picked_dispatch(pass));
}

auto cluster_draw_writer::dispatch(bgfx::ViewId view,
                                   const cluster_draw_list& list,
                                   cluster_store& store,
                                   size_t phase,
                                   const occlusion_input& occlusion,
                                   bool fills,
                                   bool reads_data) -> const cluster_draw_buffers&
{
    cluster_draw_buffers& buffers = store.get_draw_buffers(phase);
    const occlusion_input tested = can_test_occlusion() ? occlusion : occlusion_input{};
    buffers.reserve(list, tested);
    buffers.draws_from_data = reads_data && !writes_triangles_ && can_read_data();
    if(writes_triangles_)
    {
        buffers.reserve_triangles();
    }
    instance_rows_.upload(list.get_draws().data(), buffers.draw_count * cluster_instance_rows);
    // A view that sees none of a draw's clusters still empties its indirect draw.
    const cluster_range_draw no_range;
    const auto range_count = uint32_t(list.get_ranges().size());
    range_rows_.upload(range_count > 0 ? list.get_ranges().data() : &no_range, std::max(range_count, 1u));

    // The dispatches of a view run one after another.
    const pass_context pass{.view = view,
                            .list = list,
                            .store = store,
                            .buffers = buffers,
                            .pyramid = tested.pyramid};
    counter_clear_.dispatch(view, buffers.counters, 0, buffers.get_counter_count());
    if(fills && can_fill())
    {
        const uint32_t pixels = buffers.reserve_filled(list.get_view().raster);
        counter_clear_.dispatch(view, buffers.filled.handle, 0, pixels);
    }
    dispatch_chunks(pass, false);
    dispatch_pick(pass, cluster_dispatch_listed, get_picked_dispatch(pass));
    if(list.get_most_coarsening() > 1.0f)
    {
        dispatch_again(pass);
    }
    dispatch_draws(pass);
    return buffers;
}

void cluster_draw_writer::dispatch_revealed(bgfx::ViewId view,
                                            const cluster_draw_list& list,
                                            const cluster_store& store,
                                            const cluster_draw_buffers& buffers,
                                            const occlusion_pyramid* pyramid)
{
    const pass_context pass{.view = view,
                            .list = list,
                            .store = store,
                            .buffers = buffers,
                            .pyramid = pyramid,
                            .is_revealed = true};
    dispatch_pick(pass, cluster_dispatch_revealed, get_picked_dispatch(pass));
    dispatch_draws(pass);
}

void cluster_draw_writer::submit(bgfx::ViewId view,
                                 bgfx::ViewId revealed_view,
                                 bgfx::ProgramHandle program,
                                 const mesh& shape,
                                 const cluster_store& store,
                                 const cluster_draw_buffers& buffers,
                                 uint32_t first_draw,
                                 uint32_t count) const
{
    const auto vertices = shape.get_hardware_vb()->native_handle();
    bgfx::setVertexBuffer(0, vertices);
    if(buffers.draws_from_data)
    {
        bgfx::setBuffer(cluster_vertex_counters_stage, buffers.counters, bgfx::Access::Read);
        bgfx::setBuffer(cluster_vertex_shown_stage, buffers.indices, bgfx::Access::Read);
        store.bind(cluster_array::clusters, cluster_vertex_records_stage);
        store.bind(cluster_array::words, cluster_vertex_words_stage);
        bgfx::setBuffer(cluster_vertex_vertices_stage, vertices, bgfx::Access::Read);
        gfx::set_uniform(programs_.u_cluster_pass, math::vec4(0.0f));
    }
    else
    {
        bgfx::setIndexBuffer(buffers.indices, 0, buffers.triangle_capacity * 3);
    }
    if(revealed_view == UINT16_MAX || !buffers.has_second_pass)
    {
        gfx::submit_indirect(view, program, buffers.args, first_draw, count);
        return;
    }
    // The second pass's draws keep the bindings, the state and the uniforms of the first's, which are what costs to set up.
    gfx::submit_indirect(view, program, buffers.args, first_draw, count, 0, BGFX_DISCARD_NONE);
    if(buffers.draws_from_data)
    {
        gfx::set_uniform(programs_.u_cluster_pass, math::vec4(float(buffers.draw_count), 0.0f, 0.0f, 0.0f));
    }
    gfx::submit_indirect(revealed_view, program, buffers.args, buffers.draw_count + first_draw, count);
}

void cluster_draw_writer::submit_filled(bgfx::ViewId view,
                                        bgfx::ViewId revealed_view,
                                        uint64_t state,
                                        uint32_t stencil,
                                        const cluster_draw_buffers& buffers) const
{
    if(!buffers.is_filled)
    {
        return;
    }
    bgfx::setBuffer(cluster_filled_words_stage, buffers.filled.handle, bgfx::Access::Read);
    bgfx::setStencil(stencil);
    bgfx::setState(gfx::clip_quad(1.0f) | state);
    const bgfx::ProgramHandle program = programs_.filled->native_handle();
    if(revealed_view != UINT16_MAX && buffers.has_second_pass)
    {
        bgfx::submit(view, program, 0, BGFX_DISCARD_NONE);
        bgfx::submit(revealed_view, program);
        return;
    }
    bgfx::submit(view, program);
}

} // namespace unravel
