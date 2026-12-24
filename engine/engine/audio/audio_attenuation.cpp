#include "audio_attenuation.h"

#include <algorithm>
#include <limits>

namespace unravel
{

namespace
{

/// @param progress Share of the way from the min to the max distance; over 1 past it.
auto get_linear_gain(float rolloff, float progress) -> float
{
    return 1.0f - rolloff * progress;
}

/// @param beyond_min Metres past the min distance.
auto get_logarithmic_gain(float min_distance, float rolloff, float beyond_min, float progress) -> float
{
    // A sound with no size would fall to nothing at once.
    constexpr float smallest_reference = 0.1f;
    // Share of the range after which the sound fades out, to be silent at the max distance.
    constexpr float fade_out_start = 0.8f;
    const float reference = std::max(min_distance, smallest_reference);
    const float fade_out = 1.0f - math::smoothstep(fade_out_start, 1.0f, progress);
    return reference / (reference + rolloff * beyond_min) * fade_out;
}

auto get_curve_gain(const math::gradient<float>& curve, float progress) -> float
{
    return curve.is_valid() ? curve.sample(std::min(progress, 1.0f)) : 1.0f;
}

} // namespace

auto clamp_audio_rolloff(float rolloff) -> float
{
    return math::clamp(rolloff, 0.0f, audio_max_rolloff);
}

auto clamp_audio_range(const frange_t& range) -> frange_t
{
    frange_t result = range;
    result.min = math::clamp(result.min, 0.0f, result.max);
    result.max = math::clamp(result.max, result.min, std::numeric_limits<float>::max());
    return result;
}

auto audio_attenuation::get_gain(float distance) const -> float
{
    if(range.max <= range.min)
    {
        return 1.0f;
    }
    const float beyond_min = std::max(distance - range.min, 0.0f);
    const float progress = beyond_min / (range.max - range.min);
    float gain = 1.0f;
    switch(falloff)
    {
        case audio_falloff::linear:
            gain = get_linear_gain(rolloff, progress);
            break;
        case audio_falloff::logarithmic:
            gain = get_logarithmic_gain(range.min, rolloff, beyond_min, progress);
            break;
        case audio_falloff::custom:
            gain = get_curve_gain(curve, progress);
            break;
    }
    return math::clamp(gain, 0.0f, 1.0f);
}

auto make_default_falloff_curve() -> math::gradient<float>
{
    math::gradient<float> curve;
    curve.add_point(1.0f, 0.0f);
    curve.add_point(0.0f, 1.0f);
    return curve;
}

} // namespace unravel
