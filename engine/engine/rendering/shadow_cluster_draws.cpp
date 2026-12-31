#include "shadow_cluster_draws.h"

#include <engine/profiler/profiler.h>
#include <engine/rendering/model_render_records.h>

#include <graphics/render_pass.h>

namespace unravel
{
namespace shadow
{

shadow_cluster_draws::shadow_cluster_draws(rtti::context& ctx)
{
    writer_.init(ctx, false);
    counts_.init(ctx);
}

void shadow_cluster_draws::begin_run(cluster_store* store, bool counts_drawn)
{
    store_ = store != nullptr && writer_.begin() ? store : nullptr;
    if(store_ == nullptr)
    {
        return;
    }
    store_->update();
    stats_ = {};
    counts_drawn_ = counts_drawn;
    counts_.begin_run(counts_drawn);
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
    if(list_.get_chunks().empty())
    {
        return nullptr;
    }
    // The maps draw one after another, so all of them share the buffers of the first phase, which the G-buffer writes later.
    const auto& buffers = writer_.dispatch(view, list_, *store_, 0);
    counts_.copy(view, buffers);
    return &buffers;
}

auto shadow_cluster_draws::count_run() -> const cluster_stats&
{
    if(counts_drawn_)
    {
        // Every run makes it while the counts show, so the passes after it keep their places in the frame.
        const gfx::render_pass read_pass("Shadowmap Cluster Counts");
        counts_.read(read_pass.id);
    }
    if(stats_.submeshes > 0)
    {
        stats_.add(counts_.get_last());
    }
    return stats_;
}

} // namespace shadow
} // namespace unravel
