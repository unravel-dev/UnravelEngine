#pragma once
#include <engine/engine_export.h>

#include "traced_geometry.h"

#include <bgfx/bgfx.h>
#include <graphics/eviction.h>
#include <hpp/span.hpp>

#include <cstdint>

/**
 * @file triangle_pool.h
 * @brief The two buffers of fixed size the triangles rays are traced through come into and leave, and how large they are.
 *        What lies where in them is triangle_residency's to say.
 */

namespace unravel
{

/// The room there is for the triangles.
struct triangle_budget
{
    /// The most bytes of one buffer.
    uint64_t buffer_bytes = 0;
    /// The most bytes of both.
    uint64_t total_bytes = 0;

    /// Whether @p bytes stay within it.
    auto holds(const triangle_bytes& bytes) const -> bool;
};

/// The room the device has for the triangles of a scene: its largest buffers, and half of the memory it may use.
ENGINE_EXPORT auto get_device_triangle_budget() -> triangle_budget;

/**
 * @brief The size of a pool, in place of one of @p current, for a scene that takes @p full at full detail, within @p budget:
 *        all of it and some spare, for the scene to change a little and for the gaps that changes leave, and twice the current
 *        one when that is too small, since more is likely to come. A scene past the budget gets the most the budget allows,
 *        shared between the buffers as it would fill them, less what the budget may fall by now and then.
 */
ENGINE_EXPORT auto get_pool_size(const triangle_bytes& full, const triangle_budget& budget, const triangle_bytes& current)
    -> triangle_bytes;

/**
 * @brief Whether a pool of @p current, none for an empty one, is to give way to another for a scene that takes @p full at full
 *        detail: it is past @p budget, the scene does not fit and a larger pool could hold more, or it is far too large. An
 *        empty scene keeps any pool: it is likely to be loading.
 */
ENGINE_EXPORT auto needs_other_pool(const triangle_bytes& current, const triangle_bytes& full, const triangle_budget& budget)
    -> bool;

/// What the LODs chosen for a scene that takes @p full at full detail may take of a pool of @p capacity: all of it when the
/// scene fits, else less some room for the LODs that change, which are in it twice meanwhile, and for the gaps they leave.
ENGINE_EXPORT auto get_choice_room(const triangle_bytes& capacity, const triangle_bytes& full) -> triangle_bytes;

/// The rows of a traced_geometry on their way to a pool, as bytes that stay as they are until they are uploaded.
struct triangle_rows_backing
{
    gfx::eviction::backing_buffer trees;
    gfx::eviction::backing_buffer vertices;
};

/// Rows of a buffer of the pool that go to a lower place in the same buffer, which may overlap the one they had.
struct ENGINE_EXPORT triangle_move
{
    enum class buffer_kind : uint8_t
    {
        trees,
        vertices
    };

    buffer_kind buffer = buffer_kind::trees;
    uint32_t from_row = 0;
    uint32_t to_row = 0;
    uint32_t row_count = 0;

    auto get_bytes() const -> uint64_t;
};

class ENGINE_EXPORT triangle_pool
{
public:
    triangle_pool() = default;
    ~triangle_pool();
    triangle_pool(const triangle_pool&) = delete;
    auto operator=(const triangle_pool&) -> triangle_pool& = delete;

    /// Lets the buffers go for others of @p capacity, whole rows and slots of it (make_when_due).
    void resize(const triangle_bytes& capacity);

    /// Makes the buffers resize asked for once the memory of those before is free: a scene may take all the room there is,
    /// once. Whether there are buffers.
    auto make_when_due() -> bool;

    auto is_valid() const -> bool;

    /// What resize asked for last.
    auto get_capacity() const -> const triangle_bytes&;

    /// Writes @p rows to @p place. The draws and dispatches of this frame read them already.
    void upload(const triangle_place& place, const triangle_rows_backing& rows);

    /// Copies the rows of @p moves on the GPU, one move after another, at the start of the view @p view: after everything this
    /// frame uploads, and before the dispatches and draws of that view.
    void move(bgfx::ViewId view, hpp::span<const triangle_move> moves);

    /// Binds the trees at @p first_stage and the vertices at the stage after it, for the next dispatch or draw.
    void bind(uint8_t first_stage) const;

private:
    void release();

    triangle_bytes capacity_;
    /// The first render frame that may make the buffers.
    uint32_t make_frame_ = 0;
    bgfx::DynamicVertexBufferHandle trees_{bgfx::kInvalidHandle};
    bgfx::DynamicVertexBufferHandle vertices_{bgfx::kInvalidHandle};
    /// What moves passes through it: the GPU copies nothing within one buffer.
    bgfx::DynamicVertexBufferHandle passage_{bgfx::kInvalidHandle};
};

} // namespace unravel
