#pragma once

#include <engine/rendering/gpu_program.h>

#include <context/context.hpp>

#include <bgfx/bgfx.h>

#include <cstdint>
#include <memory>

namespace unravel
{

/**
 * @brief Zeroes a range of a uint buffer the GPU writes (cs_clear_uints.eshader). bgfx updates no BGFX_BUFFER_COMPUTE_WRITE
 *        buffer from the CPU (its debug checks fail every such update, and the D3D11 backend did not create the buffer
 *        dynamic), so a frame's counters in one start over by a dispatch ordered before their first reader: earlier in
 *        the same view (bgfx runs a view's dispatches in submission order) or in an earlier view.
 *
 * Users: the GI gather's probe trace ray count (gi_gather_pass), shader_print's header (the symbol count), the morph
 * deformer's accumulators, the foliage GPU cull's run counters (foliage_gpu_culler), the GPU particles' counters, the
 * GI surface cache feedback's hash, and the foliage far canopy's and GI canopy's sums (the far canopy's take more
 * groups than one axis of a dispatch holds).
 */
class buffer_clear
{
public:
    /// Loads the clear program; false, with a warning, when it failed to load.
    auto init(rtti::context& ctx) -> bool;

    /// Releases the clear program; an owner that outlives the renderer calls it before the renderer shuts down.
    void release();

    /// Whether the clear program loaded, for init() results.
    auto is_ready() const -> bool;

    /// Whether the clear program can dispatch this frame (gpu_program::begin), which also picks up a reloaded shader.
    auto begin() const -> bool;

    /**
     * @brief Dispatches the clear into view @p view_id: zeroes @p count uints of @p buffer from @p first and keeps the
     * rest. One thread per uint, in rows of 65535 groups past one axis's limit (dispatch_folded_groups); dispatches
     * nothing when the program is not ready, @p buffer is invalid, @p count is 0 or the range runs past the last uint
     * index. Call it before setting the next dispatch's state: it consumes the view's pending bindings.
     */
    void dispatch(uint16_t view_id, bgfx::DynamicIndexBufferHandle buffer, uint32_t first, uint32_t count) const;

private:
    struct clear_program : uniforms_cache
    {
        void cache_uniforms();

        gfx::program::uniform_ptr u_clear_uints;
        std::unique_ptr<gpu_program> program;
    };

    clear_program program_;
};

} // namespace unravel
