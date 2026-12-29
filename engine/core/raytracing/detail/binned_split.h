#pragma once

#include "lane_box.h"

#include <math/math.h>
#include <math/vec4_lanes.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>

/**
 * @file binned_split.h
 * @brief The search of a tree build for the plane that splits a node at the least cost: what the node holds is sorted
 *        into bins along each axis, and only the planes between two bins are tried.
 */

namespace raytracing::detail
{

/// Equal bins along each axis of a box.
class bin_grid
{
public:
    bin_grid(const lane_bounds& bounds, uint32_t bins)
        : origin_(bounds.min)
        , last_(float(bins - 1u))
        , low_(math::get_lanes(bounds.min))
    {
        const std::array<float, 4> extent = math::get_lanes(bounds.max - bounds.min);
        for(uint32_t axis = 0; axis < 3; ++axis)
        {
            width_[axis] = extent[axis] / float(bins);
            // All fall into the first bin along an axis without an extent, which offers no split then.
            const float bins_per_unit = extent[axis] > 0.0f ? float(bins) / extent[axis] : 0.0f;
            per_unit_[axis] = std::isfinite(bins_per_unit) ? bins_per_unit : 0.0f;
        }
        scale_ = math::vec4(per_unit_[0], per_unit_[1], per_unit_[2], 0.0f);
    }

    /// Where @p point lies along each axis, in bins from the first one on, never past the last: its bin is the whole
    /// part.
    auto get_bins(const math::vec4& point) const -> std::array<float, 4>
    {
        return math::get_lanes(math::min(math::max((point - origin_) * scale_, math::vec4(0.0f)), last_));
    }

    /// Where @p along lies along @p axis, in bins from the first one on; before it and past the last one too.
    auto get_position(uint32_t axis, float along) const -> float
    {
        return (along - low_[axis]) * per_unit_[axis];
    }

    /// Where along @p axis bin @p bin begins.
    auto get_plane(uint32_t axis, uint32_t bin) const -> float
    {
        return low_[axis] + float(bin) * width_[axis];
    }

private:
    math::vec4 origin_;
    math::vec4 scale_;
    math::vec4 last_;
    ///< By axis: the origin, the width of a bin, and how many bins a unit of length spans.
    std::array<float, 4> low_;
    std::array<float, 3> width_;
    std::array<float, 3> per_unit_;
};

/// What falls into a bin.
struct bin
{
    lane_bounds bounds;
    ///< The items whose centre is in this bin or, where items are cut at the planes, whose first part is.
    uint32_t enter = 0;
    ///< Where items are cut at the planes, those whose last part is in this bin.
    uint32_t exit = 0;
};

/// The bins along each of three axes, @p MaxBins at most. Only those in use are cleared: most nodes use few.
template<uint32_t MaxBins>
class axis_bins
{
public:
    explicit axis_bins(uint32_t count)
    {
        for(uint32_t axis = 0; axis < 3; ++axis)
        {
            std::uninitialized_value_construct_n((*this)[axis], count);
        }
    }

    auto operator[](uint32_t axis) -> bin*
    {
        return reinterpret_cast<bin*>(storage_.data()) + size_t(axis) * MaxBins;
    }

    auto operator[](uint32_t axis) const -> const bin*
    {
        return reinterpret_cast<const bin*>(storage_.data()) + size_t(axis) * MaxBins;
    }

    /// What bins [@p first, @p last) of @p axis hold.
    auto get_bounds(uint32_t axis, uint32_t first, uint32_t last) const -> lane_bounds
    {
        lane_bounds bounds;
        for(uint32_t i = first; i < last; ++i)
        {
            bounds.grow((*this)[axis][i].bounds);
        }
        return bounds;
    }

private:
    alignas(bin) std::array<std::byte, sizeof(bin) * MaxBins * 3> storage_;
};

/**
 * @brief Tries each plane between two bins of one axis: on its left lies what enters in the bins before it, on its
 *        right what leaves in the bins after it.
 * @tparam Leave The count of a bin that says what leaves in it: bin::enter where no item is cut.
 * @tparam MaxBins The most bins there are.
 * @param entering, leaving The bins either side is made of, @p bin_count each: the same ones, unless their bounds
 * differ.
 * @param best_cost The least cost found so far, lowered to that of each plane that beats it.
 * @param get_left_cost, get_right_cost What a side costs, by its bounds, its count and the bin after the plane.
 * @param take Called for each plane that beats the ones before: with the bin after it and the count of both sides, in
 *        which an item across the plane comes up twice.
 */
template<uint32_t bin::*Leave, uint32_t MaxBins, typename GetLeftCost, typename GetRightCost, typename Take>
void sweep_bins(const bin* entering,
                const bin* leaving,
                uint32_t bin_count,
                float& best_cost,
                const GetLeftCost& get_left_cost,
                const GetRightCost& get_right_cost,
                const Take& take)
{
    std::array<float, MaxBins> right_cost;
    std::array<uint32_t, MaxBins> right_count;
    lane_bounds right;
    uint32_t count = 0;
    for(uint32_t split = bin_count - 1; split > 0; --split)
    {
        right.grow(leaving[split].bounds);
        count += leaving[split].*Leave;
        right_count[split] = count;
        right_cost[split] = count > 0 ? get_right_cost(right, count, split) : 0.0f;
    }
    lane_bounds left;
    count = 0;
    for(uint32_t split = 1; split < bin_count; ++split)
    {
        left.grow(entering[split - 1].bounds);
        count += entering[split - 1].enter;
        if(count == 0 || right_count[split] == 0)
        {
            continue;
        }
        const float cost = get_left_cost(left, count, split) + right_cost[split];
        if(cost < best_cost)
        {
            best_cost = cost;
            take(split, count + right_count[split]);
        }
    }
}

} // namespace raytracing::detail
