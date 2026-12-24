#pragma once

#include <algorithm>
#include <utility>

namespace unravel
{

/**
 * @brief A linear volume ramp advanced by elapsed seconds.
 */
struct volume_fade
{
    /// Volume when the fade started.
    float from = 0.0f;
    /// Volume the fade ends at.
    float to = 0.0f;
    /// Length of the fade in seconds.
    float duration = 0.0f;
    /// Seconds advanced so far.
    float elapsed = 0.0f;
    /// Whether the faded sound stops when the fade ends.
    bool stop_at_end = false;
    /// Whether the fade is running.
    bool is_active = false;
    /// Whether it was advanced since it started.
    bool is_under_way = false;

    /**
     * @brief Starts a fade from @p current to @p target over @p seconds (0 jumps there at the next advance).
     */
    void start(float current, float target, float seconds, bool stop_when_done)
    {
        from = current;
        to = target;
        duration = std::max(seconds, 0.0f);
        elapsed = 0.0f;
        stop_at_end = stop_when_done;
        is_active = true;
        is_under_way = false;
    }

    /**
     * @brief Advances the fade by @p seconds and returns the volume it reached; the fade ends at its target. The
     * first advance counts no time: its seconds are those of the frame that started the fade.
     */
    auto advance(float seconds) -> float
    {
        const float passed = std::exchange(is_under_way, true) ? std::max(seconds, 0.0f) : 0.0f;
        elapsed = std::min(elapsed + passed, duration);
        const bool is_done = elapsed >= duration;
        const float progress = is_done ? 1.0f : elapsed / duration;
        is_active = !is_done;
        return from + (to - from) * progress;
    }
};

} // namespace unravel
