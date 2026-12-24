#pragma once

#include "point.hpp"

#include <algorithm>
#include <cmath>

namespace input
{
/// How far a stick rests from its center, or is brushed, without meaning anything.
constexpr float STICK_DEADZONE = 0.15f;
/// The same for a trigger, which rests more exactly.
constexpr float TRIGGER_DEADZONE = 0.05f;

/// @p value without the dead zone around 0: 0 inside it, and from its edge on growing from 0 to 1 again, so a slow
/// movement starts slowly.
inline auto apply_deadzone(float value, float deadzone) -> float
{
    const float distance = std::min(std::abs(value), 1.0f);
    return distance <= deadzone ? 0.0f : std::copysign((distance - deadzone) / (1.0f - deadzone), value);
}

/// A stick's position without the round dead zone at its center. The direction stays as it is, which a dead zone per
/// axis would pull towards the axes, and the position never leaves the unit circle.
inline auto apply_stick_deadzone(const point& position, float deadzone) -> point
{
    const float distance = std::hypot(position.x, position.y);
    if(distance <= deadzone)
    {
        return {};
    }
    const float scale = apply_deadzone(distance, deadzone) / distance;
    return {position.x * scale, position.y * scale};
}
} // namespace input
