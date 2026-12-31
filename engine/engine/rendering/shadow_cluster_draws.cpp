#include "shadow_cluster_draws.h"

#include <engine/profiler/profiler.h>
#include <engine/rendering/model_render_records.h>

namespace unravel
{
namespace shadow
{

shadow_cluster_draws::shadow_cluster_draws(rtti::context& ctx)
{
    writer_.init(ctx, false);
}

void shadow_cluster_draws::begin_run(cluster_store* store, gpu_frame_counts* counts)
{
    counts_ = counts;
    store_ = store != nullptr && writer_.begin() ? store : nullptr;
    if(store_ == nullptr)
    {
        return;
    }
    store_->update();
    stats_ = {};
}

auto shadow_cluster_draws::get_content_key() const -> uint64_t
{
    return store_->get_added_serial() + 1;
}

auto shadow_cluster_draws::takes(const drawn_model& drawn, const model_draw& draw, uint32_t lod_index) const -> bool
{
    return draws_from_clusters(*store_, drawn, draw, lod_index);
}

void shadow_cluster_draws::keep(hpp::span<const mesh* const> meshes)
{
    for(const mesh* shape : meshes)
    {
        store_->keep(shape);
    }
}

auto shadow_cluster_draws::dispatch(bgfx::ViewId view,
                                    const cluster_view& seen,
                                    const math::vec3& origin,
                                    const shadow_batch_collector& casters) -> const cluster_draw_buffers*
{
    APP_SCOPE_PERF("Rendering/Shadow Clusters");
    list_.fill(seen,
               origin,
               cluster_draw_buffers::get_most_room(),
               [&]()
               {
                   for(auto* batch : casters.get_prepared_batches())
                   {
                       list_.add_batch(*store_, *batch, batch->key.cull);
                   }
               });
    stats_.submeshes += uint32_t(list_.get_draws().size());
    stats_.tested_clusters += list_.get_cluster_count();
    stats_.is_over_room |= list_.get_most_coarsening() > 1.0f;
    if(list_.get_chunks().empty())
    {
        return nullptr;
    }
    // The maps draw one after another, so all of them share the buffers of the first phase, which the G-buffer writes later.
    const auto& buffers = writer_.dispatch(view, list_, *store_, 0);
    if(counts_ != nullptr)
    {
        add_cluster_counts(*counts_, view, gpu_count_source::shadow_clusters, buffers, list_);
    }
    return &buffers;
}

} // namespace shadow
} // namespace unravel
