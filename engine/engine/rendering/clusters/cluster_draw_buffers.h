#pragma once

#include <bgfx/bgfx.h>

#include <cstdint>

namespace unravel
{
class cluster_draw_list;
struct cluster_room;
struct cluster_raster;
struct cluster_view;
struct occlusion_input;

/// The words of a cluster in cluster_draw_buffers::drawn and those of a chunk in cluster_draw_buffers::listed and
/// cluster_draw_buffers::hidden: of clusters/clusters.sh.
constexpr uint32_t cluster_drawn_words = 9;
constexpr uint32_t cluster_listed_words = 3;
constexpr uint32_t cluster_hidden_words = 4;

/// The words of cluster_draw_buffers::counters, CLUSTER_COUNTER_* of clusters/clusters.sh: the clusters drawn, their triangles,
/// those of them whose draws found no room, how many times larger than the view's the error allowance is (a float, 0 where all
/// found room with the view's), two words for each allowance the graphics card tries, the chunks that the first of two passes put
/// clusters of aside, the clusters it drew, the triangles that show of what was picked, whether the first pass picks again,
/// the chunks listed, the triangles that the compute shaders drew themselves, the clusters of a pass whose triangles are drawn, then a
/// word a draw of each pass.
constexpr uint32_t cluster_coarsening_steps = 32;
constexpr uint32_t cluster_counter_clusters = 0;
constexpr uint32_t cluster_counter_triangles = 1;
constexpr uint32_t cluster_counter_lost = 2;
constexpr uint32_t cluster_counter_coarsening = 3;
constexpr uint32_t cluster_counter_steps = 4;
constexpr uint32_t cluster_counter_hidden = cluster_counter_steps + 2 * cluster_coarsening_steps;
constexpr uint32_t cluster_counter_first_revealed = cluster_counter_hidden + 1;
constexpr uint32_t cluster_counter_shown = cluster_counter_first_revealed + 1;
constexpr uint32_t cluster_counter_picked_again = cluster_counter_shown + 1;
constexpr uint32_t cluster_counter_listed = cluster_counter_picked_again + 1;
constexpr uint32_t cluster_counter_filled = cluster_counter_listed + 1;
constexpr uint32_t cluster_counter_showing = cluster_counter_filled + 1;
constexpr uint32_t cluster_counter_draws = cluster_counter_showing + 1;

/// The dispatches in cluster_draw_buffers::dispatch_args, CLUSTER_DISPATCH_* of clusters/clusters.sh: of the clusters that a
/// pass picked, of the cull of the second and what it picked, of what lists the chunks again for the first to pick again, what
/// chooses how and what it picked, of the culls of the chunks listed, of what empties @ref cluster_draw_buffers::filled before that,
/// of what gives the tiles of it their indices, of the clusters of a pass whose triangles are drawn, and of what lists these.
constexpr uint32_t cluster_dispatch_picked = 0;
constexpr uint32_t cluster_dispatch_revealed = 1;
constexpr uint32_t cluster_dispatch_revealed_picked = 2;
constexpr uint32_t cluster_dispatch_ranges_again = 3;
constexpr uint32_t cluster_dispatch_coarsen = 4;
constexpr uint32_t cluster_dispatch_picked_again = 5;
constexpr uint32_t cluster_dispatch_listed = 6;
constexpr uint32_t cluster_dispatch_clear_filled = 7;
constexpr uint32_t cluster_dispatch_tiles = 8;
constexpr uint32_t cluster_dispatch_showing = 9;
constexpr uint32_t cluster_dispatch_list_showing = 10;
constexpr uint32_t cluster_dispatches = 11;
/// The clusters that a group of cs_cluster_showing.eshader takes.
constexpr uint32_t cluster_showing_threads = 64;

/// Of clusters/clusters.sh: how a pixel in cluster_draw_buffers::filled names its triangle, the tiles that the surfaces of those pixels
/// are drawn in, for at most so many draws, and the words that cluster_draw_buffers::counters has for them (CLUSTER_TILES_*).
constexpr uint32_t cluster_triangle_bits = 7;
constexpr uint32_t cluster_tile_side = 8;
constexpr uint32_t cluster_tile_draws = 4096;
constexpr uint32_t cluster_tile_list_bits = 20;
constexpr uint32_t cluster_tile_threads = 64;
constexpr uint32_t cluster_tile_corner_bits = 2;
constexpr uint32_t cluster_whole_tile = (1u << 29u) - 1u;
constexpr uint32_t cluster_tiles_listed = 0;
constexpr uint32_t cluster_tiles_placed = 1;
constexpr uint32_t cluster_tiles_draws = 2;

/// What the compute shaders draw themselves of the draws that allow it (cluster_draw_traits::may_fill), into
/// cluster_draw_buffers::filled.
enum class cluster_fill : uint8_t
{
    nothing,
    /// The depths of small triangles, for a target that holds the depth of clip space, standard, and nothing else.
    depths,
    /// Their depths as a camera has them, and which triangle each pixel shows.
    surfaces,
};

/// A buffer that only some runs need: the cluster_store lets go of it once none did for a while.
struct occasional_buffer
{
    bgfx::DynamicIndexBufferHandle handle{bgfx::kInvalidHandle};
    uint32_t capacity = 0;
    uint32_t last_used_frame = 0;

