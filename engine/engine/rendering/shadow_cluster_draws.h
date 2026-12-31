#pragma once

#include <engine/rendering/batch_collector.h>
#include <engine/rendering/clusters/cluster_stats.h>
#include <engine/rendering/pipeline/passes/cluster_draw_writer.h>

#include <context/context.hpp>
#include <hpp/span.hpp>

#include <bgfx/bgfx.h>

#include <cstdint>

namespace unravel
{
class drawn_model;
class mesh;
struct model_draw;

namespace shadow
{

/**
 * @brief Draws the large rigid casters of the lights' shadow maps from clusters (cluster_mesh). Every light shares it.
 *
 * A map picks its clusters itself, by the size of its texels where they stand from the light, and not by the camera: a map
 * whose casters stand still is kept while the camera moves. Its dispatches run in its own view, ahead of its draws.
 */
class shadow_cluster_draws
{
public:
    explicit shadow_cluster_draws(rtti::context& ctx);
    shadow_cluster_draws(const shadow_cluster_draws&) = delete;
    auto operator=(const shadow_cluster_draws&) -> shadow_cluster_draws& = delete;

    /**
     * @brief Starts the maps of a pipeline run, drawn from the clusters in @p store. Null draws none from clusters, as while
     *        the programs are loading: the rest is for a run that is_running() alone.
     * @param counts Takes what the graphics card counts of its draws, for as long as the run lasts; null for none.
     */
    void begin_run(cluster_store* store, gpu_frame_counts* counts);
    auto is_running() const -> bool
    {
        return store_ != nullptr;
    }

    /// Another number, never 0, whenever maps drawn from the same casters may hold something else.
    auto get_content_key() const -> uint64_t;

    /// Whether @p draw, a cast of @p drawn at level of detail @p lod_index, is drawn from clusters (draws_from_clusters).
    auto takes(const drawn_model& drawn, const model_draw& draw, uint32_t lod_index) const -> bool;

    /// Keeps the clusters of @p meshes, which the maps that are not drawn again this frame hold: drawing them again would
    /// read those from the disk.
    void keep(hpp::span<const mesh* const> meshes);

    /**
     * @brief Dispatches in view @p view what draws the prepared batches of @p casters into the map that @p seen is of, whose
     *        draws take offsets from @p origin. Each batch gets its first draw.
     * @return What the draws read, for this view alone; null when the map sees none.
     */
    auto dispatch(bgfx::ViewId view, const cluster_view& seen, const math::vec3& origin, const shadow_batch_collector& casters)
        -> const cluster_draw_buffers*;

    /// What the run let the graphics card draw, after its last map.
    auto get_stats() const -> const cluster_stats&
    {
        return stats_;
    }

private:
    cluster_draw_writer writer_;
    /// Null while it is not running.
    cluster_store* store_ = nullptr;
    cluster_draw_list list_;
    cluster_stats stats_;
    /// Null while the run counts nothing.
    gpu_frame_counts* counts_ = nullptr;
};

} // namespace shadow
} // namespace unravel
