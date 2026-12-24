#pragma once

#include <engine/rendering/feature_limits.h>

#include <cstdint>
#include <string>

namespace unravel::audit
{

/// A rendering feature a profile's feature limits can turn off, as a component asks for it.
enum class limited_feature : std::uint8_t
{
    global_illumination,
    screen_space_reflections,
    screen_space_indirect_lighting,
    ambient_occlusion,
    bloom,
    decals,
    /// The decals a particle emitter's contacts leave: the Decals limit decides them too.
    collision_decals,
    post_process_materials,
    temporal_anti_aliasing,
    fxaa,
};

/// Whether `limits` let the feature work.
auto is_feature_allowed(const feature_limits& limits, limited_feature feature) -> bool;
/// The settings path of the limit that decides the feature ("graphics/limits/decals").
auto get_feature_setting_path(limited_feature feature) -> const char*;
/// What components of the feature do while the limit turns it off, and why, as the end of a sentence about them
/// ("draw nothing, because ... is off"). `limits_name` names the limits, as a user finds them.
auto get_feature_off_effect(limited_feature feature, bool is_plural, const char* limits_name = "Graphics > Allowed Features")
    -> std::string;

} // namespace unravel::audit
