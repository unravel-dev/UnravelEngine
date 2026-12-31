#pragma once

#include <bgfx/bgfx.h>

#include <cstdint>

namespace unravel
{
class cluster_draw_list;
struct cluster_room;
struct occlusion_input;

/// The words of cluster_draw_buffers::counters, CLUSTER_COUNTER_* of clusters/clusters.sh: the clusters drawn, their triangles,
/// those of them whose draws found no room, how many times larger than the view's the error allowance is (a float, 0 where it
/// can not be larger), two words for each allowance the graphics card tries, the clusters the first of two passes put aside,
/// those it drew, then a word a draw of each pass.
constexpr uint32_t cluster_coarsening_steps = 16;
constexpr uint32_t cluster_counter_clusters = 0;
constexpr uint32_t cluster_counter_triangles = 1;
constexpr uint32_t cluster_counter_lost = 2;
constexpr uint32_t cluster_counter_coarsening = 3;
constexpr uint32_t cluster_counter_steps = 4;
constexpr uint32_t cluster_counter_hidden = cluster_counter_steps + 2 * cluster_coarsening_steps;
constexpr uint32_t cluster_counter_first_revealed = cluster_counter_hidden + 1;
constexpr uint32_t cluster_counter_draws = cluster_counter_first_revealed + 1;

/// The dispatches in cluster_draw_buffers::dispatch_args, CLUSTER_DISPATCH_* of clusters/clusters.sh: of the indices of a
/// pass, and of the cull of the second.
constexpr uint32_t cluster_dispatch_indices = 0;
constexpr uint32_t cluster_dispatch_revealed = 1;
constexpr uint32_t cluster_dispatch_revealed_indices = 2;
constexpr uint32_t cluster_dispatch_count = 3;

/**
 * @brief What the graphics card writes to draw one phase of a run from clusters.
 *
 * Large, so every view shares those of the cluster_store: a run writes them before its draws read them, and nothing reads
 * them after the run.
 */
struct cluster_draw_buffers
{
    cluster_draw_buffers() = default;
    ~cluster_draw_buffers();
    cluster_draw_buffers(const cluster_draw_buffers&) = delete;
    auto operator=(const cluster_draw_buffers&) -> cluster_draw_buffers& = delete;

    /// The most any phase has room for on this device.
    static auto get_most_room() -> cluster_room;

    /// Makes room for what @p list may draw with what @p occlusion hides left out; for @ref triangles only @p with_triangles.
    void reserve(const cluster_draw_list& list, const occlusion_input& occlusion, bool with_triangles);
    /// How many draws there are: with a second pass, those of it follow the first's.
    auto get_draw_count() const -> uint32_t
    {
        return has_second_pass ? 2 * draw_count : draw_count;
    }
    /// How many clusters the first pass may put aside: none when no second one follows.
    auto get_aside_capacity() const -> uint32_t
    {
        return has_second_pass ? hidden_capacity : 0;
    }
    /// Lets go of @ref triangles.
    void release_triangles();

    /// CLUSTER_COUNTER_* of clusters/clusters.sh.
    bgfx::DynamicIndexBufferHandle counters{bgfx::kInvalidHandle};
    /// A row for each cluster drawn.
    bgfx::DynamicVertexBufferHandle drawn{bgfx::kInvalidHandle};
    /// Two words for each cluster the first of two passes puts aside. There once occlusion is tested, as the program binds it.
    bgfx::DynamicIndexBufferHandle hidden{bgfx::kInvalidHandle};
    bgfx::DynamicIndexBufferHandle indices{bgfx::kInvalidHandle};
    /// Which cluster each triangle of @ref indices is of: only for the debug views.
    bgfx::DynamicIndexBufferHandle triangles{bgfx::kInvalidHandle};
    bgfx::IndirectBufferHandle args{bgfx::kInvalidHandle};
    bgfx::IndirectBufferHandle dispatch_args{bgfx::kInvalidHandle};
    uint32_t counter_capacity = 0;
    uint32_t drawn_capacity = 0;
    uint32_t hidden_capacity = 0;
    uint32_t triangle_capacity = 0;
    uint32_t debug_triangle_capacity = 0;
    uint32_t args_capacity = 0;
    /// The draws of a pass, and whether a second one draws what the first hid wrongly.
    uint32_t draw_count = 0;
    bool has_second_pass = false;
    /// Whether cluster_counter_coarsening holds an allowance: what they were written for might not have found room.
    bool may_coarsen = false;
    uint32_t last_used_frame = 0;
    /// The last frame that a run used @ref triangles in.
    uint32_t last_triangles_frame = 0;
};

} // namespace unravel
