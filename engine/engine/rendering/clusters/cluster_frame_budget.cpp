#include "cluster_frame_budget.h"

#include <algorithm>

namespace unravel
{
namespace
{
/// How much of the smoothed load a frame replaces.
constexpr float LOAD_SMOOTHING = 0.1f;
/// The most a single frame counts for, in budgets: one that waits for something else says little about the next.
constexpr float MOST_FRAME_LOAD = 2.0f;
/// How far the error moves in a frame for each budget that the load is out of its range.
constexpr float RAISE_PER_LOAD = 0.05f;
} // namespace

void cluster_frame_budget::update(float gpu_ms, float budget_ms)
{
    // Not above zero, or not a number.
    if(!(gpu_ms > 0.0f) || !(budget_ms > 0.0f))
    {
        reset();
        return;
    }
    const float load = std::min(gpu_ms / budget_ms, MOST_FRAME_LOAD);
    smoothed_load_ = smoothed_load_ > 0.0f ? smoothed_load_ + (load - smoothed_load_) * LOAD_SMOOTHING : load;
    const float excess = smoothed_load_ - std::clamp(smoothed_load_, held_part, 1.0f);
    constexpr float MOST_STEP = 1.0f / least_frames_to_raise;
    raised_ = std::clamp(raised_ + std::clamp(excess * RAISE_PER_LOAD, -MOST_STEP, MOST_STEP), 0.0f, 1.0f);
}

void cluster_frame_budget::reset()
{
    *this = {};
}

auto cluster_frame_budget::get_pixel_error(float least, float most) const -> float
{
    return least + (most - least) * raised_;
}

} // namespace unravel
