#pragma once
#include <engine/engine_export.h>

#include <engine/foliage/foliage_culling.h>
#include <engine/rendering/gpu_program.h>
#include <engine/rendering/pipeline/passes/buffer_clear.h>

#include <context/context.hpp>
#include <graphics/texture.h>

#include <bgfx/bgfx.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace unravel
{

struct foliage_view_draw;

/// Adds the triangles a view's GPU-culled plants drew, as last read back, to this frame's total
/// (get_foliage_gpu_triangles).
ENGINE_EXPORT void add_foliage_gpu_triangles(uint32_t triangles);

/// The triangles the GPU-culled plants of the last frame's views drew, as read back while counts are requested: the
/// device's statistics count none for their indirect draws. Like those statistics, the last frame's, of every view.
ENGINE_EXPORT auto get_foliage_gpu_triangles() -> uint32_t;

/// What a GPU cull's draws drew (foliage_gpu_culler::read_drawn): the plants, counted once a draw as the CPU path counts
/// them, and the triangles they make.
struct foliage_gpu_drawn
{
    uint32_t plants = 0;
    uint32_t triangles = 0;
};

/**
 * @brief Where a GPU cull's counters, records and draw arguments lie in its buffers: the first pass's, then the second
 * pass's after them (cs_foliage_occlusion.eshader's revealed variant).
 *
 * Counters: one a key, the plants drawn and the triangles they make, then with occlusion one a key of the second pass and
 * the plants the first put aside. Records: the runs' (foliage_gpu_cull_plan::record_count), then as many for the second
 * pass, whose runs lie as the first's do. Arguments: one a draw, then one a draw of the second pass and the second pass's
 * dispatch.
 */
struct foliage_gpu_cull_layout
{
    uint32_t key_count = 0;
    uint32_t record_count = 0;
    uint32_t draw_count = 0;
    /// Whether the first pass puts the plants aside that the depth of the last frame hides.
    bool has_occlusion = false;
    /// Whether those wait for a second pass (foliage_gpu_culler::dispatch_revealed). Without it they stay hidden.
    bool has_second_pass = false;

    /// The counter the plants drawn by both passes add up in; the triangles they make add up in the next
    /// (cs_foliage_draw_args.eshader).
    constexpr auto get_drawn_counter() const -> uint32_t
    {
        return key_count;
    }
    /// The counter of the second pass's first key.
    constexpr auto get_revealed_counter_base() const -> uint32_t
    {
        return key_count + 2;
    }
    /// The counter of the plants the first pass put aside.
    constexpr auto get_hidden_counter() const -> uint32_t
    {
        return 2 * key_count + 2;
    }
    constexpr auto get_counter_count() const -> uint32_t
    {
        return has_occlusion ? 2 * key_count + 3 : key_count + 2;
    }
    /// The second pass's first record.
    constexpr auto get_revealed_record_base() const -> uint32_t
    {
        return record_count;
    }
    constexpr auto get_record_capacity() const -> uint32_t
    {
        return has_second_pass ? 2 * record_count : record_count;
    }
    /// The argument of the second pass's first draw.
    constexpr auto get_revealed_draw_base() const -> uint32_t
    {
        return draw_count;
    }
    /// The argument of the second pass's dispatch, after the draws'.
    constexpr auto get_reveal_dispatch() const -> uint32_t
    {
        return 2 * draw_count;
    }
    constexpr auto get_args_capacity() const -> uint32_t
    {
        return has_second_pass ? 2 * draw_count + 1 : draw_count;
    }
};

/// The farthest-depth pyramid a camera's cull tests its plants against (hiz_pass with run_params::farthest), and how
/// the depth it was built from was drawn.
struct foliage_occlusion
{
    gfx::texture::ptr pyramid;
    /// The view-projection of offsets from @ref eye the depth was drawn with.
    math::mat4 view_proj{1.0f};
    math::vec3 eye{0.0f};
    /// The render frame it was drawn in.
    uint64_t frame = 0;
};

/**
 * @class foliage_gpu_culler
 * @brief The GPU path of foliage culling (render_feature::gpu_foliage_culling): for a planned view, clears the runs'
 * counters, runs the cull kernel over the visible cells' plants (foliage/cs_foliage_cull.eshader, or
 * cs_foliage_occlusion.eshader for a camera that tests occlusion) and turns the counts
 * into indirect draws (cs_foliage_draw_args.eshader), all in the view that draws them, where bgfx runs them before its
 * draws in the order given. The draws then read their run's records as instance data. Each use in a frame gets
 * buffers of its own: bgfx applies a frame's CPU updates of a buffer before any view runs, so two uses of one buffer
 * would both read the last.
 *
 * A camera's cull can test occlusion (render_feature::foliage_occlusion): the first pass tests against the pyramid of
 * the view's last frame and puts the plants it hides aside. Where a second pass follows, dispatch_revealed tests those,
 * once the view's opaque surfaces are drawn, against the pyramid of this frame's depth and turns the ones it does not
 * hide into the arguments of the second pass's draws, the twins the first pass's draws submitted into a later view
 * (foliage_indirect_call).
 */
class ENGINE_EXPORT foliage_gpu_culler
{
public:
    /// The buffers of one use: the tables the CPU writes each frame, the counters and records the kernels write, the
    /// draws' arguments, and the counts of what they drew.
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
        /// The plants the first pass put aside, by index (occlusion).
        bgfx::DynamicIndexBufferHandle hidden = BGFX_INVALID_HANDLE;
        /// What the draws drew (read_drawn), a byte a channel of its two texels: the plants, then the triangles.
        bgfx::TextureHandle drawn = BGFX_INVALID_HANDLE;
        /// Capacities in uints, records and draws.
        uint32_t chunk_capacity = 0;
        uint32_t type_capacity = 0;
        uint32_t run_capacity = 0;
        uint32_t draw_capacity = 0;
        uint32_t counter_capacity = 0;
        uint32_t record_capacity = 0;
        uint32_t args_capacity = 0;
        uint32_t hidden_capacity = 0;
        /// Where this use's passes lie in the buffers.
        foliage_gpu_cull_layout layout;
    };

    /// What a cull tests against: the camera that picks the levels, and the faces: the camera's frustum (or none) for
    /// a view, a light's faces with the camera's shadow level bias for shadows.
    struct cull_view
    {
        foliage_select_view camera;
        foliage_shadow_faces faces;
        bool is_shadow = false;
        /// Whether the use counts the plants it draws (rendering::pipeline_stats::request_view_counts).
        bool counts_drawn = false;
        /// The pyramid of the view's last frame a camera's first pass tests against, or null for none.
        const foliage_occlusion* occlusion = nullptr;
        /// Whether a second pass (dispatch_revealed) can follow a first that tests occlusion.
        bool has_second_pass = false;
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

    /// Whether a camera's cull can test occlusion this frame (render_feature::foliage_occlusion), its kernels built.
    auto can_test_occlusion() const -> bool;

    /**
     * @brief Takes a set of buffers for one use this frame, fills it with @p plan and @p draws (make_foliage_gpu_draws)
     * and dispatches the clear, cull and draw-argument kernels into view @p view_id for @p draw seen from @p view. With
     * @p view's occlusion (and can_test_occlusion), the cull puts the plants it hides aside, for a second pass where one
     * follows (foliage_gpu_cull_layout::has_second_pass).
     * @return The buffers the draws bind, or null when nothing was dispatched (no record or no draw).
     */
    auto dispatch(uint16_t view_id,
                  const foliage_view_draw& draw,
                  const foliage_gpu_cull_plan& plan,
                  const std::vector<foliage_cull_draw>& draws,
                  const cull_view& view) -> const buffers*;

    /**
     * @brief The second pass of a cull whose layout has one: tests the plants its first pass put aside against
     * @p occlusion, this frame's pyramid (null: none was built, and every plant put aside is drawn), and writes the
     * arguments of the second pass's draws, into view @p view_id, which must run after the pyramid is built and before
     * those draws. @p draw, @p plan and @p view are what @p set was dispatched with. Until it runs, the second
     * pass's draws draw nothing, so it must run for every such set in the frame of its first pass.
     */
    void dispatch_revealed(uint16_t view_id,
                           const buffers& set,
                           const foliage_view_draw& draw,
                           const foliage_gpu_cull_plan& plan,
                           const cull_view& view,
                           const foliage_occlusion* occlusion);

    /**
     * @brief Reads back what @p set's draws drew through view @p view_id, which must run after the dispatch's view:
     * @p on_landed gets the counts a few frames later, from gfx::frame. Nothing reads unless the dispatch counted
     * (cull_view::counts_drawn).
     */
    static auto read_drawn(uint16_t view_id, const buffers& set, std::function<void(const foliage_gpu_drawn&)> on_landed) -> bool;

private:
    struct programs : uniforms_cache
    {
        void cache_uniforms();

        gfx::program::uniform_ptr u_foliage_cull_view;
        gfx::program::uniform_ptr u_foliage_cull_params;
        gfx::program::uniform_ptr u_foliage_cull_store;
        gfx::program::uniform_ptr u_foliage_cull_nesting;
        gfx::program::uniform_ptr u_foliage_cull_world;
        gfx::program::uniform_ptr u_foliage_cull_planes;
        gfx::program::uniform_ptr u_foliage_cull_interaction;
        gfx::program::uniform_ptr u_foliage_cull_stamps;
        gfx::program::uniform_ptr u_foliage_cull_pass;
        gfx::program::uniform_ptr u_foliage_cull_occlusion;
        gfx::program::uniform_ptr u_foliage_cull_occlusion_eye;
        gfx::program::uniform_ptr u_foliage_cull_occlusion_view_proj;
        gfx::program::uniform_ptr s_foliage_occlusion;
        gfx::program::uniform_ptr u_foliage_draw_args;
        gfx::program::uniform_ptr u_foliage_draw_reveal;
        std::unique_ptr<gpu_program> cull;
        std::unique_ptr<gpu_program> cull_shadow;
        std::unique_ptr<gpu_program> cull_occlusion;
        std::unique_ptr<gpu_program> cull_revealed;
        std::unique_ptr<gpu_program> draw_args;
        std::unique_ptr<gpu_program> draw_args_reveal;
        std::unique_ptr<gpu_program> draw_total;
    };

    /// The next free set of buffers this frame.
    auto acquire() -> buffers&;
    /// Sizes @p set for its layout and @p plan and writes the tables of @p plan and @p draws into it.
    void fill_buffers(buffers& set, const foliage_gpu_cull_plan& plan, const std::vector<foliage_cull_draw>& draws) const;
    /// Binds @p set's buffers and sets the uniforms the cull kernel's variants share, for @p draw's plants of @p plan.
    void bind_cull(const buffers& set, const foliage_view_draw& draw, const foliage_gpu_cull_plan& plan, const cull_view& view) const;
    /// Sets the stamps of @p interaction (null: none) the kernel bends the plants by (foliage_cull_bend).
    void bind_interaction(const foliage_interaction* interaction) const;
    /// Binds the plants put aside, the pyramid of @p occlusion (null: one that hides nothing) and the uniforms of a pass
    /// whose counters start at @p counter_base and records at @p record_base.
    void bind_occlusion(const buffers& set, const foliage_occlusion* occlusion, uint32_t counter_base, uint32_t record_base) const;
    /// The cull kernel over @p plan's chunks of @p draw's plants: the first pass when @p set's layout has occlusion.
    void dispatch_cull(uint16_t view_id, const buffers& set, const foliage_view_draw& draw, const foliage_gpu_cull_plan& plan, const cull_view& view);
    /// The draw-argument kernel over the draws of the pass whose counters start at @p counter_base and arguments at
    /// @p draw_base, adding the plants drawn and their triangles into set's drawn counters; the first of two passes also
    /// writes the second's dispatch and empties the second's draws until it runs.
    void dispatch_draw_args(uint16_t view_id, const buffers& set, uint32_t counter_base, uint32_t draw_base);
    /// Writes the counts of what the draws drew into set.drawn, for read_drawn.
    void dispatch_drawn_count(uint16_t view_id, const buffers& set);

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
