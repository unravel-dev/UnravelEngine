#include "free_ranges.h"

#include <bx/blk-allocators.h>

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <limits>
#include <utility>

namespace unravel
{
namespace
{

/// bx hands out blocks of this many bytes at least: a unit stands for one.
constexpr uint32_t unit_block_bytes = 16;

/// Runs that lie one after another: those from first on, up to the one before last.
struct run_stretch
{
    size_t first = 0;
    size_t last = 0;
};

/// The stretch of @p runs, all that are taken of @p unit_count units and in the order they lie, whose gaps together have
/// @p needed units and whose runs have the fewest.
auto find_cheapest_stretch(const std::vector<taken_run>& runs, uint32_t unit_count, uint32_t needed) -> run_stretch
{
    // The gap before a run, and the one after the last.
    const auto get_gap = [&](size_t index)
    {
        const uint32_t begin = index == 0 ? 0 : *runs[index - 1].first + runs[index - 1].count;
        return uint64_t(index == runs.size() ? unit_count : *runs[index].first) - begin;
    };
    run_stretch best;
    uint64_t best_units = std::numeric_limits<uint64_t>::max();
    // For each last gap, the nearest first one that is enough: the gaps first to last hold the runs first to last - 1.
    size_t first = 0;
    uint64_t gap_units = 0;
    uint64_t run_units = 0;
    for(size_t last = 0; last <= runs.size(); ++last)
    {
        gap_units += get_gap(last);
        while(gap_units >= needed)
        {
            if(run_units < best_units)
            {
                best = {first, last};
                best_units = run_units;
            }
            if(first == last)
            {
                break;
            }
            gap_units -= get_gap(first);
            run_units -= runs[first].count;
            ++first;
        }
        run_units += last < runs.size() ? runs[last].count : 0;
    }
    assert(best_units != std::numeric_limits<uint64_t>::max());
    return best;
}

/// Appends @p item to @p moves, as part of the last one when it goes on where that one ends.
void append_move(std::vector<run_move>& moves, const run_move& item)
{
    const bool goes_on = !moves.empty() && moves.back().from + moves.back().count == item.from &&
                         moves.back().to + moves.back().count == item.to;
    if(goes_on)
    {
        moves.back().count += item.count;
        return;
    }
    moves.push_back(item);
}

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
free_ranges::free_ranges(free_ranges&&) noexcept = default;
auto free_ranges::operator=(free_ranges&&) noexcept -> free_ranges& = default;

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

auto free_ranges::has_gap(uint32_t count) const -> bool
{
    bx::Blk block = state_->allocator.alloc(size_t(count) * unit_block_bytes, 0);
    const bool is_found = bx::isValid(block);
    if(is_found)
    {
        (void)state_->allocator.free(std::move(block));
    }
    return is_found;
}

auto free_ranges::make_gap(std::vector<taken_run> runs, uint32_t needed, uint32_t max_units) -> std::vector<run_move>
{
    std::sort(runs.begin(),
              runs.end(),
              [](const taken_run& a, const taken_run& b)
              {
                  return *a.first < *b.first;
              });
    const run_stretch stretch = find_cheapest_stretch(runs, get_count(), needed);
    std::vector<run_move> moves;
    uint64_t moved = 0;
    for(size_t index = stretch.first; index < stretch.last; ++index)
    {
        const taken_run& run = runs[index];
        moved += run.count;
        if(moved > run.count && moved > max_units)
        {
            break;
        }
        // The first gap that is large enough is the one before the run with its own units, or a lower one.
        const uint32_t from = *run.first;
        free(from, run.count);
        *run.first = *allocate(run.count);
        assert(*run.first < from);
        append_move(moves, {from, *run.first, run.count});
    }
    return moves;
}

auto free_ranges::get_count() const -> uint32_t
{
    return uint32_t(state_->allocator.getTotal() / unit_block_bytes);
}

auto free_ranges::get_used() const -> uint32_t
{
    return uint32_t(state_->allocator.getUsed() / unit_block_bytes);
}

auto free_ranges::get_free() const -> uint32_t
{
    return get_count() - get_used();
}

} // namespace unravel
