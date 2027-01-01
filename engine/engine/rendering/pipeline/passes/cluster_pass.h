#pragma once

#include <engine/rendering/batch_collector.h>
#include <engine/rendering/clusters/cluster_draw_list.h>
#include <engine/rendering/clusters/cluster_stats.h>
#include <engine/rendering/gpu_program.h>
#include <engine/rendering/pipeline/passes/cluster_draw_writer.h>

#include <context/context.hpp>
#include <graphics/render_view.h>

#include <bgfx/bgfx.h>

#include <memory>
#include <string>
#include <vector>

namespace unravel
{
class camera;
class drawn_model;
struct model_draw;
namespace rendering
{
struct culling_view;
}

/**
 * @brief Draws the large rigid meshes of a camera's G-buffer from clusters (cluster_mesh), which the graphics card culls and
 *        picks the level of detail of one by one, in place of one level of detail a mesh.
 *
 * The CPU batches the draws as it does others and lists the ranges of clusters the view may see. Compute shaders pick the
 * clusters and write their triangles into an index buffer, in terms of the vertices of the mesh's own vertex buffer. So each
 * batch is drawn with the instanced programs and the instance data of any other batch, through indirect draws, one an
 * instance; the velocity pass draws the same.
 *
 * Clusters hidden behind what the camera saw last frame are put aside, tested again once the phase is drawn, and drawn after it
 * where nothing hides them any more.
 *
 * Each phase of the G-buffer has draws of its own. A run calls begin_run(), then for each phase begin_phase() before it
 * makes the view that draws the phase, add() for what takes() says, dispatch_phase(), submit() for each batch, and
 * dispatch_revealed() where a second pass follows; end_run() at its end.
 */
class cluster_pass
{
public:
    /// What the debug view colors by. MIRROR of CLUSTER_VIEW_* in clusters/fs_cluster.eshader.
    enum class debug_view : uint8_t
    {
        triangles,
        clusters,
        levels,
    };

    cluster_pass() = default;
    ~cluster_pass();
    cluster_pass(const cluster_pass&) = delete;
    auto operator=(const cluster_pass&) -> cluster_pass& = delete;

    /// Loads the programs.
    void init(rtti::context& ctx);

    /**
     * @brief Starts a run that draws for @p cam what @p culling sees, at @p size, from the clusters in @p store. While the
     *        programs are loading it does not start (is_running), and draws nothing from clusters.
     * @param allowed_pixels The largest error in pixels that counts as not showing.
     */
    void begin_run(cluster_store& store,
                   const camera& cam,
                   const rendering::culling_view& culling,
                   const usize32_t& size,
                   float allowed_pixels);
    /// Whether a run draws from clusters: from begin_run() to end_run().
    auto is_running() const -> bool
    {
        return store_ != nullptr;
    }
    /// Whether the phases of the run can test what is hidden (render_feature::cluster_occlusion).
    auto can_test_occlusion() const -> bool
    {
        return writer_.can_test_occlusion();
    }
    /// Makes the view of the next phase's dispatches.
    void begin_phase();
    /// Whether @p draw, one of @p drawn, is drawn from clusters (draws_from_clusters).
    auto takes(const drawn_model& drawn, const model_draw& draw, uint32_t finest_lod) -> bool;
    /// Adds a draw that it takes to the phase. False when the mesh was reloaded without the submesh.
    auto add(const drawn_model& drawn, const model_draw& draw, const batch_instance& instance) -> bool;
    /// Dispatches what picks the phase's clusters, without what @p occlusion hides when can_test_occlusion(), and writes their
    /// draws. With @p may_read_data they read the clusters' data if the phase's meshes and materials can: that is wanted
    /// (cluster_store::draws_from_data) and the programs that do are ready.
    void dispatch_phase(const occlusion_input& occlusion, bool may_read_data);
    /// Whether the draws of phase @p phase read the clusters' data: they take the programs that do, and instances that carry their
    /// draw (number_cluster_draw).
    auto draws_from_data(size_t phase) const -> bool
    {
        return phases_[phase]->buffers != nullptr && phases_[phase]->buffers->draws_from_data;
    }
    /// Whether the phases of the run so far draw anything from clusters.
    auto has_draws() const -> bool;
    /// Dispatches the second pass of the phase, against @p pyramid (cluster_draw_writer::dispatch_revealed).
    void dispatch_revealed(bgfx::ViewId view, const occlusion_pyramid* pyramid);
    /// Lets go of what the run drew.
    void end_run();

    /// The number of phases of the run.
    auto get_phase_count() const -> size_t
    {
        return phase_count_;
    }
    /// The batches of a phase, prepared, after its dispatch_phase(): the instances that move come first in each. None when the
    /// phase drew nothing.
    auto get_batches(size_t phase) const -> const batch_collector&
    {
        return phases_[phase]->batches;
    }

    /// Submits the draws of the first @p count instances of @p batch of phase @p phase, with the state and the buffer of those
    /// instances set; those of its second pass, if it has one, into @p revealed_view.
    void submit(bgfx::ViewId view,
                bgfx::ViewId revealed_view,
                bgfx::ProgramHandle program,
                size_t phase,
                const batch_group& batch,
                uint32_t count) const;

    /// What this run lets the graphics card draw, after its last phase.
    auto count_run() -> const cluster_stats&;
    /// Adds what the graphics card drew of it to @p counts, in view @p view, one after the last phase's.
    void add_counts(gpu_frame_counts& counts, bgfx::ViewId view) const;

    /// Draws the clusters of this run again over @p output in the colors of @p view.
    /// @return What the view has to say about it, empty when that is nothing.
    auto draw_debug(gfx::render_view& rview, const camera& cam, const usize32_t& size, const gfx::frame_buffer::ptr& output, debug_view view)
        -> std::string;
    /// Whether the runs keep what draw_debug() needs, which costs them time and memory.
    void set_debug_view_wanted(bool is_wanted);

private:
    struct cluster_programs : uniforms_cache
    {
        void cache_uniforms();

        gfx::program::uniform_ptr u_cluster_debug;
        gfx::program::uniform_ptr s_cluster_colors;
        /// Those of the debug views, null while none is wanted.
        std::unique_ptr<gpu_program> debug_draw;
        std::unique_ptr<gpu_program> debug;
    };

    /// What a phase of the run draws.
    struct phase_draws
    {
        bgfx::ViewId view = 0;
        batch_collector batches;
        cluster_draw_list list;
        /// What the graphics card writes, in the store of the run; null when the phase draws nothing.
        const cluster_draw_buffers* buffers = nullptr;
    };

    /// Lists the draws of the phase's batches. False when there are none.
    auto list_draws(phase_draws& phase) const -> bool;
    /// Draws @p batch into @p view in the colors of @p shows, by the draws that begin at @p pass_draw: 0 for those of the first
    /// pass, the count of a pass for those of the second.
    void draw_debug_batch(bgfx::ViewId view, const phase_draws& phase, const batch_group& batch, uint32_t pass_draw, debug_view shows) const;

    cluster_programs programs_;
    cluster_draw_writer writer_;
    /// Null between the runs.
    cluster_store* store_ = nullptr;
    cluster_view view_;
    /// Kept across runs with what they allocated; the first phase_count_ are the run's.
    std::vector<std::unique_ptr<phase_draws>> phases_;
    size_t phase_count_ = 0;
    bool is_debug_view_wanted_ = false;
    cluster_stats stats_;
};

} // namespace unravel
