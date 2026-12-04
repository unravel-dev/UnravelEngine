#pragma once
#include <engine/engine_export.h>

#include <entt/entity/fwd.hpp>
#include <math/math.h>

namespace unravel
{

/// Seconds the wind's clock wraps at: the sways' and flutters' rates are whole turns over it, so the wrap never shows.
constexpr float WIND_CLOCK_PERIOD = 60.0f;
/// Gust sizes the gusts' travel wraps at: their noise repeats over as many, so the wrap never shows.
constexpr float WIND_GUST_PERIOD = 256.0f;

/**
 * @brief The wind of a scene as everything that answers it reads it (find_scene_wind): the main scene's active Wind
 * component (wind_component), or one of a scene loaded beside it, with its values in their ranges, or still air.
 */
struct scene_wind
{
    /// The unit direction it blows toward on the ground, as (x, z).
    math::vec2 direction{1.0f, 0.0f};
    /// Metres a second, 0 to 40.
    float speed = 0.0f;
    /// 0 to 1: how much stronger the gusts blow than the wind between them.
    float gust_strength = 0.0f;
    /// Metres across a gust, at least 1.
    float gust_size = 25.0f;
    /// 0 to 1: how much leaves and blades flutter.
    float turbulence = 0.0f;
    /// The wind's clock, this frame and the frame before: seconds wrapped to WIND_CLOCK_PERIOD.
    float time = 0.0f;
    float previous_time = 0.0f;
    /// How far the gusts have rolled downwind, this frame and the frame before: in gust sizes, wrapped to
    /// WIND_GUST_PERIOD.
    math::vec2 gust_offset{0.0f};
    math::vec2 previous_gust_offset{0.0f};

    /// Whether the scene has a Wind, blowing or not: the clouds drift the way it blows.
    bool has_wind = false;

    /// Whether it blows at all.
    auto is_blowing() const -> bool
    {
        return speed > 0.0f;
    }
};

/// The wind of the scenes whose entities @p registry holds: the active Wind component of the first scene group that has
/// one (the main scene's, then the persistent one's, then the additive scenes' in load order), the one of the lowest
/// entity index among its Winds; still air without any. Plants and clouds of every scene loaded beside the main one
/// answer it.
ENGINE_EXPORT auto find_scene_wind(entt::registry& registry) -> scene_wind;

/// Moves the clock and the gusts of every active Wind component in @p registry on by @p dt seconds of game time (a
/// paused game's wind stands still). Once a frame.
ENGINE_EXPORT void advance_scene_winds(entt::registry& registry, float dt);

} // namespace unravel
