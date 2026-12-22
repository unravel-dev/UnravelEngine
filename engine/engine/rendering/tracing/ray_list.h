#pragma once

#include <engine/rendering/gpu_program.h>
#include <engine/rendering/pipeline/passes/buffer_clear.h>

#include <context/context.hpp>

#include <bgfx/bgfx.h>

#include <cstdint>

namespace unravel
{

/**
 * @brief Rays, or the hits of rays, one compute pass leaves to the next (tracing/rt_ray_list.sh): a buffer of uints on
 *        the GPU, its number of entries first, and the arguments of the dispatch that runs a thread per entry.
 *
 * Each frame its owner reserves the most entries the appending pass can leave and clears the list ahead of that pass
 * (ray_list_kernels::clear); the reading pass writes the arguments (ray_list_kernels::write_arguments) and dispatches.
 */
class ray_list
{
public:
    ray_list() = default;
    ~ray_list();
    ray_list(const ray_list&) = delete;
    auto operator=(const ray_list&) -> ray_list& = delete;

    /// Makes room for @p entries entries of @p stride uints each. A list that already has it keeps its buffer.
    void reserve(uint32_t entries, uint32_t stride);

    /// Frees the buffers; the next reserve makes them again.
    void release();

    /// Binds the entries at @p stage.
    void bind(uint8_t stage, bgfx::Access::Enum access) const;

    /// Runs @p program, whose inputs are bound, with a thread per entry (NUM_THREADS(RT_RAY_LIST_GROUP, 1, 1)).
    void dispatch(uint16_t view_id, const gpu_program& program) const;

private:
    friend class ray_list_kernels;

    bgfx::DynamicIndexBufferHandle entries_{bgfx::kInvalidHandle};
    /// The uints entries_ holds.
    uint32_t capacity_ = 0;
    bgfx::IndirectBufferHandle arguments_{bgfx::kInvalidHandle};
};

/**
 * @brief The compute kernels that start a ray list over and size the dispatch that reads it. Both take the view's
 *        pending bindings: call them before the next dispatch's inputs are set.
 */
class ray_list_kernels
{
public:
    /// Loads the kernels.
    void init(rtti::context& ctx);

    /// Whether the kernels loaded.
    auto is_ready() const -> bool;

    /// Empties @p list ahead of the pass that appends to it, in that pass's view or an earlier one.
    void clear(uint16_t view_id, const ray_list& list) const;

    /// Writes the arguments of the dispatch over @p list, after the pass that appended to it.
    void write_arguments(uint16_t view_id, const ray_list& list) const;

private:
    buffer_clear clear_;
    /// tracing/cs_rt_ray_list_args.eshader.
    gpu_program::ptr arguments_program_;
};

} // namespace unravel
