#pragma once

#include <engine/assets/asset_handle.h>
#include <engine/rendering/clusters/cluster_draw_list.h>
#include <engine/rendering/gpu_program.h>
#include <engine/rendering/occlusion_pyramid.h>
#include <engine/rendering/pipeline/passes/buffer_clear.h>
#include <engine/rendering/pipeline/passes/gpu_frame_counts.h>

#include <context/context.hpp>
#include <graphics/shader.h>

#include <bgfx/bgfx.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace unravel
{

/// The shader @p name of those that draw clusters.
auto get_cluster_shader(const char* name) -> asset_handle<gfx::shader>;

/// Adds what the draws of @p buffers drew of the clusters of @p list to @p counts, in view @p view, before anything writes the
/// buffers again.
void add_cluster_counts(gpu_frame_counts& counts,
                        bgfx::ViewId view,
                        gpu_count_source source,
                        const cluster_draw_buffers& buffers,
                        const cluster_draw_list& list);

/**
 * @brief Lets the graphics card pick the clusters that a view draws of a cluster_draw_list, and write the index buffer and
 *        the indirect draws that draw them.
 */
class cluster_draw_writer
{
public:
    cluster_draw_writer() = default;
    cluster_draw_writer(const cluster_draw_writer&) = delete;
    auto operator=(const cluster_draw_writer&) -> cluster_draw_writer& = delete;

    /// Loads the programs, those that test occlusion where the device runs them (render_feature::cluster_occlusion), and those of
    /// a dispatch() with fills for a writer that @p may_fill.
    void init(rtti::context& ctx, bool may_fill = false);
    /// Whether the programs can run this frame.
    auto begin() const -> bool;
    /// Whether those that test occlusion can too.
    auto can_test_occlusion() const -> bool;

    /**
     * @brief Dispatches in view @p view what draws the clusters of @p list, which is not empty, that its view sees and picks.
     *        Call begin() before.
     *
     * Only the triangles that a pixel may show are drawn (cs_cluster_triangles.eshader). Where they may find no room
     * (cluster_draw_list::get_most_coarsening) and do not, it counts what each error allowance would draw, takes the least that fits
     * and picks the clusters again with it.
     *
     * The draws may follow in the same view, whose dispatches run first, or in a later one.
     * @param store Holds the clusters and the buffers.
     * @param phase The buffers to write (cluster_store::get_draw_buffers): the draws of what was written into them before have
     *        to be in an earlier view.
     * @param occlusion Hides nothing unless can_test_occlusion().
     * @param fills The small triangles of the draws that allow it (cluster_draw_traits::may_fill) are not among the draws, once the
     *        programs are there (cluster_draw_buffers::is_filled): submit_filled() puts them into the target. Only for a target that
     *        holds the depth of clip space, standard, and nothing else.
     */
    auto dispatch(bgfx::ViewId view,
                  const cluster_draw_list& list,
                  cluster_store& store,
                  size_t phase,
                  const occlusion_input& occlusion = {},
                  bool fills = false) -> const cluster_draw_buffers&;

    /**
     * @brief The second pass of the last dispatch(), which gave @p buffers with one for @p list: draws the clusters it put aside
     *        that @p pyramid, of what this frame drew so far, does not hide. A null one hides none.
     * @param view One after that pyramid's, and before the one its draws are in.
     */
    void dispatch_revealed(bgfx::ViewId view,
                           const cluster_draw_list& list,
                           const cluster_store& store,
                           const cluster_draw_buffers& buffers,
                           const occlusion_pyramid* pyramid);

    /// Submits draw @p draw, which is of @p shape, with the state set and a "clustered" variant of the program: its vertex shader
    /// reads the instances, the clusters in @p store and the vertices of the mesh itself (clusters/cluster_vertex.sh). The indices of
    /// the mesh are not read, so a mesh drawn from clusters everywhere lets paging drop them. That of a second pass, if it has one,
    /// goes into @p revealed_view: the same one, a later one, or UINT16_MAX to leave it out.
    void submit(bgfx::ViewId view,
                bgfx::ViewId revealed_view,
                bgfx::ProgramHandle program,
                const mesh& shape,
                const cluster_store& store,
                const cluster_draw_buffers& buffers,
                uint32_t draw) const;

    /// Submits what puts the triangles that a dispatch drew itself into the target, if it drew any: a quad over the whole rectangle
    /// of @p view, with the state and the stencil of the draws. @p revealed_view is that of submit(): what a second pass drew lies
    /// among the first's, so it takes them all.
    void submit_filled(bgfx::ViewId view,
                       bgfx::ViewId revealed_view,
                       uint64_t state,
                       uint32_t stencil,
                       const cluster_draw_buffers& buffers) const;

private:
    struct cluster_programs : uniforms_cache
    {
        void cache_uniforms();

        gfx::program::uniform_ptr u_cluster_view;
        gfx::program::uniform_ptr u_cluster_pass;
        gfx::program::uniform_ptr u_cluster_raster;
        occlusion_uniforms occlusion;
        std::unique_ptr<gpu_program> chunks;
        std::unique_ptr<gpu_program> listed;
        std::unique_ptr<gpu_program> cull;
        std::unique_ptr<gpu_program> count;
        std::unique_ptr<gpu_program> picked;
        std::unique_ptr<gpu_program> triangles;
        /// Null for a writer that may not fill.
        std::unique_ptr<gpu_program> triangles_fill;
        std::unique_ptr<gpu_program> filled;
        std::unique_ptr<gpu_program> room;
        std::unique_ptr<gpu_program> coarsen;
        /// cs_cluster_occlusion.eshader, null where the device cannot run it.
        std::unique_ptr<gpu_program> chunks_occlusion;
        std::unique_ptr<gpu_program> cull_occlusion;
        std::unique_ptr<gpu_program> count_occlusion;
        std::unique_ptr<gpu_program> cull_revealed;
        std::unique_ptr<gpu_program> draw_args;
        std::unique_ptr<gpu_program> indices;
    };

    /// Buffers of rows the CPU writes anew each time: one for each time in a frame, as an update holds for the whole frame.
    struct cpu_rows
    {
        cpu_rows() = default;
        ~cpu_rows();
        cpu_rows(const cpu_rows&) = delete;
        auto operator=(const cpu_rows&) -> cpu_rows& = delete;

        struct buffer
        {
            bgfx::DynamicVertexBufferHandle handle{bgfx::kInvalidHandle};
            uint32_t capacity = 0;
        };

        /// Returns the buffer that holds @p row_count rows for this frame, which @p write(rows) fills in.
        template<typename Write>
        auto upload(uint32_t row_count, Write&& write) -> bgfx::DynamicVertexBufferHandle;

        std::vector<buffer> buffers;
        size_t used = 0;
        uint32_t frame = 0;
    };

    /// What the dispatches of a pass share.
    struct pass_context
    {
        bgfx::ViewId view = 0;
        const cluster_draw_list& list;
        const cluster_store& store;
        const cluster_draw_buffers& buffers;
        /// The ranges of the list. Only the first pass reads them.
        bgfx::DynamicVertexBufferHandle ranges = BGFX_INVALID_HANDLE;
        /// Null where nothing is hidden.
        const occlusion_pyramid* pyramid = nullptr;
        /// Whether it is the second one.
        bool is_revealed = false;

        /// The second one always does: it goes through what the first put aside.
        auto tests_occlusion() const -> bool
        {
            return is_revealed || pyramid != nullptr;
        }
    };

    /// Whether the programs that fill can run this frame.
    auto can_fill() const -> bool;
    /// Tells a program what it works for: u_cluster_pass of clusters/clusters.sh.
    void set_pass(const pass_context& pass) const;
    /// Sets what every program that includes cluster_tests.sh reads.
    void bind_tests(const pass_context& pass) const;
    /// Dispatches what lists the chunks of the ranges that the view may draw something of, or with @p lists_again of all ranges and
    /// for all error allowances where the first pass picks again, then what writes the dispatch with a group for each.
    void dispatch_chunks(const pass_context& pass, bool lists_again) const;
    /// Dispatches @p program, one that cluster_cull.sh makes, by dispatch @p listed of cluster_draw_buffers::dispatch_args.
    void dispatch_cull(const pass_context& pass, const gpu_program& program, uint32_t listed) const;
    /// Dispatches what picks the clusters of a pass, by dispatch @p listed, and finds their triangles that show, by @p picked, which
    /// it writes in between.
    void dispatch_pick(const pass_context& pass, uint32_t listed, uint32_t picked) const;
    /// The program that picks the clusters of a pass.
    auto get_cull(const pass_context& pass) const -> const gpu_program&;
    /// The dispatch in cluster_draw_buffers::dispatch_args with a group for each cluster that a pass picked.
    static auto get_picked_dispatch(const pass_context& pass) -> uint32_t;
    /// Dispatches @p program, a variant of cs_cluster_dispatches.eshader, which writes the dispatches of what comes next.
    void dispatch_args(const pass_context& pass, const gpu_program& program) const;
    /// Dispatches what finds the triangles that show of them.
    void dispatch_triangles(const pass_context& pass, uint32_t picked_dispatch) const;
    /// Dispatches what picks the clusters of the first pass again, with a larger error allowance, where they have no room.
    void dispatch_again(const pass_context& pass) const;
    /// Dispatches what writes the draws and the indices of the clusters that a pass picked.
    void dispatch_draws(const pass_context& pass) const;

    cluster_programs programs_;
    buffer_clear counter_clear_;
    cpu_rows instance_rows_;
    cpu_rows range_rows_;
};

} // namespace unravel
