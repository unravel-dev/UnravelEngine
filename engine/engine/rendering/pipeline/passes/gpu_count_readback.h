#pragma once
#include <engine/engine_export.h>

#include <engine/rendering/gpu_program.h>

#include <context/context.hpp>

#include <bgfx/bgfx.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <utility>

namespace unravel
{

/**
 * @brief Brings two counts the GPU made back to the CPU, a few frames late, for the statistics of indirect draws.
 *
 * bgfx reads back textures alone, so a dispatch copies the counts from their buffer into an image of two texels, a byte a
 * channel (cs_copy_counts.eshader). Every readback drains the GPU on desktop backends: read only while something shows the
 * counts (pipeline_stats::are_view_counts_requested).
 */
class gpu_count_readback
{
public:
    void init(rtti::context& ctx);
    /// Releases the program; an owner that outlives the renderer calls it before the renderer shuts down.
    void release();

    /// Whether counts can be copied this frame.
    auto begin() const -> bool;

    /// An image for two counts; its owner destroys it.
    static auto make_image() -> bgfx::TextureHandle;

    /// Copies the uints @p first and @p first + 1 of @p counters into @p image in view @p view_id, after the dispatches that
    /// count. Call begin() first.
    void copy(uint16_t view_id, bgfx::DynamicIndexBufferHandle counters, uint32_t first, bgfx::TextureHandle image) const;

    /// Reads @p image back in view @p view_id, one after the copy's: @p on_landed gets the two counts a few frames later.
    /// Returns false when there is nothing to read.
    static auto read(uint16_t view_id, bgfx::TextureHandle image, std::function<void(uint32_t, uint32_t)> on_landed) -> bool;

private:
    struct copy_program : uniforms_cache
    {
        void cache_uniforms();

        gfx::program::uniform_ptr u_copy_counts;
        std::unique_ptr<gpu_program> program;
    };

    copy_program program_;
};

/**
 * @brief Sums the counts of several images of a frame (gpu_count_readback) into a @p Counts, which holds from the frame the
 *        last of them lands in on.
 *
 * One frame is read at a time: begin() the next one only while is_reading() is false.
 */
template<typename Counts>
class gpu_count_sample
{
public:
    auto is_reading() const -> bool
    {
        return state_->pending > 0;
    }
    /// The sum of the last frame that landed whole.
    auto get_last() const -> const Counts&
    {
        return state_->last;
    }

    void begin()
    {
        state_->total = {};
    }
    /// Reads @p image back as gpu_count_readback::read does; @p add adds its two counts to the frame's sum.
    void read(uint16_t view_id, bgfx::TextureHandle image, std::function<void(Counts&, uint32_t, uint32_t)> add)
    {
        const bool is_read = gpu_count_readback::read(view_id,
                                                      image,
                                                      [state = state_, add = std::move(add)](uint32_t first, uint32_t second)
                                                      {
                                                          add(state->total, first, second);
                                                          if(--state->pending == 0)
                                                          {
                                                              state->last = state->total;
                                                          }
                                                      });
        state_->pending += is_read ? 1u : 0u;
    }

private:
    struct state
    {
        uint32_t pending = 0;
        Counts total;
        Counts last;
    };
    /// Shared with the readbacks in flight, which may land after the owner is gone.
    std::shared_ptr<state> state_ = std::make_shared<state>();
};

/// Adds triangles that a view's indirect draws drew, as last read back, to this frame's total (get_gpu_counted_triangles).
ENGINE_EXPORT void add_gpu_counted_triangles(uint32_t triangles);

/// The triangles the indirect draws of the last frame's views drew, as read back while counts are requested: the device's
/// statistics count none for them. Like those statistics, the last frame's, of every view.
ENGINE_EXPORT auto get_gpu_counted_triangles() -> uint32_t;

} // namespace unravel
