#pragma once
#include <engine/engine_export.h>

#include <base/basetypes.hpp>
#include <math/math.h>

#include <cstdint>

namespace unravel
{

/// Distance range a spatial sound starts with, in metres.
inline constexpr float audio_default_min_distance = 1.0f;
inline constexpr float audio_default_max_distance = 20.0f;
/// Highest rolloff a spatial sound takes.
inline constexpr float audio_max_rolloff = 10.0f;

/**
 * @brief How a spatial sound gets quieter between its min and its max distance.
 */
enum class audio_falloff : std::uint8_t
{
    /// Loses the same share of its gain with every metre.
    linear = 0,
    /// Halves with every doubling of the distance, as sound does in the open, and fades out before the max distance.
    logarithmic = 1,
    /// Follows a curve.
    custom = 2,
};

inline constexpr std::uint8_t audio_falloff_count = 3;

/**
 * @brief Clamps a rolloff to 0..audio_max_rolloff.
 */
auto clamp_audio_rolloff(float rolloff) -> float;

/**
 * @brief Orders a distance range: min is clamped to 0..max, max to at least min.
 */
auto clamp_audio_range(const frange_t& range) -> frange_t;

/**
 * @brief What decides how loud a spatial sound is at a distance.
 */
struct audio_attenuation
{
    /// The shape between the two ends of the range.
    audio_falloff falloff = audio_falloff::linear;
    /// How strongly the linear and the logarithmic shape fall; 0 keeps the gain.
    float rolloff = 1.0f;
    /// Full gain up to min, in metres. A range without a length does not attenuate.
    frange_t range{audio_default_min_distance, audio_default_max_distance};
    /// Gain over the range of the custom shape: 0 is the min distance, 1 the max distance and everything past it. A
    /// curve without keys keeps the gain.
    math::gradient<float> curve{};

    /**
     * @brief The gain at @p distance metres from the listener, 0..1.
     */
    auto get_gain(float distance) const -> float;
};

/**
 * @brief The curve a custom falloff starts with: full gain at the min distance down to silence at the max distance.
 */
auto make_default_falloff_curve() -> math::gradient<float>;

} // namespace unravel
