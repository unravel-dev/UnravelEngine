#include "free_ranges.h"

#include <bx/blk-allocators.h>

#include <cassert>

namespace unravel
{
namespace
{

/// bx hands out blocks of this many bytes at least: a unit stands for one.
constexpr uint32_t unit_block_bytes = 16;

auto make_block(uint32_t first, uint32_t count) -> bx::Blk
{
    return bx::Blk(uint64_t(first) * unit_block_bytes, size_t(count) * unit_block_bytes, 0, false, bx::AllocatorOp::Allocate);
}

} // namespace

struct free_ranges::state
{
    bx::FirstFitAllocatorT<unit_block_bytes, false> allocator{bx::getDefaultAllocatorBlk()};
};

free_ranges::free_ranges(uint32_t count)
    : state_(std::make_unique<state>())
{
    state_->allocator.addSlab(make_block(0, count));
}

free_ranges::~free_ranges() = default;

auto free_ranges::allocate(uint32_t count) -> hpp::optional<uint32_t>
{
    assert(count > 0);
    bx::Blk block = state_->allocator.alloc(size_t(count) * unit_block_bytes, 0);
    if(!bx::isValid(block))
    {
        return {};
    }
    const auto first = uint32_t(block.ptr / unit_block_bytes);
    // It is given back by its numbers (free).
    block.invalidate();
    return first;
}

void free_ranges::free(uint32_t first, uint32_t count)
{
    (void)state_->allocator.free(make_block(first, count));
}

auto free_ranges::get_count() const -> uint32_t
{
    return uint32_t(state_->allocator.getTotal() / unit_block_bytes);
}

auto free_ranges::get_used() const -> uint32_t
{
    return uint32_t(state_->allocator.getUsed() / unit_block_bytes);
}

} // namespace unravel
