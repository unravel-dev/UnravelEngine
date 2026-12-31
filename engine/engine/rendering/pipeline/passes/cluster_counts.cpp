#include "cluster_counts.h"

#include <engine/rendering/clusters/cluster_store.h>
#include <engine/rendering/gpu_resource_utils.h>

#include <algorithm>
#include <cstring>

namespace unravel
{

cluster_counts::~cluster_counts()
{
    for(auto& copied : copies_)
    {
        gpu_resource::destroy_handle(copied.image);
        gpu_resource::destroy_handle(copied.coarsening);
    }
}

void cluster_counts::init(rtti::context& ctx)
{
    readback_.init(ctx);
}

void cluster_counts::begin_run(bool is_wanted)
{
    copy_count_ = 0;
    is_copying_ = is_wanted && !sample_.is_reading() && readback_.begin();
}

void cluster_counts::copy(bgfx::ViewId view, const cluster_draw_buffers& buffers)
{
    if(!is_copying_)
    {
        return;
    }
    if(copy_count_ == copies_.size())
    {
        copies_.push_back({gpu_count_readback::make_image()});
    }
    copied_counts& copied = copies_[copy_count_++];
    copied.triangle_capacity = buffers.triangle_capacity;
    readback_.copy(view, buffers.counters, cluster_counter_clusters, copied.image);
    copied.may_coarsen = buffers.may_coarsen;
    if(copied.may_coarsen)
    {
        if(!bgfx::isValid(copied.coarsening))
        {
            copied.coarsening = gpu_count_readback::make_image();
        }
        readback_.copy(view, buffers.counters, cluster_counter_coarsening, copied.coarsening);
    }
}

void cluster_counts::read(bgfx::ViewId view)
{
    if(!is_copying_)
    {
        return;
    }
    is_copying_ = false;
    sample_.begin();
    for(size_t i = 0; i < copy_count_; ++i)
    {
        sample_.read(view,
                     copies_[i].image,
                     [capacity = copies_[i].triangle_capacity](cluster_stats& total, uint32_t clusters, uint32_t triangles)
                     {
                         total.add_drawn(clusters, triangles, capacity);
                     });
        if(copies_[i].may_coarsen)
        {
            sample_.read(view,
                         copies_[i].coarsening,
                         [](cluster_stats& total, uint32_t bits, uint32_t)
                         {
                             float coarsening = 1.0f;
                             std::memcpy(&coarsening, &bits, sizeof(coarsening));
                             total.coarsening = (std::max)(total.coarsening, coarsening);
                         });
        }
    }
}

} // namespace unravel
