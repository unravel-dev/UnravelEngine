#pragma once

#include <algorithm>

namespace input
{
/**
 * @brief Joins the analog values of an action's bindings on one device: the strongest value of each direction counts,
 * and opposite ones cancel, so left and right held together stand still, whichever was bound first.
 */
class opposing_values
{
public:
    void add(float value)
    {
        strongest_positive_ = std::max(strongest_positive_, value);
        strongest_negative_ = std::min(strongest_negative_, value);
    }

    auto get() const -> float
    {
        return strongest_positive_ + strongest_negative_;
    }

private:
    float strongest_positive_{};
    float strongest_negative_{};
};
} // namespace input
