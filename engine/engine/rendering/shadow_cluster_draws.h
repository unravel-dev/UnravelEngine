#pragma once

#include <engine/rendering/batch_collector.h>
#include <engine/rendering/clusters/cluster_stats.h>
#include <engine/rendering/pipeline/passes/cluster_draw_writer.h>
#include <engine/rendering/pipeline/passes/hiz_pass.h>

#include <context/context.hpp>
#include <graphics/render_view.h>

#include <bgfx/bgfx.h>

#include <cstdint>

namespace unravel
{
class drawn_model;
class mesh;
struct model_draw;

namespace shadow
{

/// What a pipeline run draws its casters from clusters with.
struct shadow_cluster_run
{
    /// Null draws none from clusters.
    cluster_store* store = nullptr;
    /// Takes what the graphics card counts of its draws, for as long as the run lasts; null for none.
    gpu_frame_counts* counts = nullptr;
    /// Builds the depth pyramid that hides clusters, in a texture of @ref targets. Both are there with a store.
    hiz_pass* pyramids = nullptr;
    gfx::render_view* targets = nullptr;
};

/// Where a map lies: the view-projection of offsets from @ref origin that it is drawn with.
struct shadow_map_place
{
    math::mat4 view_proj{1.0f};
    math::vec3 origin{0.0f};
};

/**
 * @brief How a map leaves out the clusters that are hidden from its light. Those behind what the map showed the last time are not
 *        drawn at first; then its depth so far tells which of them are hidden no more, and they are drawn over it.
 */
struct shadow_map_occlusion
{
    /// The map, a depth alone, and where it lay the last time it was drawn.
    hiz_pass::depth_source map;
    shadow_map_place last;
    /// Three views of its own: before that of the map's draws, after it, and one for the draws of what is hidden no more.
    bgfx::ViewId last_depth = 0;
    bgfx::ViewId drawn_depth = 0;
    bgfx::ViewId revealed = 0;
};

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
     * @brief Starts the maps of @p run. It draws none from clusters while the programs are loading: the rest is for one that
     *        is_running() alone.
     */
    void begin_run(const shadow_cluster_run& run);
    auto is_running() const -> bool
    {
        return run_.store != nullptr;
    }
    /// Whether a map can leave out hidden clusters (shadow_map_occlusion).
    auto can_test_occlusion() const -> bool;

    /// Whether the clusters of @p shape are ready to be drawn.
    auto is_ready(const mesh* shape) const -> bool;

    /// Whether @p draw, a cast of @p drawn at level of detail @p lod_index, is drawn from clusters (draws_from_clusters).
    auto takes(const drawn_model& drawn, const model_draw& draw, uint32_t lod_index) const -> bool;

    /// Keeps the clusters of @p shape, which a map holds that may not be drawn again this frame: drawing it again would read them
    /// from the disk.
    void keep(const mesh* shape);

    /**
     * @brief Dispatches in view @p view what draws the prepared batches of @p casters into the map that @p seen is of. Each
     *        batch gets its first draw.
     * @param occlusion Leaves out what is hidden; null for none.
     * @param may_fill The map holds the depth of clip space and nothing else: with many casters its small triangles are drawn without
     *        the rasterizer then, and submit_filled() puts them into the map.
     * @param data_program The program of draws that read the clusters' data, built where the store asks for them
     *        (cluster_store::draws_from_data).
     * @return What the draws read, for this view alone; null when the map sees none.
     */
    auto dispatch(bgfx::ViewId view,
                  const cluster_view& seen,
                  const shadow_batch_collector& casters,
                  const shadow_map_occlusion* occlusion,
                  bool may_fill,
                  gpu_program& data_program) -> const cluster_draw_buffers*;

    /// cluster_draw_writer::submit, from the run's clusters.
    void submit(bgfx::ViewId view,
                bgfx::ViewId revealed_view,
                bgfx::ProgramHandle program,
                const mesh& shape,
                const cluster_draw_buffers& buffers,
                uint32_t first_draw,
                uint32_t count) const
    {
        writer_.submit(view, revealed_view, program, shape, *run_.store, buffers, first_draw, count);
    }

    /// cluster_draw_writer::submit_filled.
    void submit_filled(bgfx::ViewId view,
                       bgfx::ViewId revealed_view,
                       uint64_t state,
                       uint32_t stencil,
                       const cluster_draw_buffers& buffers) const
    {
        writer_.submit_filled(view, revealed_view, state, stencil, buffers);
    }

    /// How many clusters the last dispatch() listed for the graphics card to pick from.
    auto get_listed_clusters() const -> uint32_t
    {
        return list_.get_cluster_count();
    }

    /// What the run let the graphics card draw, after its last map.
    auto get_stats() const -> const cluster_stats&
    {
        return stats_;
    }

private:
    /// Whether the draws of @p casters read the clusters' data: where the store asks for it, their materials can and
    /// @p data_program is ready.
    auto reads_data(const shadow_batch_collector& casters, gpu_program& data_program) const -> bool;
    /// Builds the pyramid of @p map, which lies at @p place, in view @p view. Without a texture where it cannot.
    auto build_pyramid(const hiz_pass::depth_source& map, const shadow_map_place& place, bgfx::ViewId view) const -> occlusion_pyramid;

    cluster_draw_writer writer_;
    /// Without a store while it is not running.
    shadow_cluster_run run_;
    cluster_draw_list list_;
    cluster_stats stats_;
};

} // namespace shadow
} // namespace unravel
