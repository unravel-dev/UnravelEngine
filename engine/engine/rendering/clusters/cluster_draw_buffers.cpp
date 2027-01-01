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

/// The triangles there is room for whatever the size of a view: those of many small things far away, which keep their last few
/// triangles however few pixels they fill.
constexpr float cluster_view_triangles = 2000000.0f;
/// Those there is room for on a pixel besides, whose center each of them covers or nearly so.
constexpr float cluster_pixel_triangles = 1.05f;
/// How many of its triangles show of a cluster at least, on average over a view: one takes the room of so many.
constexpr uint32_t cluster_least_shown = 8;
/// The most triangles a phase has room for: 96 MB of indices.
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

void occasional_buffer::release()
{
    gpu_resource::destroy_handle(handle);
    capacity = 0;
}

cluster_draw_buffers::~cluster_draw_buffers()
{
    gpu_resource::destroy_handle(counters);
    gpu_resource::destroy_handle(drawn);
    gpu_resource::destroy_handle(listed);
    gpu_resource::destroy_handle(hidden);
    gpu_resource::destroy_handle(indices);
    triangles.release();
    filled.release();
    gpu_resource::destroy_handle(args);
    gpu_resource::destroy_handle(dispatch_args);
}

auto cluster_draw_buffers::get_room(const cluster_view& view) -> cluster_room
{
    constexpr uint32_t triangle_bytes = 3 * sizeof(uint32_t);
    const uint64_t most_on_device = gpu_resource::get_max_buffer_bytes(sizeof(uint32_t)) / triangle_bytes;
    const auto most = uint32_t(std::min<uint64_t>(cluster_most_triangles, most_on_device));
    const float wanted = cluster_view_triangles + view.raster.size.x * view.raster.size.y * cluster_pixel_triangles;
    const uint32_t triangles = wanted < float(most) ? uint32_t(wanted) : most;
    return {triangles / cluster_least_shown, triangles};
}

void cluster_draw_buffers::reserve_triangles()
{
    triangles.last_used_frame = last_used_frame;
    gpu_resource::reserve_buffer(triangles.handle,
                                 triangles.capacity,
                                 {triangle_capacity, cluster_least_triangles, triangle_capacity},
                                 &make_counted_uint_buffer);
}

auto cluster_draw_buffers::reserve_filled(const cluster_raster& raster) -> uint32_t
{
    const auto pixels = uint32_t(raster.size.x) * uint32_t(raster.size.y);
    is_filled = true;
    filled.last_used_frame = last_used_frame;
    gpu_resource::reserve_buffer(filled.handle, filled.capacity, {pixels, pixels, pixels}, &make_counted_uint_buffer);
    return pixels;
}

void cluster_draw_buffers::reserve(const cluster_draw_list& list, const occlusion_input& occlusion)
{
    using gpu_resource::reserve_buffer;
    draw_count = uint32_t(list.get_draws().size());
    has_second_pass = occlusion.pyramid != nullptr && occlusion.has_second_pass;
    is_filled = false;
    const cluster_room& room = list.get_room();
    // Where all it lists has room it needs no more than that; else it may pick any clusters.
    const bool may_pick_again = list.get_most_coarsening() > 1.0f;
    const uint32_t wanted_clusters = may_pick_again ? room.clusters : list.get_cluster_count();
    const uint32_t wanted_triangles = may_pick_again ? room.triangles : uint32_t(list.get_triangle_count());
    reserve_buffer(counters, counter_capacity, {get_counter_count(), cluster_least_entries}, &gpu_resource::make_uint_buffer);
    reserve_buffer(drawn,
                   drawn_capacity,
                   {wanted_clusters, cluster_least_entries, room.clusters},
                   [](uint32_t count)
                   {
                       return gpu_resource::make_uint_buffer(count * cluster_drawn_words);
                   });
    reserve_buffer(listed,
                   listed_capacity,
                   {list.get_chunk_count(), cluster_least_entries},
                   [](uint32_t count)
                   {
                       return gpu_resource::make_uint_buffer(count * cluster_listed_words);
                   });
    if(occlusion.pyramid != nullptr)
    {
        reserve_buffer(hidden,
                       hidden_capacity,
                       {has_second_pass ? list.get_chunk_count() : 0, cluster_least_entries},
                       [](uint32_t count)
                       {
                           return gpu_resource::make_uint_buffer(count * cluster_hidden_words);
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
                   {wanted_triangles, cluster_least_triangles, room.triangles},
                   [](uint32_t count)
                   {
                       return make_counted_uint_buffer(count * 3);
                   });
    if(!bgfx::isValid(dispatch_args))
    {
        dispatch_args = bgfx::createIndirectBuffer(cluster_dispatches);
    }
}

} // namespace unravel
