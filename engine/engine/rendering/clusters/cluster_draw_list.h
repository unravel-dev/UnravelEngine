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
    std::array<uint32_t, 2> unused{};
    cluster_facing facing;
};
constexpr uint32_t cluster_instance_rows = sizeof(cluster_instance) / sizeof(cluster_row);
static_assert(sizeof(cluster_instance) == cluster_instance_rows * sizeof(cluster_row), "A draw takes whole rows.");

/// The clusters of a chunk in one place, for a thread group to test: a row.
struct cluster_chunk_draw
{
    /// The draw they belong to.
    uint32_t draw = 0;
    uint32_t first_cluster = 0;
    uint32_t cluster_count = 0;
    uint32_t unused = 0;
};
static_assert(sizeof(cluster_chunk_draw) == sizeof(cluster_row), "A chunk takes one row.");

/// The clusters and triangles that the buffers of a phase have room for at most (cluster_draw_buffers::get_most_room).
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

/// The draws of a view and the chunks of clusters it may see of them, which the graphics card tests cluster by cluster.
class ENGINE_EXPORT cluster_draw_list
{
public:
    void clear();

    /**
     * @brief Lists anew what @p view may see of the draws that @p add_draws adds, for a phase with room for @p room.
     *
     * A list that may hold more than that is made again with the clusters of larger errors too: the graphics card then picks the
     * least error allowance with room for all (cluster_draw_writer::dispatch), so a view full of detail gets coarser and no
     * mesh goes missing.
     * @param origin What the positions of the view are offsets from.
     * @param add_draws Adds the draws; called once or twice.
     */
    template<typename AddDraws>
    void fill(const cluster_view& view, const math::vec3& origin, const cluster_room& room, AddDraws&& add_draws)
    {
        begin(view, origin, room, 1.0f);
        add_draws();
        if(is_over_room())
        {
            begin(view, origin, room, cluster_most_coarsening);
            add_draws();
        }
    }

    /**
     * @brief Adds a draw, from within fill(): submesh @p submesh of @p mesh, which stands at @p world, with what the view may see
     *        of it.
     * @param first_instance cluster_instance::first_instance.
     * @param cull The faces its state culls (get_drawn_cull).
     */
    void add(const stored_clusters& mesh,
             uint32_t submesh,
             const math::mat4& world,
             uint32_t first_instance,
             cull_type cull);

    /// Adds a draw for each instance of @p batch and tells the batch its first draw. A draw names its instance by its place in
    /// the batch, so that order is the one to submit them in. A batch whose mesh @p store does not hold, as one that was
    /// loaded again since its draws were taken, loses its instances: there is nothing to draw them from.
    template<typename Key>
    void add_batch(const cluster_store& store, batch_group_t<Key>& batch, cull_type cull)
    {
        batch.first_draw = uint32_t(draws_.size());
        const stored_clusters* stored = store.find(*batch.key.mesh_ptr);
        if(stored == nullptr)
        {
            batch.instances.clear();
            return;
        }
        uint32_t place = 0;
        for(const batch_instance& instance : batch.instances)
        {
            add(*stored, batch.key.submesh_index, *instance.world_transform_ptr, place++, cull);
        }
    }

    /// The view of the last fill().
    auto get_view() const -> const cluster_view&
    {
        return view_;
    }
    auto get_origin() const -> const math::vec3&
    {
        return origin_;
    }
    /// How many times larger than the view's the error allowance may get: 1 when all it lists has room, else the graphics card
    /// has to pick one up to cluster_most_coarsening.
    auto get_most_coarsening() const -> float
    {
        return most_coarsening_;
    }
    auto get_draws() const -> hpp::span<const cluster_instance>
    {
        return {draws_.data(), draws_.size()};
    }
    auto get_chunks() const -> hpp::span<const cluster_chunk_draw>
    {
        return {chunks_.data(), chunks_.size()};
    }
    /// The clusters in the chunks, and their triangles: no more are drawn.
    auto get_cluster_count() const -> uint32_t
    {
        return cluster_count_;
    }
    auto get_triangle_count() const -> uint64_t
    {
        return triangle_count_;
    }

private:
    /// Starts a list for @p view.
    void begin(const cluster_view& view, const math::vec3& origin, const cluster_room& room, float most_coarsening);
    auto is_over_room() const -> bool
    {
        return cluster_count_ > room_.clusters || triangle_count_ > room_.triangles;
    }

    cluster_view view_;
    math::vec3 origin_{0.0f};
    cluster_room room_;
    float most_coarsening_ = 1.0f;
    std::vector<cluster_instance> draws_;
    std::vector<cluster_chunk_draw> chunks_;
    uint32_t cluster_count_ = 0;
    uint64_t triangle_count_ = 0;
};

} // namespace unravel
