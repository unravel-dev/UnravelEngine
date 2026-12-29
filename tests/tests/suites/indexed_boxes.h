#pragma once

#include <math/math.h>
#include <spatial/box_index.h>

#include <cstdint>
#include <vector>

namespace unravel::test
{

/// The things of a scene, a box for each slot that has one, and the index of them.
struct indexed_boxes
{
    std::vector<math::bbox> bounds;
    std::vector<bool> is_held;
    spatial::box_index index;

    void add(const math::bbox& box, bool has_box = true)
    {
        bounds.push_back(box);
        is_held.push_back(has_box);
    }

    /// Gives the index every box again, as a frame does.
    void refresh()
    {
        index.begin(uint32_t(bounds.size()));
        for(uint32_t slot = 0; slot < bounds.size(); ++slot)
        {
            if(is_held[slot])
            {
                index.set(slot, bounds[slot]);
            }
        }
        index.finish();
    }

    /// Does the upkeep the index asks for and has it take what that found. Returns whether it asked.
    auto keep_up() -> bool
    {
        const auto upkeep = index.start_upkeep();
        if(!upkeep)
        {
            return false;
        }
        upkeep();
        refresh();
        return true;
    }
};

} // namespace unravel::test
