#pragma once
#include <engine/engine_export.h>

#include "cluster_store.h"

#include <engine/rendering/batch_collector.h>

#include <hpp/span.hpp>

#include <array>
#include <cstdint>
#include <vector>

namespace unravel
{
class drawn_model;
struct model_draw;

/// A draw, which is a submesh in one place, as the shaders read it: cluster_instance_rows rows.
struct cluster_instance
{
    /// The rows of the matrix to offsets from the view origin.
    math::vec4 world[3] = {};
    /// cluster_placement::scale.
    float scale = 1.0f;
    /// Its place in the instance data the draw is submitted with.
    uint32_t first_instance = 0;
    /// The winding on the target that its state culls: 1 for triangles whose corners go counter-clockwise there, -1 for those
    /// whose corners go clockwise, 0 for none.
    float culled_winding = 0.0f;
    /// Whether the compute shaders may draw its small triangles themselves (cluster_draw_writer::dispatch), 1 or 0.
    uint32_t may_fill = 0;
    cluster_facing facing;
    /// cluster_raster::get_clip_rows.
    std::array<math::vec4, 4> clip{};
};
constexpr uint32_t cluster_instance_rows = sizeof(cluster_instance) / sizeof(cluster_row);
static_assert(sizeof(cluster_instance) == cluster_instance_rows * sizeof(cluster_row), "A draw takes whole rows.");

/// The chunks of a cluster_range in one place, for a thread group to test: a row.
struct cluster_range_draw
{
    /// Its place among the draws of the list.
    uint32_t draw = 0;
    /// In the buffer of all chunks.
    uint32_t first_chunk = 0;
    uint32_t chunk_count = 0;
    uint32_t unused = 0;
};
static_assert(sizeof(cluster_range_draw) == sizeof(cluster_row), "A range takes one row.");

/// The clusters that a phase picks, and the triangles that show of them, which its buffers have room for
/// (cluster_draw_buffers::get_room).
struct cluster_room
{
    uint32_t clusters = 0;
    uint32_t triangles = 0;
};

/// How many times larger than the view's the error allowance may get for clusters that find no room otherwise.
constexpr float cluster_most_coarsening = 128.0f;

/// Whether @p draw, one of @p drawn, may be drawn from clusters (draws_from_clusters), which its mesh may not have yet.
auto takes_clusters(const drawn_model& drawn, const model_draw& draw, uint32_t finest_lod) -> bool;

/**
 * @brief Whether @p draw, one of @p drawn, is drawn from the clusters in @p store, whatever level of detail it asks for. Opens
 *        those of a mesh that is new to the store; until they are there it is drawn at that level.
 * @param finest_lod The finest level of detail the model shows: a submesh with few triangles there costs less as one of the
 *        instances of that level.
 */
auto draws_from_clusters(cluster_store& store, const drawn_model& drawn, const model_draw& draw, uint32_t finest_lod) -> bool;

/// The draws of a view and the ranges of clusters it may see of them, which the graphics card tests chunk by chunk.
class ENGINE_EXPORT cluster_draw_list
{
public:
    void clear();

    /**
     * @brief Lists anew what @p view may see of the draws that @p add_draws adds, for a phase with room for @p room.
     *
     * Where that may be more than there is room for, the ranges of larger errors follow: the graphics card then picks the least
     * error allowance with room for all if what it picked had none (cluster_draw_writer::dispatch), so a view full of detail
     * gets coarser and no mesh goes missing.
     */
    template<typename AddDraws>
    void fill(const cluster_view& view, const cluster_room& room, AddDraws&& add_draws)
    {
        begin(view, room);
        add_draws();
        end();
    }

    /**
     * @brief Adds a draw, from within fill(): submesh @p submesh of @p mesh, which stands at @p world, with what the view may see
     *        of it.
     * @param first_instance cluster_instance::first_instance.
     * @param cull The faces its state culls (get_drawn_cull).
     * @param may_fill cluster_instance::may_fill: only for a draw whose depth is that of its triangles alone.
     */
    void add(const stored_clusters& mesh,
             uint32_t submesh,
             const math::mat4& world,
             uint32_t first_instance,
             cull_type cull,
             bool may_fill = false);

    /// Adds a draw for each instance of @p batch and tells the batch its first draw. A draw names its instance by its place in
    /// the batch, so that order is the one to submit them in. A batch whose mesh @p store does not hold, as one that was
    /// loaded again since its draws were taken, loses its instances: there is nothing to draw them from.
    template<typename Key>
    void add_batch(const cluster_store& store, batch_group_t<Key>& batch, cull_type cull, bool may_fill = false)
    {
        batch.first_draw = uint32_t(draws_.size());
        const stored_clusters* stored = store.find(batch.key.mesh_ptr.get());
        if(stored == nullptr)
        {
            batch.instances.clear();
            return;
        }
        uint32_t place = 0;
        for(const batch_instance& instance : batch.instances)
        {
            add(*stored, batch.key.submesh_index, *instance.world_transform_ptr, place++, cull, may_fill);
        }
    }

    /// The view of the last fill().
    auto get_view() const -> const cluster_view&
    {
        return view_;
    }
    auto get_room() const -> const cluster_room&
    {
        return room_;
    }
    /// How many times larger than the view's the error allowance may get: 1 when all it lists has room, else
    /// cluster_most_coarsening.
    auto get_most_coarsening() const -> float
    {
        return most_coarsening_;
    }
    auto get_draws() const -> hpp::span<const cluster_instance>
    {
        return {draws_.data(), draws_.size()};
    }
    /// The ranges that the view may see something of, then those that it only may with a larger error allowance.
    auto get_ranges() const -> hpp::span<const cluster_range_draw>
    {
        return {ranges_.data(), ranges_.size()};
    }
    auto get_view_range_count() const -> uint32_t
    {
        return view_range_count_;
    }
    /// The chunks of all of them.
    auto get_chunk_count() const -> uint32_t
    {
        return chunk_count_;
    }
    /// The clusters in those of the view, and the most triangles it draws of them with its own allowance.
    auto get_cluster_count() const -> uint32_t
    {
        return cluster_count_;
    }
    auto get_triangle_count() const -> uint64_t
    {
        return triangle_count_;
    }
    /// Those of the draws that cluster_instance::may_fill allows.
    auto get_fillable_triangle_count() const -> uint64_t
    {
        return fillable_triangle_count_;
    }

private:
    /// Starts a list for @p view.
    void begin(const cluster_view& view, const cluster_room& room);
    /// Appends the ranges of larger errors when the view's may find no room.
    void end();

    cluster_view view_;
    cluster_room room_;
    float most_coarsening_ = 1.0f;
    std::vector<cluster_instance> draws_;
    std::vector<cluster_range_draw> ranges_;
    /// Those of larger errors, until end().
    std::vector<cluster_range_draw> coarser_ranges_;
    uint32_t view_range_count_ = 0;
    uint32_t chunk_count_ = 0;
    uint32_t cluster_count_ = 0;
    uint64_t triangle_count_ = 0;
    uint64_t fillable_triangle_count_ = 0;
};

} // namespace unravel