    void release();
};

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

    /**
     * @brief What a phase of @p view has room for on this device. A part is for any view and the rest for the pixels it fills, as
     *        only triangles that a pixel may show take room. A view that needs more is drawn with larger errors, which shows.
     */
    static auto get_room(const cluster_view& view) -> cluster_room;

    /// Makes room for what @p list may draw with what @p occlusion hides left out, and for what the compute shaders draw of it with
    /// @p wanted_fill.
    void reserve(const cluster_draw_list& list, const occlusion_input& occlusion, cluster_fill wanted_fill);
    /// How many draws there are: with a second pass, those of it follow the first's.
    auto get_draw_count() const -> uint32_t
    {
        return has_second_pass ? 2 * draw_count : draw_count;
    }
    /// Whether the compute shaders draw small triangles of the second pass too. Of a camera's the rasterizer draws them: it brings back few
    /// clusters, and what shows the filled pixels goes through the whole target.
    auto fills_second_pass() const -> bool
    {
        return fill == cluster_fill::depths;
    }
    /// The draws of the surfaces in @ref filled, which follow those of the passes in @ref args.
    auto get_surface_draw_count() const -> uint32_t
    {
        return fill == cluster_fill::surfaces ? draw_count : 0;
    }
    /// The first word of @ref counters for the tiles of those surfaces.
    auto get_first_tile_counter() const -> uint32_t
    {
        return cluster_counter_draws + get_draw_count();
    }
    /// The words of @ref counters in use.
    auto get_counter_count() const -> uint32_t
    {
        return get_first_tile_counter() + (fill == cluster_fill::surfaces ? cluster_tiles_draws + get_surface_draw_count() : 0);
    }

    /// The instances of the list and their extra rows, which the writer of the run holds.
    bgfx::DynamicVertexBufferHandle instances{bgfx::kInvalidHandle};
    /// CLUSTER_COUNTER_* of clusters/clusters.sh.
    bgfx::DynamicIndexBufferHandle counters{bgfx::kInvalidHandle};
    /// cluster_drawn_words words for each cluster picked, then a word for each: the list of those whose triangles are drawn
    /// (ClusterListWord).
    bgfx::DynamicIndexBufferHandle drawn{bgfx::kInvalidHandle};
    /// cluster_listed_words words for each chunk that the view may draw something of.
    bgfx::DynamicIndexBufferHandle listed{bgfx::kInvalidHandle};
    /// cluster_hidden_words words for each chunk with clusters put aside. There once occlusion is tested, as the program binds it.
    bgfx::DynamicIndexBufferHandle hidden{bgfx::kInvalidHandle};
    /// Three for each triangle, CLUSTER_CORNER_BITS of clusters/clusters.sh.
    bgfx::DynamicIndexBufferHandle indices{bgfx::kInvalidHandle};
    /// The small triangles that the compute shaders draw themselves: a word a pixel, or two with their surfaces
    /// (clusters/cluster_fill.sh).
    occasional_buffer filled;
    /// The indices of the tiles that those surfaces are drawn in, six for each of tile_capacity, then a word for each tile listed
    /// (clusters/cs_cluster_tiles.eshader).
    occasional_buffer tiles;
    bgfx::IndirectBufferHandle args{bgfx::kInvalidHandle};
    /// cluster_dispatch_*.
    bgfx::IndirectBufferHandle dispatch_args{bgfx::kInvalidHandle};
    uint32_t counter_capacity = 0;
    uint32_t drawn_capacity = 0;
    uint32_t listed_capacity = 0;
    uint32_t hidden_capacity = 0;
    uint32_t triangle_capacity = 0;
    uint32_t args_capacity = 0;
    /// The draws of a pass, and whether a second one draws what the first hid wrongly.
    uint32_t draw_count = 0;
    bool has_second_pass = false;
    /// What @ref filled holds of what its draws leave out, for how many pixels, and how many tiles of them have room.
    cluster_fill fill = cluster_fill::nothing;
    uint32_t filled_pixels = 0;
    uint32_t tile_capacity = 0;
    uint32_t last_used_frame = 0;

private:
    /// Makes room for the pixels of @p raster in @ref filled, and for their tiles.
    void reserve_filled(const cluster_raster& raster);
};

} // namespace unravel
