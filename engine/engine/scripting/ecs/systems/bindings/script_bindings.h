#pragma once

/**
 * @brief Registers @p func with @p registry under its own name, which the C# extern declares too. Expands where
 *        script_glue_common.h is included, for script_internal_call.
 */
#define UNRAVEL_ADD_INTERNAL_CALL(registry, func) (registry).add_internal_call(#func, script_internal_call(func))

namespace unravel
{

/**
 * @brief Registers every internal call the engine's C# scripts declare. It only fills the name-to-function registry
 *        scripts bind against when they load, so it needs no .NET runtime.
 */
void register_script_bindings();

void register_core_runtime_script_bindings();
void register_scene_script_bindings();
void register_entity_script_bindings();
void register_transform_component_script_bindings();
void register_physics_component_script_bindings();
void register_joint_component_script_bindings();
void register_ragdoll_component_script_bindings();
void register_destructible_component_script_bindings();
void register_character_controller_component_script_bindings();
void register_animation_component_script_bindings();
void register_camera_component_script_bindings();
void register_model_component_script_bindings();
void register_particle_emitter_component_script_bindings();
void register_graphics_script_bindings();
void register_text_component_script_bindings();
void register_light_component_script_bindings();
void register_skylight_component_script_bindings();
void register_reflection_probe_component_script_bindings();
void register_submesh_component_script_bindings();
void register_bone_component_script_bindings();
void register_volume_component_script_bindings();
void register_decal_component_script_bindings();
void register_terrain_component_script_bindings();
void register_wind_component_script_bindings();
void register_foliage_component_script_bindings();
void register_dynamic_renderer_script_bindings();
void register_post_process_material_script_bindings();
void register_audio_source_component_script_bindings();
void register_video_player_component_script_bindings();
void register_ui_document_component_script_bindings();
void register_ui_document_script_bindings();
void register_ui_element_script_bindings();
void register_ui_event_script_bindings();
void register_ui_data_model_script_bindings();
void register_assets_script_bindings();
void register_input_script_bindings();
void register_physics_script_bindings();
void register_navigation_script_bindings();
void register_nav_agent_script_bindings();
/// Cancels the path requests scripts still wait for: their tasks end with the domain that awaited them.
void forget_navigation_script_requests();
void register_ik_script_bindings();
void register_ik_component_script_bindings();
void register_gizmos_script_bindings();
void register_saves_script_bindings();

} // namespace unravel
