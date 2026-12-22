#include "triangle_pool.h"

#include <engine/rendering/gpu_resource_utils.h>

#include <graphics/graphics.h>
#include <logging/logging.h>

#include <algorithm>

namespace unravel
{
namespace
{

constexpr uint64_t row_bytes = sizeof(triangle_row);
constexpr uint64_t slot_bytes = triangle_rows::vertex * row_bytes;

/// The part of the device's memory the scene's triangles may take: one in this many.
constexpr uint64_t traced_memory_divisor = 2;
/// The part of what a scene takes that its pool has besides, one in this many.
constexpr uint64_t pool_spare_divisor = 4;
/// The least a buffer of a pool has, so a small scene changes without another pool.
constexpr uint64_t min_pool_buffer_bytes = uint64_t(4) * 1024 * 1024;
/// The part of the budget a pool leaves free, one in this many: the memory a device may use falls a little now and then.
constexpr uint64_t budget_spare_divisor = 8;
/// The part of a pool a choice leaves free when the scene does not fit, one in this many (get_choice_room).
constexpr uint64_t choice_spare_divisor = 8;
/// The bytes that pass at once when rows move.
constexpr uint64_t passage_bytes = uint64_t(1024) * 1024;

/// The render frames bgfx takes at most to give the memory of a destroyed buffer back: the frame that destroys it is
/// rendered after the one being built, and the GPU finishes the frames before it first.
constexpr uint32_t release_frames = 6;
/// The render frames between two tries to make buffers the device had no memory for.
constexpr uint32_t retry_frames = 120;

} // namespace

auto triangle_budget::holds(const triangle_bytes& bytes) const -> bool
{
    return bytes.trees <= buffer_bytes && bytes.vertices <= buffer_bytes && bytes.get_total() <= total_bytes;
}

auto get_device_triangle_budget() -> triangle_budget
{
    triangle_budget budget;
    budget.buffer_bytes = gpu_resource::get_max_uint4_buffer_bytes();
    const uint64_t device_bytes = gfx::eviction::current_budget().hard_limit_bytes;
    // Without a budget the device's memory is not known.
    budget.total_bytes = device_bytes > 0 ? device_bytes / traced_memory_divisor : budget.buffer_bytes * 2;
    return budget;
}

auto get_pool_size(const triangle_bytes& full, const triangle_budget& budget, const triangle_bytes& current) -> triangle_bytes
{
    const auto get_needed = [&](uint64_t bytes)
    {
        return std::min(std::max(bytes + bytes / pool_spare_divisor, min_pool_buffer_bytes), budget.buffer_bytes);
    };
    // Twice what both buffers have once the scene outgrew one: the other one is likely to be next.
    const uint64_t growth = current.holds(full) ? 0 : 2;
    const auto get_grown = [&](uint64_t bytes, uint64_t now)
    {
        return std::max(get_needed(bytes), std::min(now * growth, budget.buffer_bytes));
    };
    // From one size towards a larger one, as far as the budget goes.
    const uint64_t allowed = budget.total_bytes - budget.total_bytes / budget_spare_divisor;
    const auto fill_budget = [&](const triangle_bytes& from, const triangle_bytes& to) -> triangle_bytes
    {
        const uint64_t more = to.get_total() - from.get_total();
        const uint64_t left = allowed - from.get_total();
        const double share = more > left ? double(left) / double(more) : 1.0;
        return {from.trees + uint64_t(double(to.trees - from.trees) * share),
                from.vertices + uint64_t(double(to.vertices - from.vertices) * share)};
    };
    const triangle_bytes needed{get_needed(full.trees), get_needed(full.vertices)};
    const triangle_bytes grown{get_grown(full.trees, current.trees), get_grown(full.vertices, current.vertices)};
    // A scene that fits is held whole before anything is shared.
    const bool is_held = needed.holds(full) && full.get_total() <= allowed;
    const triangle_bytes size = needed.get_total() <= allowed ? fill_budget(needed, grown) : fill_budget(is_held ? full : triangle_bytes{}, needed);
    // Whole rows and slots, and one at least.
    return {std::max(size.trees / row_bytes, uint64_t(1)) * row_bytes, std::max(size.vertices / slot_bytes, uint64_t(1)) * slot_bytes};
}

auto needs_other_pool(const triangle_bytes& current, const triangle_bytes& full, const triangle_budget& budget) -> bool
{
    if(current.trees == 0 || !budget.holds(current))
    {
        return true;
    }
    if(full.get_total() == 0)
    {
        return false;
    }
    const triangle_bytes wanted = get_pool_size(full, budget, current);
    if(!current.holds(full))
    {
        // When the scene does not fit any pool, there may be nothing to gain where it lacks, or too little for reading
        // everything again.
        const auto is_worth_it = [](uint64_t needed, uint64_t now, uint64_t next)
        {
            return needed > now && next > now + now / 4;
        };
        return wanted.holds(full) || is_worth_it(full.trees, current.trees, wanted.trees) ||
               is_worth_it(full.vertices, current.vertices, wanted.vertices);
    }
    return wanted.get_total() < current.get_total() / 4;
}

auto get_choice_room(const triangle_bytes& capacity, const triangle_bytes& full) -> triangle_bytes
{
    if(capacity.holds(full))
    {
        return capacity;
    }
    return {capacity.trees - capacity.trees / choice_spare_divisor, capacity.vertices - capacity.vertices / choice_spare_divisor};
}

auto triangle_move::get_bytes() const -> uint64_t
{
    return row_count * row_bytes;
}

triangle_pool::~triangle_pool()
{
    release();
}

void triangle_pool::resize(const triangle_bytes& capacity)
{
    make_frame_ = is_valid() ? gfx::get_render_frame() + release_frames : make_frame_;
    release();
    capacity_ = capacity;
}

auto triangle_pool::make_when_due() -> bool
{
    if(is_valid() || capacity_.trees == 0 || gfx::get_render_frame() < make_frame_)
    {
        return is_valid();
    }
    const uint64_t bytes = capacity_.get_total() + passage_bytes;
    gfx::eviction::reclaim_for(bytes);
    trees_ = gpu_resource::make_dynamic_uint4_buffer(uint32_t(capacity_.trees / row_bytes));
    vertices_ = gpu_resource::make_dynamic_uint4_buffer(uint32_t(capacity_.vertices / row_bytes));
    passage_ = gpu_resource::make_dynamic_uint4_buffer(uint32_t(passage_bytes / row_bytes));
    gfx::eviction::note_pending_allocation(bytes);
    if(!is_valid())
    {
        APPLOG_ERROR("The buffers of the scene's triangles could not be made, so ray tracing tries again shortly.");
        release();
        make_frame_ = gfx::get_render_frame() + retry_frames;
    }
    return is_valid();
}

void triangle_pool::release()
{
    gpu_resource::destroy_handle(trees_);
    gpu_resource::destroy_handle(vertices_);
    gpu_resource::destroy_handle(passage_);
}

auto triangle_pool::is_valid() const -> bool
{
    return bgfx::isValid(trees_) && bgfx::isValid(vertices_) && bgfx::isValid(passage_);
}

auto triangle_pool::get_capacity() const -> const triangle_bytes&
{
    return capacity_;
}

void triangle_pool::upload(const triangle_place& place, const triangle_rows_backing& rows)
{
    bgfx::update(trees_, place.tree_row, gfx::eviction::make_backing_ref(rows.trees));
    bgfx::update(vertices_, place.vertex_slot * triangle_rows::vertex, gfx::eviction::make_backing_ref(rows.vertices));
}

void triangle_pool::move(bgfx::ViewId view, hpp::span<const triangle_move> moves)
{
    for(const triangle_move& item : moves)
    {
        const bgfx::DynamicVertexBufferHandle buffer = item.buffer == triangle_move::buffer_kind::trees ? trees_ : vertices_;
        const uint64_t bytes = item.get_bytes();
        // From the front on: what a part covers at its new place has moved already.
        for(uint64_t done = 0; done < bytes; done += passage_bytes)
        {
            const auto from = uint32_t(item.from_row * row_bytes + done);
            const auto to = uint32_t(item.to_row * row_bytes + done);
            const auto size = uint32_t(std::min(bytes - done, passage_bytes));
            bgfx::blit(view, bgfx::BufferRegion{.handle = passage_}, bgfx::BufferRegion{.handle = buffer, .offset = from, .size = size});
            bgfx::blit(view, bgfx::BufferRegion{.handle = buffer, .offset = to}, bgfx::BufferRegion{.handle = passage_, .size = size});
        }
    }
}

void triangle_pool::bind(uint8_t first_stage) const
{
    bgfx::setBuffer(first_stage + 0, trees_, bgfx::Access::Read);
    bgfx::setBuffer(first_stage + 1, vertices_, bgfx::Access::Read);
}

} // namespace unravel
