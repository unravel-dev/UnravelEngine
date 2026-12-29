#include "box_index.h"

#include <math/vec4_lanes.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>

namespace spatial
{
namespace
{
/// How many times its first size a block grows to before it counts as loose.
constexpr float LOOSE_GROWTH = 4.0f;
/// One loose block in this many asks for a new order.
constexpr uint32_t LOOSE_SHARE = 8;
} // namespace

struct box_index::ordering
{
    struct item
    {
        std::array<float, 3> center{};
        /// Half the surface of the box.
        float area{0.0f};
        uint32_t slot{0};
    };

    /// Finds the order. The index takes it at its next begin.
    void run();

    /// Moves the boxes as large as a whole block to the front, whole blocks of them: one would make any block it is in as
    /// large. Returns how many it moved.
    auto move_large_items_first() -> size_t;
    /// Orders @p items so that every BLOCK_SIZE of them are near one another.
    static void split(item* items, size_t count);
    /// The box around the centers of @p items.
    static auto compute_center_bounds(const item* items, size_t count) -> math::lane_bounds;

    std::vector<item> items;
    /// By slot; what run found.
    std::vector<uint32_t> places;
    /// The places in order: the first ones. The others are of slots that had no box, or one that is nowhere.
    size_t ordered_count{0};
    std::atomic<bool> is_done{false};
};

auto box_index::placed_box::get_lane_bounds() const -> math::lane_bounds
{
    math::lane_bounds bounds;
    const auto* bytes = reinterpret_cast<const unsigned char*>(this);
    std::memcpy(&bounds.min, bytes, sizeof(bounds.min));
    std::memcpy(&bounds.max, bytes + sizeof(bounds.min), sizeof(bounds.max));
    return bounds;
}

auto box_index::get_block_count(size_t place_count) -> size_t
{
    return (place_count + BLOCK_SIZE - 1) / BLOCK_SIZE;
}

void box_index::begin(uint32_t slot_count)
{
    if(ordering_ != nullptr && ordering_->is_done.load(std::memory_order_acquire))
    {
        places_.swap(ordering_->places);
        ordered_places_ = ordering_->ordered_count;
        ordering_.reset();
        members_.resize(places_.size());
        blocks_.assign(get_block_count(places_.size()), {});
        is_order_new_ = true;
    }
    // Slots that are new wait behind the others for the next order.
    if(const size_t known = places_.size(); known < slot_count)
    {
        places_.resize(slot_count);
        std::iota(places_.begin() + std::ptrdiff_t(known), places_.end(), uint32_t(known));
        members_.resize(slot_count);
        blocks_.resize(get_block_count(slot_count));
    }
    slot_count_ = slot_count;
    ++pass_;
}

void box_index::finish()
{
    constexpr float INF = std::numeric_limits<float>::infinity();
    loose_blocks_ = 0;
    for(size_t block_index = 0; block_index < blocks_.size(); ++block_index)
    {
        const size_t first = block_index * BLOCK_SIZE;
        const size_t last = std::min(first + BLOCK_SIZE, members_.size());
        math::lane_bounds bounds;
        bool is_empty = true;
        for(size_t place = first; place < last; ++place)
        {
            const auto& member = members_[place];
            if(member.pass != pass_)
            {
                continue;
            }
            is_empty = false;
            const math::lane_bounds member_bounds = member.get_lane_bounds();
            // A box with no order in it, a coordinate that is no number included, may pass any test: so must its block.
            if((math::get_less_equal_mask(member_bounds.min, member_bounds.max) & 7u) != 7u)
            {
                bounds.min = math::vec4(-INF);
                bounds.max = math::vec4(INF);
                break;
            }
            bounds.grow(member_bounds);
        }
        auto& around = blocks_[block_index];
        around.is_empty = is_empty;
        if(is_empty)
        {
            continue;
        }
        const auto min = math::get_lanes(bounds.min);
        const auto max = math::get_lanes(bounds.max);
        around.bounds = math::bbox(min[0], min[1], min[2], max[0], max[1], max[2]);
        const float area = bounds.get_surface();
        around.is_finite = std::isfinite(area);
        // Boxes that came while the order was found are in none: their blocks stay loose until the next one.
        if(is_order_new_ && first < ordered_places_)
        {
            around.ordered_area = area;
        }
        // No order makes a block without an end smaller.
        loose_blocks_ += around.is_finite && area > LOOSE_GROWTH * around.ordered_area ? 1u : 0u;
    }
    is_order_new_ = false;
}

auto box_index::needs_ordering() const -> bool
{
    const auto block_count = uint32_t(blocks_.size());
    // One block has no order to find.
    if(block_count <= 1)
    {
        return false;
    }
    const auto idle_blocks = block_count - uint32_t(get_block_count(slot_count_));
    return (loose_blocks_ + idle_blocks) * LOOSE_SHARE > block_count;
}

auto box_index::start_upkeep() -> std::function<void()>
{
    if(ordering_ != nullptr || !needs_ordering())
    {
        return {};
    }
    ordering_ = std::make_shared<ordering>();
    ordering_->places.resize(slot_count_);
    ordering_->items.reserve(slot_count_);
    for(const auto& member : members_)
    {
        if(member.pass != pass_)
        {
            continue;
        }
        math::lane_bounds bounds = member.get_lane_bounds();
        // Arithmetic on the slot and the pass there, tiny numbers as floats, is slow.
        bounds.min.w = 0.0f;
        bounds.max.w = 0.0f;
        const auto center = math::get_lanes((bounds.min + bounds.max) * 0.5f);
        const ordering::item item{{center[0], center[1], center[2]}, bounds.get_surface(), member.slot};
        // What is nowhere in particular is left out: comparing such numbers orders nothing.
        const bool is_somewhere =
            std::isfinite(center[0]) && std::isfinite(center[1]) && std::isfinite(center[2]) && std::isfinite(item.area);
        if(is_somewhere)
        {
            ordering_->items.push_back(item);
        }
    }
    return [found = ordering_]()
    {
        found->run();
    };
}

auto box_index::ordering::compute_center_bounds(const item* items, size_t count) -> math::lane_bounds
{
    math::lane_bounds bounds;
    for(size_t i = 0; i < count; ++i)
    {
        const auto& center = items[i].center;
        bounds.grow(math::vec4(center[0], center[1], center[2], 0.0f));
    }
    return bounds;
}

void box_index::ordering::run()
{
    const size_t large_count = move_large_items_first();
    split(items.data(), large_count);
    split(items.data() + large_count, items.size() - large_count);

    constexpr uint32_t NO_PLACE = ~0u;
    std::fill(places.begin(), places.end(), NO_PLACE);
    uint32_t place = 0;
    for(const auto& item : items)
    {
        places[item.slot] = place++;
    }
    ordered_count = items.size();
    // The slots without a box come last.
    for(auto& slot_place : places)
    {
        if(slot_place == NO_PLACE)
        {
            slot_place = place++;
        }
    }
    items = {};
    is_done.store(true, std::memory_order_release);
}

auto box_index::ordering::move_large_items_first() -> size_t
{
    const size_t count = items.size();
    if(count <= BLOCK_SIZE)
    {
        return 0;
    }
    const float block_area = compute_center_bounds(items.data(), count).get_surface() / float(get_block_count(count));
    const auto large_count = std::count_if(items.begin(),
                                           items.end(),
                                           [&](const item& entry)
                                           {
                                               return entry.area > block_area;
                                           });
    // Whole blocks, filled up with the next smaller ones: the others start with a block of their own.
    const size_t moved_count = std::min(get_block_count(size_t(large_count)) * BLOCK_SIZE, count);
    std::nth_element(items.begin(),
                     items.begin() + std::ptrdiff_t(moved_count),
                     items.end(),
                     [](const item& lhs, const item& rhs)
                     {
                         return lhs.area > rhs.area;
                     });
    return moved_count;
}

void box_index::ordering::split(item* items, size_t count)
{
    if(count <= BLOCK_SIZE)
    {
        return;
    }
    const auto bounds = compute_center_bounds(items, count);
    const auto extents = math::get_lanes(bounds.max - bounds.min);
    // The fourth lane holds nothing.
    const auto axis = size_t(std::max_element(extents.begin(), extents.begin() + 3) - extents.begin());
    // Whole blocks on the near side, so that none reaches over the cut.
    const size_t near_count = get_block_count(count) / 2 * BLOCK_SIZE;
    std::nth_element(items,
                     items + near_count,
                     items + count,
                     [axis](const item& lhs, const item& rhs)
                     {
                         return lhs.center[axis] < rhs.center[axis];
                     });
    split(items, near_count);
    split(items + near_count, count - near_count);
}

} // namespace spatial
