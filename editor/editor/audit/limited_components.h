#pragma once

#include <audit/limited_features.h>
#include <engine/rendering/ecs/components/assao_component.h>
#include <engine/rendering/ecs/components/bloom_component.h>
#include <engine/rendering/ecs/components/decal_component.h>
#include <engine/rendering/ecs/components/fxaa_component.h>
#include <engine/rendering/ecs/components/gi_component.h>
#include <engine/rendering/ecs/components/gtao_component.h>
#include <engine/rendering/ecs/components/particle_emitter_component.h>
#include <engine/rendering/ecs/components/post_process_material_component.h>
#include <engine/rendering/ecs/components/ssil_component.h>
#include <engine/rendering/ecs/components/ssr_component.h>
#include <engine/rendering/ecs/components/taa_component.h>

namespace unravel
{

/// A component whose work a profile's Allowed Features can turn off.
template<typename Component>
struct limited_component
{
    /// The feature it asks for.
    audit::limited_feature feature{};
    /// Whether a component asks for it as it is set up.
    auto (*asks_for_feature)(const Component&) -> bool = [](const Component&) { return true; };
    /// Whether it changes the image of the camera on its entity, whose own Allowed Features then count too. What other
    /// cameras see as well, such as a decal, does not.
    bool is_camera_effect = true;
};

/// Whether the contacts of @p emitter leave decals. A contact with a scene surface leaves none.
inline auto leaves_collision_decals(const particle_emitter_component& emitter) -> bool
{
    return emitter.get_collision() != ps_soa::collision_mode::none &&
           emitter.get_collide_with() != ps_soa::collision_source::scene_surfaces &&
           emitter.get_collision_decal().enabled;
}

/**
 * @brief Hands @p visit the @ref limited_component of each component a profile can turn off: what the project audit
 * reports and the Inspector says on the component.
 */
template<typename Visit>
void for_each_limited_component(Visit&& visit)
{
    using feature = audit::limited_feature;
    visit(limited_component<gi_component>{feature::global_illumination});
    visit(limited_component<ssr_component>{feature::screen_space_reflections});
    visit(limited_component<ssil_component>{feature::screen_space_indirect_lighting});
    visit(limited_component<gtao_component>{feature::ambient_occlusion});
    visit(limited_component<assao_component>{feature::ambient_occlusion});
    visit(limited_component<bloom_component>{feature::bloom});
    visit(limited_component<decal_component>{.feature = feature::decals, .is_camera_effect = false});
    visit(limited_component<particle_emitter_component>{.feature = feature::collision_decals,
                                                        .asks_for_feature = &leaves_collision_decals,
                                                        .is_camera_effect = false});
    visit(limited_component<post_process_material_component>{feature::post_process_materials});
    visit(limited_component<taa_component>{feature::temporal_anti_aliasing});
    visit(limited_component<fxaa_component>{feature::fxaa});
}

} // namespace unravel
