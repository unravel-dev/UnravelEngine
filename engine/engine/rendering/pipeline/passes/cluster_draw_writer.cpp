#include "cluster_draw_writer.h"
#include "pass_helpers.h"

#include <engine/assets/asset_manager.h>
#include <engine/engine.h>
#include <engine/rendering/gpu_resource_utils.h>
#include <engine/rendering/material_graph/material_graph_compiler.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/render_feature_support.h>

#include <graphics/vertex_buffer.h>

#include <algorithm>
#include <array>
#include <cstring>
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

/// The thread groups that test the lone ranges of @p list and @p range_count others.
auto get_range_groups(const cluster_draw_list& list, uint32_t range_count) -> uint32_t
{
    return compute_group_count(uint32_t(list.get_lone_ranges().size()), cluster_range_size) + range_count;
}

/// Writes @p rows to @p to and returns where they end.
template<typename Row>
auto copy_rows(hpp::span<const Row> rows, uint8_t* to) -> uint8_t*
{
    if(!rows.empty())
    {
        std::memcpy(to, rows.data(), rows.size_bytes());
    }
    return to + rows.size_bytes();
}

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
constexpr uint8_t cluster_filled_drawn_stage = 1;
constexpr uint8_t cluster_filled_instances_stage = 2;
constexpr uint8_t cluster_filled_depth_stage = 3;
/// Of cs_cluster_tiles.eshader.
constexpr uint8_t cluster_tiles_filled_stage = 0;
constexpr uint8_t cluster_tiles_counters_stage = 1;
constexpr uint8_t cluster_tiles_tiles_stage = 2;
constexpr uint8_t cluster_tiles_drawn_stage = 3;
constexpr uint8_t cluster_tiles_instances_stage = 4;
constexpr uint8_t cluster_tiles_draws_stage = 3;
constexpr uint8_t cluster_tiles_dispatches_stage = 4;
/// Of cs_cluster_showing.eshader.
constexpr uint8_t cluster_showing_drawn_stage = 0;
constexpr uint8_t cluster_showing_counters_stage = 1;
/// Of cs_cluster_draw_args.eshader.
constexpr uint8_t cluster_args_counters_stage = 0;
constexpr uint8_t cluster_args_draws_stage = 1;
constexpr uint8_t cluster_args_dispatches_stage = 2;
/// Of cs_cluster_indices.eshader.
constexpr uint8_t cluster_indices_words_stage = 0;
constexpr uint8_t cluster_indices_records_stage = 1;
constexpr uint8_t cluster_indices_drawn_stage = 2;
constexpr uint8_t cluster_indices_counters_stage = 3;
constexpr uint8_t cluster_indices_output_stage = 4;
constexpr uint8_t cluster_indices_instances_stage = 5;
/// Of cluster_vertex.sh.
constexpr uint8_t cluster_vertex_drawn_stage = cluster_vertex_first_stage;
constexpr uint8_t cluster_vertex_instances_stage = 13;
constexpr uint8_t cluster_vertex_words_stage = 14;
constexpr uint8_t cluster_vertex_vertices_stage = 15;
/// Of cluster_surface.sh, which reads those too.
constexpr uint8_t cluster_surface_filled_stage = MATERIAL_CLUSTER_SURFACE_FIRST_STAGE;
constexpr uint8_t cluster_surface_records_stage = MATERIAL_CLUSTER_SURFACE_FIRST_STAGE + 1;
static_assert(cluster_surface_records_stage < cluster_vertex_first_stage, "Each has a stage of its own.");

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
                .drawn_otherwise = cluster_counter_filled,
                .tested = list.get_cluster_count()});
}

