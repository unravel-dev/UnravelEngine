#pragma once
#include <engine/engine_export.h>

#include <engine/ecs/components/basic_component.h>

#include <math/math.h>

namespace unravel
{

/**
 * @class wind_component
 * @brief The wind over a scene at the ground: what bends grass and sways shrubs and trees (Foliage Types, each by its
 * Wind Bend and Wind Flutter). It blows toward Direction at Speed, stronger in gusts that roll across the ground, and
 * leaves and blades flutter by Turbulence. The main scene's active Wind blows over every scene loaded with it; without
 * one there, the persistent scene's, then the first additive scene's; without any, nothing sways. The clouds drift the
 * way it blows, at the Skylight's Cloud Wind speed, the wind of their altitude.
 */
class ENGINE_EXPORT wind_component : public component_crtp<wind_component>
{
public:
    /// Degrees the wind blows toward, on the ground: 0 = +X, 90 = +Z (as the clouds' wind).
    float direction = 30.0f;
    /// Metres a second: 2 is a light breeze, 6 a fresh one, 12 a strong wind.
    float speed = 4.0f;
    /// 0 to 1: how much stronger the gusts blow than the wind between them.
    float gust_strength = 0.5f;
    /// Metres across a gust: the waves that roll over grass.
    float gust_size = 25.0f;
    /// 0 to 1: how much leaves and blades flutter.
    float turbulence = 0.5f;

    /// Run-time state, never saved (advance_scene_winds): the wind's clock and how far its gusts have rolled, this
    /// frame and the frame before (scene_wind).
    float clock = 0.0f;
    float previous_clock = 0.0f;
    math::vec2 gust_offset{0.0f};
    math::vec2 previous_gust_offset{0.0f};
};

} // namespace unravel
