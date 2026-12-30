#pragma once

#include <engine/rendering/clusters/cluster_scene.h>
#include <engine/rendering/gpu_program.h>
#include <engine/rendering/pipeline/passes/buffer_clear.h>
#include <engine/rendering/pipeline/passes/shader_print.h>

#include <context/context.hpp>
#include <graphics/render_view.h>
#include <hpp/span.hpp>

#include <bgfx/bgfx.h>

#include <memory>
#include <string>

namespace unravel
{
class camera;
namespace rendering
{
struct culling_view;
struct visibility_data;
}

/**
 * @brief Draws the opaque models of a view from the clusters of their meshes (cluster_mesh), which the graphics card culls
 *        and picks the level of detail of, for the cluster debug views.
 *
 * The CPU lists the chunks of clusters a view may see. A compute shader picks the clusters it draws, and one indirect draw
 * writes which triangle each pixel shows, into an image and a depth of its own: the scene's image does not change.
 *
 * It holds the clusters of every mesh it drew lately, so its owner makes it when a cluster view is selected and lets go of it
 * when none is any more.
 */
class cluster_pass
{
public:
    /// What the debug view colors by. MIRROR of CLUSTER_VIEW_* in clusters/fs_cluster_debug.eshader.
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

    /// Loads the programs and makes the buffers. Only for a device that runs render_feature::cluster_views.
    void init(rtti::context& ctx);

    /**
     * @brief Draws the clusters of @p models, the visible set of @p culling, for @p cam into targets of @p size.
     * @param allowed_pixels The largest error in pixels that counts as not showing.
     */
    void run(gfx::render_view& rview,
             const camera& cam,
             const rendering::culling_view& culling,
             hpp::span<const rendering::visibility_data> models,
             const usize32_t& size,
             float allowed_pixels);

    /// Draws what the last run() of this frame drew over @p output, and its counts into @p print, which has begun.
    /// @return What the view has to say about it, empty when that is nothing.
    auto draw_debug(gfx::render_view& rview, const gfx::frame_buffer::ptr& output, debug_view view, shader_print& print) -> std::string;

private:
    struct cluster_programs : uniforms_cache
    {
        void cache_uniforms();

        gfx::program::uniform_ptr u_cluster_view;
        gfx::program::uniform_ptr u_cluster_debug;
        gfx::program::uniform_ptr u_cluster_stats;
        gfx::program::uniform_ptr s_cluster_ids;
        std::unique_ptr<gpu_program> cull;
        std::unique_ptr<gpu_program> draw_args;
        std::unique_ptr<gpu_program> draw;
        std::unique_ptr<gpu_program> debug;
        std::unique_ptr<gpu_program> stats;
    };

    auto begin_programs() const -> bool;
    void cull(const cluster_view& view);
    void draw(gfx::render_view& rview, const camera& cam, const usize32_t& size);
    /// Prints what was tested and drawn over an image of @p size.
    void print_counts(shader_print& print, const usize32_t& size);

    cluster_programs programs_;
    buffer_clear counter_clear_;
    cluster_scene scene_;
    /// The clusters drawn and their triangles.
    bgfx::DynamicIndexBufferHandle counters_{bgfx::kInvalidHandle};
    /// A row a drawn cluster.
    bgfx::DynamicVertexBufferHandle drawn_{bgfx::kInvalidHandle};
    bgfx::IndirectBufferHandle args_{bgfx::kInvalidHandle};
};

} // namespace unravel