void cluster_draw_writer::cluster_programs::cache_uniforms()
{
    cache_uniform(cull.get(), u_cluster_view, "u_cluster_view", bgfx::UniformType::Vec4, 8);
    cache_uniform(cull.get(), u_cluster_part, "u_cluster_part", bgfx::UniformType::Vec4, uint16_t(2 + raster_tiles::side / 4));
    cache_uniform(draw_args.get(), u_cluster_pass, "u_cluster_pass", bgfx::UniformType::Vec4, 3);
    cache_uniform(triangles.get(), u_cluster_raster, "u_cluster_raster", bgfx::UniformType::Vec4, 5);
    cache_uniform(nullptr, u_cluster_surface, "u_cluster_surface", bgfx::UniformType::Vec4);
    cache_uniform(nullptr, s_cluster_target_depth, "s_cluster_target_depth", bgfx::UniformType::Sampler);
    occlusion.cache_uniforms();
}

template<typename Write>
auto cluster_draw_writer::cpu_rows::upload(uint32_t row_count, Write&& write) -> bgfx::DynamicVertexBufferHandle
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
    const bgfx::Memory* rows = bgfx::alloc(row_count * uint32_t(sizeof(cluster_row)));
    write(rows->data);
    bgfx::update(next.handle, 0, rows);
    return next.handle;
}

cluster_draw_writer::cpu_rows::~cpu_rows()
{
    for(auto& held : buffers)
    {
        gpu_resource::destroy_handle(held.handle);
    }
}

void cluster_draw_writer::init(rtti::context& ctx, cluster_fill fill)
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
    programs_.showing = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_showing"));
    programs_.draw_args = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_draw_args"));
    programs_.indices = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_indices"));
    if(get_render_feature_support().is_available(render_feature::cluster_occlusion))
    {
        programs_.chunks_occlusion = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_occlusion"), "chunks");
        programs_.cull_occlusion = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_occlusion"));
        programs_.count_occlusion = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_occlusion"), "count");
        programs_.cull_revealed = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_occlusion"), "revealed");
    }
    clear_.init(ctx);
    set_fill(fill);
}

void cluster_draw_writer::set_fill(cluster_fill fill)
{
    if(fill == fill_)
    {
        return;
    }
    fill_ = fill;
    fill_programs_ = {};
    if(fill == cluster_fill::nothing)
    {
        return;
    }
    const bool has_surfaces = fill == cluster_fill::surfaces;
    const auto quad = engine::context().get_cached<asset_manager>().get_asset<gfx::shader>("engine:/data/shaders/vs_clip_quad.eshader");
    fill_programs_.triangles = std::make_unique<gpu_program>(get_cluster_shader("cs_cluster_triangles"), has_surfaces ? "fill_surfaces" : "fill");
    fill_programs_.filled = std::make_unique<gpu_program>(quad,
                                                          gfx::shader::DEFAULT_VARIANT,
                                                          get_cluster_shader("fs_cluster_filled"),
                                                          has_surfaces ? "camera" : gfx::shader::DEFAULT_VARIANT);
    if(has_surfaces)
    {
        fill_programs_.surface_owners =
            std::make_unique<gpu_program>(quad, gfx::shader::DEFAULT_VARIANT, get_cluster_shader("fs_cluster_filled"), "owners");
        const auto tiles = get_cluster_shader("cs_cluster_tiles");
        fill_programs_.tiles = std::make_unique<gpu_program>(tiles);
        fill_programs_.tile_draws = std::make_unique<gpu_program>(tiles, "draws");
        fill_programs_.tile_quads = std::make_unique<gpu_program>(tiles, "quads");
    }
}

auto cluster_draw_writer::fill_programs::begin(cluster_fill fill) const -> bool
{
    if(!begin_program(triangles) || !begin_program(filled))
    {
        return false;
    }
    return fill != cluster_fill::surfaces ||
           (begin_program(surface_owners) && begin_program(tiles) && begin_program(tile_draws) && begin_program(tile_quads));
}

