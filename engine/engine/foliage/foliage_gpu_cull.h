#pragma once
#include <engine/engine_export.h>

#include <engine/foliage/foliage_culling.h>
#include <engine/rendering/gpu_program.h>
#include <engine/rendering/pipeline/passes/buffer_clear.h>

#include <context/context.hpp>

#include <bgfx/bgfx.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace unravel
{

struct foliage_view_draw;

/// Asks the GPU-culled views of the next frames to count the plants they draw, for the statistics. A count comes back
/// from the GPU through a readback, which makes it wait, so views count only while something shows the statistics.
ENGINE_EXPORT void request_foliage_gpu_counts();

/// Whether the views of this frame count their plants (request_foliage_gpu_counts).
ENGINE_EXPORT auto are_foliage_gpu_counts_requested() -> bool;

/**
 * @class foliage_gpu_culler
 * @brief The GPU path of foliage culling (render_feature::gpu_foliage_culling): for a planned view, clears the runs'
 * counters, runs the cull kernel over the visible cells' plants (foliage/cs_foliage_cull.eshader) and turns the counts
 * into indirect draws (cs_foliage_draw_args.eshader), all in the view that draws them, where bgfx runs them before its
 * draws in the order given. The draws then read their run's records as instance data. Each use in a frame gets
 * buffers of its own: bgfx applies a frame's CPU updates of a buffer before any view runs, so two uses of one buffer
 * would both read the last.
 */
class ENGINE_EXPORT foliage_gpu_culler
{
public:
    /// The buffers of one use: the tables the CPU writes each frame, the counters and records the kernels write, the
    /// draws' arguments, and the count of the plants drawn.
    struct buffers
    {
        buffers() = default;
        ~buffers();
        buffers(const buffers&) = delete;
        auto operator=(const buffers&) -> buffers& = delete;

        bgfx::DynamicIndexBufferHandle chunks = BGFX_INVALID_HANDLE;
        bgfx::DynamicIndexBufferHandle types = BGFX_INVALID_HANDLE;
        bgfx::DynamicIndexBufferHandle runs = BGFX_INVALID_HANDLE;
        bgfx::DynamicIndexBufferHandle draws = BGFX_INVALID_HANDLE;
        bgfx::DynamicIndexBufferHandle counters = BGFX_INVALID_HANDLE;
        bgfx::DynamicVertexBufferHandle records = BGFX_INVALID_HANDLE;
        bgfx::IndirectBufferHandle args = BGFX_INVALID_HANDLE;
        /// The plants the draws drew, a byte a channel of its one texel (read_drawn).
        bgfx::TextureHandle drawn = BGFX_INVALID_HANDLE;
        /// Capacities in uints, records and draws.
        uint32_t chunk_capacity = 0;
        uint32_t type_capacity = 0;
        uint32_t run_capacity = 0;
        uint32_t draw_capacity = 0;
        uint32_t counter_capacity = 0;
        uint32_t record_capacity = 0;
        uint32_t args_capacity = 0;
    };

    /// What a cull tests against: the camera that picks the levels, and the faces: the camera's frustum (or none) for
    /// a view, a light's faces with the camera's shadow level bias for shadows.
    struct cull_view
    {
        foliage_select_view camera;
        foliage_shadow_faces faces;
        bool is_shadow = false;
        /// Whether the use counts the plants it draws (request_foliage_gpu_counts).
        bool counts_drawn = false;
    };

    foliage_gpu_culler();
    ~foliage_gpu_culler();

    /// Loads the kernels where the device runs them; without them the CPU path culls.
    auto init(rtti::context& ctx) -> bool;
    /// Releases the kernels and every buffer.
    void release();

    /// Whether views can be culled on the GPU this frame: the feature is available and every kernel is built (which
    /// gpu_program::begin rebuilds after a shader reload).
    auto can_cull() const -> bool;

    /**
     * @brief Takes a set of buffers for one use this frame, fills it with @p plan and @p draws (make_foliage_gpu_draws)
     * and dispatches the clear, cull and draw-argument kernels into view @p view_id for @p draw seen from @p view.
     * @return The buffers the draws bind, or null when nothing was dispatched (no record or no draw).
     */
    auto dispatch(uint16_t view_id,
                  const foliage_view_draw& draw,
                  const foliage_gpu_cull_plan& plan,
                  const std::vector<foliage_cull_draw>& draws,
                  const cull_view& view) -> const buffers*;

    /**
     * @brief Reads back how many plants @p set's draws drew (counted once a draw, as the CPU path counts them) through
     * view @p view_id, which must run after the dispatch's view: @p on_landed gets the count a few frames later, from
     * gfx::frame. Nothing reads unless the dispatch counted (cull_view::counts_drawn).
     */
    static auto read_drawn(uint16_t view_id, const buffers& set, std::function<void(uint32_t)> on_landed) -> bool;

private:
    struct programs : uniforms_cache
    {
        void cache_uniforms();

        gfx::program::uniform_ptr u_foliage_cull_view;
        gfx::program::uniform_ptr u_foliage_cull_params;
        gfx::program::uniform_ptr u_foliage_cull_store;
        gfx::program::uniform_ptr u_foliage_cull_world;
        gfx::program::uniform_ptr u_foliage_cull_planes;
        gfx::program::uniform_ptr u_foliage_draw_args;
        std::unique_ptr<gpu_program> cull;
        std::unique_ptr<gpu_program> cull_shadow;
        std::unique_ptr<gpu_program> draw_args;
        std::unique_ptr<gpu_program> draw_total;
    };

    /// The next free set of buffers this frame.
    auto acquire() -> buffers&;
    /// Sizes @p set for @p plan and @p draws and writes their tables into it.
    void fill_buffers(buffers& set, const foliage_gpu_cull_plan& plan, const std::vector<foliage_cull_draw>& draws) const;
    /// The cull kernel over @p plan's chunks of @p draw's plants.
    void dispatch_cull(uint16_t view_id, const buffers& set, const foliage_view_draw& draw, const foliage_gpu_cull_plan& plan, const cull_view& view);
    /// The draw-argument kernel over @p draw_count draws, adding the plants drawn into the counter after the keys'.
    void dispatch_draw_args(uint16_t view_id, const buffers& set, uint32_t draw_count, uint32_t key_count);
    /// Writes the count of the plants drawn into set.drawn, for read_drawn.
    void dispatch_drawn_count(uint16_t view_id, const buffers& set, uint32_t key_count);

    programs programs_;
    buffer_clear clear_;
    bool is_supported_ = false;
    std::vector<std::unique_ptr<buffers>> pool_;
    /// Sets used this frame, the most a frame of the current window used, and the window's first frame.
    size_t pool_used_ = 0;
    size_t pool_peak_ = 0;
    uint32_t pool_frame_ = 0;
    uint32_t pool_window_start_ = 0;
};

} // namespace unravel
