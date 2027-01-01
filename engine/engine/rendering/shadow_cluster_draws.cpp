#include "shadow_cluster_draws.h"

#include <engine/profiler/profiler.h>
#include <engine/rendering/model_render_records.h>

#include <algorithm>

namespace unravel
{
namespace shadow
{
namespace
{

/// The transient texture every map's pyramid is built in, one after another.
constexpr const char* SHADOW_PYRAMID_TEXTURE = "SHADOW_OCCLUSION_PYRAMID";

/// Whether the rasterizer takes longer for the small triangles of the map of @p list than drawing them without it does, which writes
/// and reads a word for each texel however few they are.
auto pays_to_fill(const cluster_draw_list& list) -> bool
{
    constexpr float LEAST_LISTED_TRIANGLES_PER_TEXEL = 2.0f;
    const math::vec2& size = list.get_view().raster.size;
    return float(list.get_fillable_triangle_count()) >= LEAST_LISTED_TRIANGLES_PER_TEXEL * size.x * size.y;
}

} // namespace

shadow_cluster_draws::shadow_cluster_draws(rtti::context& ctx)
{
    writer_.init(ctx, true);
}

void shadow_cluster_draws::begin_run(const shadow_cluster_run& run)
{
    run_ = run;
    if(run_.store != nullptr && !writer_.begin())
    {
        run_.store = nullptr;
    }
    if(!is_running())
    {
        return;
    }
    run_.store->update();
    stats_ = {};
}

auto shadow_cluster_draws::can_test_occlusion() const -> bool
{
    return writer_.can_test_occlusion();
}

auto shadow_cluster_draws::is_ready(const mesh* shape) const -> bool
{
    return run_.store->find(shape) != nullptr;
}

auto shadow_cluster_draws::takes(const drawn_model& drawn, const model_draw& draw, uint32_t lod_index) const -> bool
{
    return draws_from_clusters(*run_.store, drawn, draw, lod_index);
}

void shadow_cluster_draws::keep(const mesh* shape)
{
    run_.store->keep(shape);
}

auto shadow_cluster_draws::build_pyramid(const hiz_pass::depth_source& map,
                                         const shadow_map_place& place,
                                         bgfx::ViewId view) const -> occlusion_pyramid
{
    const auto texture = run_.targets->tex_acquire_transient(SHADOW_PYRAMID_TEXTURE, hiz_pass::get_farthest_desc(map.size));
    const occlusion_source source{.depth = map, .is_standard_depth = true, .view_proj = place.view_proj, .eye = place.origin};
    return build_occlusion_pyramid(*run_.pyramids, *run_.targets, source, texture, {view, view});
}

auto shadow_cluster_draws::reads_data(const shadow_batch_collector& casters, gpu_program& data_program) const -> bool
{
    if(!cluster_store::draws_from_data())
    {
        return false;
    }
    data_program.set_wanted(true);
    const auto& batches = casters.get_prepared_batches();
    return data_program.begin() && std::all_of(batches.begin(),
                                               batches.end(),
                                               [](const auto* batch)
                                               {
                                                   return can_read_cluster_data(*batch->key.mesh_ptr, batch->key.masked_graph.get());
                                               });
}

auto shadow_cluster_draws::dispatch(bgfx::ViewId view,
                                    const cluster_view& seen,
                                    const shadow_batch_collector& casters,
                                    const shadow_map_occlusion* occlusion,
                                    bool may_fill,
                                    gpu_program& data_program) -> const cluster_draw_buffers*
{
    APP_SCOPE_PERF("Rendering/Shadow Clusters");
    list_.fill(seen,
               cluster_draw_buffers::get_room(seen),
               [&]()
               {
                   for(auto* batch : casters.get_prepared_batches())
                   {
                       // A caster with a program of its own may clip its triangles.
                       list_.add_batch(*run_.store, *batch, batch->key.cull, !batch->key.uses_graph_mask());
                   }
               });
    stats_.submeshes += uint32_t(list_.get_draws().size());
    stats_.candidate_clusters += list_.get_cluster_count();
    if(list_.get_ranges().empty())
    {
        return nullptr;
    }
    occlusion_pyramid last;
    if(occlusion != nullptr)
    {
        last = build_pyramid(occlusion->map, occlusion->last, occlusion->last_depth);
    }
    const bool hides = last.texture != nullptr;
    const bool fills = may_fill && pays_to_fill(list_);
    // The maps draw one after another, so all of them share the buffers of the first phase, which the G-buffer writes later, and
    // the one pyramid.
    const auto& buffers = writer_.dispatch(view,
                                           list_,
                                           *run_.store,
                                           0,
                                           {.pyramid = hides ? &last : nullptr, .has_second_pass = hides},
                                           fills,
                                           reads_data(casters, data_program));
    if(hides)
    {
        const auto drawn = build_pyramid(occlusion->map, {seen.raster.view_proj, seen.origin}, occlusion->drawn_depth);
        writer_.dispatch_revealed(occlusion->drawn_depth, list_, *run_.store, buffers, &drawn);
    }
    if(run_.counts != nullptr)
    {
        add_cluster_counts(*run_.counts, hides ? occlusion->drawn_depth : view, gpu_count_source::shadow_clusters, buffers, list_);
    }
    return &buffers;
}

} // namespace shadow
} // namespace unravel