auto cluster_draw_writer::begin() const -> bool
{
    return clear_.begin() && begin_program(programs_.chunks) && begin_program(programs_.listed) &&
           begin_program(programs_.cull) && begin_program(programs_.count) &&
           begin_program(programs_.picked) && begin_program(programs_.triangles) &&
           begin_program(programs_.room) && begin_program(programs_.coarsen) &&
           begin_program(programs_.showing) && begin_program(programs_.draw_args) &&
           begin_program(programs_.indices);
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
    const std::array<math::vec4, 3> uniform{math::vec4(pass.is_revealed ? float(buffers.draw_count) : 0.0f,
                                                       buffers.has_second_pass ? 1.0f : 0.0f,
                                                       float(buffers.draw_count),
                                                       float(get_range_groups(pass.list, uint32_t(pass.list.get_ranges().size())))),
                                            math::vec4(float(buffers.triangle_capacity),
                                                       float(buffers.drawn_capacity),
                                                       share,
                                                       pass.list.get_most_coarsening()),
                                            math::vec4(float(pass.list.get_lone_ranges().size()),
                                                       float(buffers.get_first_tile_counter()),
                                                       float(buffers.tile_capacity),
                                                       float(buffer_clear::get_group_count(buffers.filled_pixels)))};
    gfx::set_uniform(programs_.u_cluster_pass, uniform.data(), uint16_t(uniform.size()));
}

void cluster_draw_writer::set_part(const raster_part& part) const
{
    constexpr uint32_t side = raster_tiles::side;
    std::array<math::vec4, 2 + side / 4> uniform{part.placement.uv_rows[0] * float(side), part.placement.uv_rows[1] * float(side)};
    const auto& rows = part.tiles.get_rows();
    for(uint32_t row = 0; row < side; ++row)
    {
        uniform[2 + row / 4][int(row % 4)] = float(rows[row]);
    }
    gfx::set_uniform(programs_.u_cluster_part, uniform.data(), uint16_t(uniform.size()));
}

