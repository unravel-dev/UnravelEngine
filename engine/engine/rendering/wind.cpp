#include "wind.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/rendering/ecs/components/wind_component.h>

#include <entt/entity/registry.hpp>

#include <algorithm>
#include <cmath>

namespace unravel
{

namespace
{
/// @p value where it is finite, else @p fallback.
auto finite_or(float value, float fallback) -> float
{
    return std::isfinite(value) ? value : fallback;
}

/// The settings of @p wind in their ranges, its run-time state taken as it is.
auto make_scene_wind(const wind_component& wind) -> scene_wind
{
    scene_wind out;
    const float angle = math::radians(finite_or(wind.direction, 0.0f));
    out.direction = math::vec2(std::cos(angle), std::sin(angle));
    out.speed = std::clamp(finite_or(wind.speed, 0.0f), 0.0f, 40.0f);
    out.gust_strength = std::clamp(finite_or(wind.gust_strength, 0.0f), 0.0f, 1.0f);
    out.gust_size = std::max(finite_or(wind.gust_size, 25.0f), 1.0f);
    out.turbulence = std::clamp(finite_or(wind.turbulence, 0.0f), 0.0f, 1.0f);
    out.time = wind.clock;
    out.previous_time = wind.previous_clock;
    out.gust_offset = wind.gust_offset;
    out.previous_gust_offset = wind.previous_gust_offset;
    return out;
}
} // namespace

auto find_scene_wind(entt::registry& registry) -> scene_wind
{
    for(const auto entity : registry.view<wind_component, active_component>())
    {
        return make_scene_wind(registry.get<wind_component>(entity));
    }
    return {};
}

void advance_scene_winds(entt::registry& registry, float dt)
{
    const float step = std::isfinite(dt) ? std::max(dt, 0.0f) : 0.0f;
    for(const auto entity : registry.view<wind_component, active_component>())
    {
        auto& wind = registry.get<wind_component>(entity);
        const auto settings = make_scene_wind(wind);
        // The frame before is this one's start: the velocity buffer reads the motion between the two. Unwrapped by one
        // step, so a wrap between them is no jump.
        wind.clock = std::fmod(wind.clock + step, WIND_CLOCK_PERIOD);
        wind.previous_clock = wind.clock - step;
        // The gusts roll downwind at the wind's speed, in gust sizes; a gust size changed on the way rescales them.
        const math::vec2 travel = settings.direction * (settings.speed * step / settings.gust_size);
        const math::vec2 rolled = wind.gust_offset + travel;
        const math::vec2 wrapped = rolled - WIND_GUST_PERIOD * math::floor(rolled / WIND_GUST_PERIOD);
        wind.previous_gust_offset = wrapped - travel;
        wind.gust_offset = wrapped;
    }
}

} // namespace unravel
