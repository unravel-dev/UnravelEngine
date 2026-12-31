#include "cluster_draw_buffers.h"
#include "cluster_draw_list.h"

#include <engine/rendering/gpu_resource_utils.h>
#include <engine/rendering/occlusion_pyramid.h>

#include <graphics/eviction.h>

#include <algorithm>

namespace unravel
{
namespace
{

/// The most clusters and triangles a phase has room for: 16 MB of rows, and 96 MB of indices.
constexpr uint32_t cluster_most_drawn = 1u << 20u;
constexpr uint32_t cluster_most_triangles = 1u << 23u;
/// The least entries the buffers are made for.
constexpr uint32_t cluster_least_entries = 256;
constexpr uint32_t cluster_least_triangles = 1u << 16u;

/// A buffer of @p words words within the memory budget of the GPU.
auto make_counted_uint_buffer(uint32_t words) -> bgfx::DynamicIndexBufferHandle
{
    const uint64_t bytes = uint64_t(words) * sizeof(uint32_t);
    gfx::eviction::reclaim_for(bytes);
    const auto handle = gpu_resource::make_uint_buffer(words);
    gfx::eviction::note_pending_allocation(bytes);
    return handle;
}

} // namespace

cluster_draw_buffers::~cluster_draw_buffers()
{
    gpu_resource::destroy_handle(counters);
    gpu_resource::destroy_handle(drawn);
    gpu_resource::destroy_handle(hidden);
    gpu_resource::destroy_handle(indices);
    gpu_resource::destroy_handle(triangles);
    gpu_resource::destroy_handle(args);
    gpu_resource::destroy_handle(dispatch_args);
}

void cluster_draw_buffers::release_triangles()
{
    gpu_resource::destroy_handle(triangles);
    debug_triangle_capacity = 0;
}

auto cluster_draw_buffers::get_most_room() -> cluster_room
{
    constexpr uint32_t triangle_bytes = 3 * sizeof(uint32_t);
    const uint64_t most_on_device = gpu_resource::get_max_buffer_bytes(sizeof(uint32_t)) / triangle_bytes;
    return {cluster_most_drawn, uint32_t(std::min<uint64_t>(cluster_most_triangles, most_on_device))};
}

void cluster_draw_buffers::reserve(const cluster_draw_list& list, const occlusion_input& occlusion, bool with_triangles)
{
    using gpu_resource::reserve_buffer;
    draw_count = uint32_t(list.get_draws().size());
    has_second_pass = occlusion.pyramid != nullptr && occlusion.has_second_pass;
    const cluster_room most = get_most_room();
    const auto wanted_triangles = uint32_t(std::min<uint64_t>(list.get_triangle_count(), most.triangles));
    may_coarsen = list.get_most_coarsening() > 1.0f;
    reserve_buffer(counters,
                   counter_capacity,
                   {cluster_counter_draws + get_draw_count(), cluster_least_entries},
                   &gpu_resource::make_uint_buffer);
    reserve_buffer(drawn,
                   drawn_capacity,
                   {list.get_cluster_count(), cluster_least_entries, most.clusters},
                   &gpu_resource::make_compute_uint4_buffer);
    if(occlusion.pyramid != nullptr)
    {
        reserve_buffer(hidden,
                       hidden_capacity,
                       {has_second_pass ? list.get_cluster_count() : 0, cluster_least_entries, most.clusters},
                       [](uint32_t count)
                       {
                           return gpu_resource::make_uint_buffer(count * 2);
                       });
    }
    reserve_buffer(args,
                   args_capacity,
                   {get_draw_count(), cluster_least_entries},
                   [](uint32_t count)
                   {
                       return bgfx::createIndirectBuffer(count);
                   });
    reserve_buffer(indices,
                   triangle_capacity,
                   {wanted_triangles, cluster_least_triangles, most.triangles},
                   [](uint32_t count)
                   {
                       return make_counted_uint_buffer(count * 3);
                   });
    if(with_triangles)
    {
        reserve_buffer(triangles,
                       debug_triangle_capacity,
                       {triangle_capacity, cluster_least_triangles, most.triangles},
                       &make_counted_uint_buffer);
    }
    if(!bgfx::isValid(dispatch_args))
    {
        dispatch_args = bgfx::createIndirectBuffer(cluster_dispatch_count);
    }
}

} // namespace unravel