void cluster_draw_writer::bind_tests(const pass_context& pass) const
{
    const cluster_view& seen = pass.list.get_view();
    std::array<math::vec4, 8> uniform{};
    std::copy(seen.planes.begin(), seen.planes.end(), uniform.begin());
    uniform[6] = seen.viewpoint;
    const float margin_in_tiles = seen.raster.part ? seen.raster.part->placement.margin * float(raster_tiles::side) : 0.0f;
    uniform[7] = math::vec4(seen.error_scale, seen.near_distance, seen.raster.part ? 1.0f : 0.0f, margin_in_tiles);
    gfx::set_uniform(programs_.u_cluster_view, uniform.data(), uint16_t(uniform.size()));
    if(seen.raster.part)
    {
        set_part(*seen.raster.part);
    }
    set_pass(pass);
    bgfx::setBuffer(cluster_tests_instances_stage, pass.buffers.instances, bgfx::Access::Read);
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
    bgfx::setBuffer(cluster_chunks_ranges_stage, pass.ranges, bgfx::Access::Read);
    bgfx::setBuffer(cluster_chunks_listed_stage, pass.buffers.listed, bgfx::Access::Write);
    const bgfx::ProgramHandle program = (pass.tests_occlusion() ? programs_.chunks_occlusion : programs_.chunks)->native_handle();
    if(lists_again)
    {
        gfx::dispatch_indirect(pass.view, program, pass.buffers.dispatch_args, cluster_dispatch_ranges_again);
    }
    else
    {
        dispatch_folded_groups(pass.view, program, get_range_groups(pass.list, pass.list.get_view_range_count()));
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

void cluster_draw_writer::set_raster(const pass_context& pass) const
{
    const cluster_raster& raster = pass.list.get_view().raster;
    const math::mat4 rows = math::transpose(raster.view_proj);
    const std::array<math::vec4, 5> uniform{math::vec4(raster.size, raster.slack, 0.0f), rows[0], rows[1], rows[2], rows[3]};
    gfx::set_uniform(programs_.u_cluster_raster, uniform.data(), uint16_t(uniform.size()));
}

void cluster_draw_writer::dispatch_triangles(const pass_context& pass, uint32_t picked_dispatch) const
{
    const cluster_draw_buffers& buffers = pass.buffers;
    set_raster(pass);
    set_pass(pass);
    pass.store.bind(cluster_array::words, cluster_triangles_words_stage);
    pass.store.bind(cluster_array::clusters, cluster_triangles_records_stage);
    bgfx::setBuffer(cluster_triangles_drawn_stage, buffers.drawn, bgfx::Access::ReadWrite);
    bgfx::setBuffer(cluster_triangles_counters_stage, buffers.counters, bgfx::Access::ReadWrite);
    bgfx::setBuffer(cluster_triangles_instances_stage, buffers.instances, bgfx::Access::Read);
    const bool fills = pass.fills();
    if(fills)
    {
        bgfx::setBuffer(cluster_triangles_filled_stage, buffers.filled.handle, bgfx::Access::ReadWrite);
    }
    const auto& triangles = fills ? fill_programs_.triangles : programs_.triangles;
    gfx::dispatch_indirect(pass.view, triangles->native_handle(), buffers.dispatch_args, picked_dispatch);
}

void cluster_draw_writer::dispatch_again(const pass_context& pass) const
{
    const cluster_draw_buffers& buffers = pass.buffers;
    dispatch_args(pass, *programs_.room);
    dispatch_chunks(pass, true);
    if(buffers.fill == cluster_fill::surfaces)
    {
        // Its pixels name clusters by places that others take now.
        clear_.dispatch_indirect(pass.view, buffers.filled.handle, buffers.filled_pixels, buffers.dispatch_args, cluster_dispatch_clear_filled);
    }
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
    bgfx::setBuffer(cluster_showing_drawn_stage, buffers.drawn, bgfx::Access::ReadWrite);
    bgfx::setBuffer(cluster_showing_counters_stage, buffers.counters, bgfx::Access::ReadWrite);
    gfx::dispatch_indirect(pass.view, programs_.showing->native_handle(), buffers.dispatch_args, cluster_dispatch_list_showing);

    set_pass(pass);
    bgfx::setBuffer(cluster_args_counters_stage, buffers.counters, bgfx::Access::ReadWrite);
    bgfx::setBuffer(cluster_args_draws_stage, buffers.args, bgfx::Access::Write);
    bgfx::setBuffer(cluster_args_dispatches_stage, buffers.dispatch_args, bgfx::Access::Write);
    gfx::dispatch(pass.view, programs_.draw_args->native_handle(), compute_group_count(buffers.draw_count, cluster_args_group_size), 1, 1);

    set_pass(pass);
    pass.store.bind(cluster_array::words, cluster_indices_words_stage);
    pass.store.bind(cluster_array::clusters, cluster_indices_records_stage);
    bgfx::setBuffer(cluster_indices_drawn_stage, buffers.drawn, bgfx::Access::Read);
    bgfx::setBuffer(cluster_indices_counters_stage, buffers.counters, bgfx::Access::Read);
    bgfx::setBuffer(cluster_indices_output_stage, buffers.indices, bgfx::Access::Write);
    bgfx::setBuffer(cluster_indices_instances_stage, buffers.instances, bgfx::Access::Read);
    gfx::dispatch_indirect(pass.view, programs_.indices->native_handle(), buffers.dispatch_args, cluster_dispatch_showing);
    if(buffers.fill == cluster_fill::surfaces && pass.fills())
    {
        dispatch_tiles(pass);
    }
}

void cluster_draw_writer::dispatch_tiles(const pass_context& pass) const
{
    const cluster_draw_buffers& buffers = pass.buffers;
    const math::vec2& size = pass.list.get_view().raster.size;
    set_raster(pass);
    set_pass(pass);
    bgfx::setBuffer(cluster_tiles_filled_stage, buffers.filled.handle, bgfx::Access::Read);
    bgfx::setBuffer(cluster_tiles_counters_stage, buffers.counters, bgfx::Access::ReadWrite);
    bgfx::setBuffer(cluster_tiles_tiles_stage, buffers.tiles.handle, bgfx::Access::ReadWrite);
    bgfx::setBuffer(cluster_tiles_drawn_stage, buffers.drawn, bgfx::Access::Read);
    bgfx::setBuffer(cluster_tiles_instances_stage, buffers.instances, bgfx::Access::Read);
    gfx::dispatch(pass.view,
                  fill_programs_.tiles->native_handle(),
                  compute_group_count(uint32_t(size.x), cluster_tile_side),
                  compute_group_count(uint32_t(size.y), cluster_tile_side),
                  1);

    set_pass(pass);
    bgfx::setBuffer(cluster_tiles_counters_stage, buffers.counters, bgfx::Access::ReadWrite);
    bgfx::setBuffer(cluster_tiles_tiles_stage, buffers.tiles.handle, bgfx::Access::ReadWrite);
    bgfx::setBuffer(cluster_tiles_draws_stage, buffers.args, bgfx::Access::Write);
    bgfx::setBuffer(cluster_tiles_dispatches_stage, buffers.dispatch_args, bgfx::Access::Write);
    gfx::dispatch(pass.view,
                  fill_programs_.tile_draws->native_handle(),
                  compute_group_count(buffers.get_surface_draw_count(), cluster_tile_threads),
                  1,
                  1);

    set_pass(pass);
    bgfx::setBuffer(cluster_tiles_counters_stage, buffers.counters, bgfx::Access::ReadWrite);
    bgfx::setBuffer(cluster_tiles_tiles_stage, buffers.tiles.handle, bgfx::Access::ReadWrite);
    gfx::dispatch_indirect(pass.view, fill_programs_.tile_quads->native_handle(), buffers.dispatch_args, cluster_dispatch_tiles);
}

auto pays_to_fill(const cluster_draw_list& list) -> bool
{
    constexpr float LEAST_LISTED_TRIANGLES_PER_PIXEL = 2.0f;
    const math::vec2& size = list.get_view().raster.size;
    return float(list.get_fillable_triangle_count()) >= LEAST_LISTED_TRIANGLES_PER_PIXEL * size.x * size.y;
}

auto cluster_draw_writer::dispatch(bgfx::ViewId view,
                                   const cluster_draw_list& list,
                                   cluster_store& store,
                                   size_t phase,
                                   const occlusion_input& occlusion,
                                   bool fills) -> const cluster_draw_buffers&
{
    cluster_draw_buffers& buffers = store.get_draw_buffers(phase);
    const occlusion_input tested = can_test_occlusion() ? occlusion : occlusion_input{};
    buffers.reserve(list, tested, fills && fill_programs_.begin(fill_) ? fill_ : cluster_fill::nothing);
    const auto instances = list.get_instances();
    const auto extra_rows = list.get_extra_rows();
    buffers.instances = instance_rows_.upload(uint32_t(instances.size()) * cluster_instance_rows + uint32_t(extra_rows.size()),
                                              [&](uint8_t* rows)
                                              {
                                                  copy_rows(extra_rows, copy_rows(instances, rows));
                                              });
    // A view that sees none of the clusters still empties its indirect draws.
    const auto lone_ranges = list.get_lone_ranges();
    const auto ranges = list.get_ranges();
    const auto range_rows = range_rows_.upload(std::max(uint32_t(lone_ranges.size() + ranges.size()), 1u),
                                               [&](uint8_t* rows)
                                               {
                                                   copy_rows(ranges, copy_rows(lone_ranges, rows));
                                               });

    // The dispatches of a view run one after another.
    const pass_context pass{.view = view,
                            .list = list,
                            .store = store,
                            .buffers = buffers,
                            .ranges = range_rows,
                            .pyramid = tested.pyramid};
    clear_.dispatch(view, buffers.counters, 0, buffers.get_counter_count());
    if(buffers.fill != cluster_fill::nothing)
    {
        // The triangle of a pixel without a depth counts for nothing.
        list.get_view().raster.for_each_drawn_range(
            [&](uint32_t first, uint32_t count)
            {
                clear_.dispatch(view, buffers.filled.handle, first, count);
            });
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
                                 uint32_t draw) const
{
    // No vertex comes from a stream, so the draw tells how many there may be at most. Its arguments hold its indices.
    const uint32_t most_indices = buffers.triangle_capacity * 3;
    bgfx::setVertexCount(most_indices);
    bgfx::setIndexBuffer(buffers.indices, 0, most_indices);
    bind_vertices(shape, store, buffers);
    if(revealed_view == UINT16_MAX || !buffers.has_second_pass)
    {
        gfx::submit_indirect(view, program, buffers.args, draw);
        return;
    }
    // The second pass's draw keeps the bindings, the state and the uniforms of the first's, which are what costs to set up.
    gfx::submit_indirect(view, program, buffers.args, draw, 0, BGFX_DISCARD_NONE);
    gfx::submit_indirect(revealed_view, program, buffers.args, buffers.draw_count + draw);
}

void cluster_draw_writer::bind_vertices(const mesh& shape, const cluster_store& store, const cluster_draw_buffers& buffers) const
{
    bgfx::setBuffer(cluster_vertex_drawn_stage, buffers.drawn, bgfx::Access::Read);
    bgfx::setBuffer(cluster_vertex_instances_stage, buffers.instances, bgfx::Access::Read);
    store.bind(cluster_array::words, cluster_vertex_words_stage);
    bgfx::setBuffer(cluster_vertex_vertices_stage, shape.get_hardware_vb()->native_handle(), bgfx::Access::Read);
}

void cluster_draw_writer::submit_surface_owners(bgfx::ViewId view, const cluster_draw_buffers& buffers, const gfx::texture::ptr& depth) const
{
    bgfx::setBuffer(cluster_filled_words_stage, buffers.filled.handle, bgfx::Access::Read);
    bgfx::setBuffer(cluster_filled_drawn_stage, buffers.drawn, bgfx::Access::Read);
    bgfx::setBuffer(cluster_filled_instances_stage, buffers.instances, bgfx::Access::Read);
    gfx::set_texture(programs_.s_cluster_target_depth, cluster_filled_depth_stage, depth);
    bgfx::setState(gfx::clip_quad(1.0f) | BGFX_STATE_WRITE_Z | BGFX_STATE_DEPTH_TEST_ALWAYS);
    bgfx::submit(view, fill_programs_.surface_owners->native_handle());
}

void cluster_draw_writer::submit_surfaces(bgfx::ViewId view,
                                          bgfx::ProgramHandle program,
                                          const mesh& shape,
                                          const cluster_store& store,
                                          const cluster_draw_buffers& buffers,
                                          uint32_t draw,
                                          bool has_own_values) const
{
    const uint32_t most_indices = buffers.tile_capacity * 6;
    gfx::set_uniform(programs_.u_cluster_surface, math::vec4(float(draw), has_own_values ? 1.0f : 0.0f, 0.0f, 0.0f));
    bgfx::setVertexCount(most_indices);
    bgfx::setIndexBuffer(buffers.tiles.handle, 0, most_indices);
    bind_vertices(shape, store, buffers);
    bgfx::setBuffer(cluster_surface_filled_stage, buffers.filled.handle, bgfx::Access::Read);
    store.bind(cluster_array::clusters, cluster_surface_records_stage);
    gfx::submit_indirect(view, program, buffers.args, buffers.get_draw_count() + draw);
}

void cluster_draw_writer::submit_filled(bgfx::ViewId view,
                                        bgfx::ViewId revealed_view,
                                        uint64_t state,
                                        uint32_t stencil,
                                        const cluster_draw_buffers& buffers,
                                        const bgfx::TransientVertexBuffer* part) const
{
    if(buffers.fill == cluster_fill::nothing)
    {
        return;
    }
    bgfx::setBuffer(cluster_filled_words_stage, buffers.filled.handle, bgfx::Access::Read);
    bgfx::setStencil(stencil);
    if(part != nullptr)
    {
        bgfx::setVertexBuffer(0, part);
        bgfx::setState(state);
    }
    else
    {
        bgfx::setState(gfx::clip_quad(1.0f) | state);
    }
    const bgfx::ProgramHandle program = fill_programs_.filled->native_handle();
    if(revealed_view != UINT16_MAX && buffers.has_second_pass && buffers.fills_second_pass())
    {
        bgfx::submit(view, program, 0, BGFX_DISCARD_NONE);
        bgfx::submit(revealed_view, program);
        return;
    }
    bgfx::submit(view, program);
}

} // namespace unravel
