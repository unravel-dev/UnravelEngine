#pragma once


#include "audio_listener_component.hpp"
#include "audio_source_component.hpp"
#include "camera_component.hpp"
#include "id_component.hpp"
#include "tag_component.hpp"
#include "layer_component.hpp"
#include "light_component.hpp"
#include "model_component.hpp"
#include "animation_component.hpp"
#include "ik_components.hpp"
#include "physics_component.hpp"
#include "character_controller_component.hpp"
#include "joint_component.hpp"
#include "ragdoll_component.hpp"
#include "destructible_component.hpp"
#include "prefab_component.hpp"
#include "reflection_probe_component.hpp"
#include "volume_component.hpp"
#include "test_component.hpp"
#include "transform_component.hpp"
#include "script_component.hpp"
#include "auto_exposure_component.hpp"
#include "bloom_component.hpp"
#include "tonemapping_component.hpp"
#include "fxaa_component.hpp"
#include "taa_component.hpp"
#include "assao_component.hpp"
#include "ssr_component.hpp"
#include "ssil_component.hpp"
#include "gtao_component.hpp"
#include "gi_component.hpp"
#include "fog_component.hpp"
#include "fog_volume_component.hpp"
#include "decal_component.hpp"
#include "post_process_material_component.hpp"
#include "text_component.hpp"
#include "particle_emitter_component.hpp"
#include "line_component.hpp"
#include "trail_component.hpp"
#include "video_player_component.hpp"
#include "terrain_component.hpp"
#include "foliage_component.hpp"
#include "wind_component.hpp"
#include "nav_components.hpp"
#include "../../ui/ecs/components/ui_document_component.hpp"
#include <tuple>

namespace unravel
{

using all_serializeable_components = std::tuple<
    id_component,
    tag_component,
    layer_component,
    prefab_component,
    prefab_id_component,
    transform_component,
    test_component,
    model_component,
    animation_component,
    bone_component,
    submesh_component,
    two_bone_ik_component,
    chain_ik_component,
    look_at_ik_component,
    foot_ik_component,
    spring_bone_component,
    camera_component,
    volume_component,
    auto_exposure_component,
    tonemapping_component,
    assao_component,
    gtao_component,
    bloom_component,
    fxaa_component,
    taa_component,
    ssr_component,
    ssil_component,
    gi_component,
    fog_component,
    fog_volume_component,
    decal_component,
    post_process_material_component,
    light_component,
    skylight_component,
    reflection_probe_component,
    physics_component,
    character_controller_component,
    joint_component,
    ragdoll_component,
    destructible_component,
    audio_source_component,
    audio_listener_component,
    video_player_component,
    text_component,
    particle_emitter_component,
    line_component,
    trail_component,
    terrain_component,
    terrain_heightmap_component,
    terrain_paint_component,
    terrain_flatten_component,
    terrain_noise_component,
    terrain_hole_component,
    foliage_component,
    wind_component,
    nav_mesh_volume_component,
    nav_area_component,
    nav_obstacle_component,
    nav_link_component,
    nav_build_around_component,
    nav_agent_component,
    ui_document_component,
    script_component
    >;

using all_inspectable_components = std::tuple<
    id_component,
    tag_component,
    layer_component,
    prefab_component,
    prefab_id_component,
    transform_component,
    test_component,
    model_component,
    animation_component,
    bone_component,
    submesh_component,
    two_bone_ik_component,
    chain_ik_component,
    look_at_ik_component,
    foot_ik_component,
    spring_bone_component,
    camera_component,
    volume_component,
    auto_exposure_component,
    tonemapping_component,
    assao_component,
    gtao_component,
    bloom_component,
    fxaa_component,
    taa_component,
    ssr_component,
    ssil_component,
    gi_component,
    fog_component,
    fog_volume_component,
    decal_component,
    post_process_material_component,
    light_component,
    skylight_component,
    reflection_probe_component,
    physics_component,
    character_controller_component,
    joint_component,
    ragdoll_component,
    destructible_component,
    audio_source_component,
    audio_listener_component,
    video_player_component,
    text_component,
    particle_emitter_component,
    line_component,
    trail_component,
    terrain_component,
    terrain_heightmap_component,
    terrain_paint_component,
    terrain_flatten_component,
    terrain_noise_component,
    terrain_hole_component,
    foliage_component,
    wind_component,
    nav_mesh_volume_component,
    nav_area_component,
    nav_obstacle_component,
    nav_link_component,
    nav_build_around_component,
    nav_agent_component,
    ui_document_component
    >;

using all_addable_components = std::tuple<
    test_component,
    model_component,
    animation_component,
    two_bone_ik_component,
    chain_ik_component,
    look_at_ik_component,
    foot_ik_component,
    spring_bone_component,
    camera_component,
    volume_component,
    auto_exposure_component,
    tonemapping_component,
    assao_component,
    gtao_component,
    bloom_component,
    fxaa_component,
    taa_component,
    ssr_component,
    ssil_component,
    gi_component,
    fog_component,
    fog_volume_component,
    decal_component,
    post_process_material_component,
    light_component,
    skylight_component,
    reflection_probe_component,
    physics_component,
    character_controller_component,
    joint_component,
    ragdoll_component,
    destructible_component,
    audio_source_component,
    audio_listener_component,
    video_player_component,
    text_component,
    particle_emitter_component,
    line_component,
    trail_component,
    terrain_component,
    terrain_heightmap_component,
    terrain_paint_component,
    terrain_flatten_component,
    terrain_noise_component,
    terrain_hole_component,
    foliage_component,
    wind_component,
    nav_mesh_volume_component,
    nav_area_component,
    nav_obstacle_component,
    nav_link_component,
    nav_build_around_component,
    nav_agent_component,
    ui_document_component
    >;


} // namespace unravel
