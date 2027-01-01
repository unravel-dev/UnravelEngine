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

/// Whether draws of @p shape with @p mat can read the clusters' data (cluster_store::draws_from_data): the vertices are those of
/// gfx::mesh_vertex, and the material's graph leaves them to the renderer's shaders and its textures leave the stages that submit()
/// binds. Null is a material of the renderer.
auto can_read_cluster_data(const mesh& shape, const material* mat) -> bool;

/// Writes draw @p draw of a pass into the free slot of the matrix of its instance, where cluster_vertex.sh reads it.
template<typename InstanceData>
void number_cluster_draw(InstanceData& instance, uint32_t draw)
{
    instance.world_matrix[0][3] = float(draw);
}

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
    /// Whether it writes which cluster each triangle is of too (cluster_draw_buffers::triangles).
    void set_writes_triangles(bool writes_triangles);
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
     * @param fills The small triangles of the draws that allow it (cluster_instance::may_fill) are not among the draws, once the
     *        programs are there (cluster_draw_buffers::is_filled): submit_filled() puts them into the target. Only for a target that
     *        holds the depth of clip space, standard, and nothing else.
     * @param reads_data The draws may read the clusters' data (cluster_draw_buffers::draws_from_data): their programs are ready and
     *        their meshes and materials can (can_read_cluster_data). They do once the programs here can, unless it writes the triangles.
     */
    auto dispatch(bgfx::ViewId view,
                  const cluster_draw_list& list,
                  cluster_store& store,
                  size_t phase,
                  const occlusion_input& occlusion = {},
                  bool fills = false,
                  bool reads_data = false) -> const cluster_draw_buffers&;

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

    /// Submits @p count draws of @p shape from @p first_draw on, with the state and their instances set. It binds the vertices
    /// alone: the indices of the mesh are not read, so a mesh drawn from clusters everywhere lets paging drop them. Those of a
    /// second pass, if it has one, go into @p revealed_view: the same one, a later one, or UINT16_MAX to leave them out.
    /// Draws from the clusters in @p store (cluster_draw_buffers::draws_from_data) take a "cluster_data" variant of the program,
    /// and every instance carries its draw (number_cluster_draw).
    void submit(bgfx::ViewId view,
                bgfx::ViewId revealed_view,
                bgfx::ProgramHandle program,
                const mesh& shape,
                const cluster_store& store,
                const cluster_draw_buffers& buffers,
                uint32_t first_draw,
                uint32_t count) const;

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
        /// Those of draws that read the clusters' data, built when the first do.
        std::unique_ptr<gpu_program> draw_args_data;
        std::unique_ptr<gpu_program> indices_data;
        /// Null while it does not write the triangles.
        std::unique_ptr<gpu_program> indices_triangles;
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

        void upload(const void* rows, uint32_t row_count);
        void bind(uint8_t stage) const;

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

    /// Whether the programs of draws that read the clusters' data can run this frame. Builds them the first time.
    auto can_read_data() const -> bool;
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
    bool writes_triangles_ = false;
};

} // namespace unravel
