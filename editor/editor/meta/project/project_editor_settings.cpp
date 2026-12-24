#include "project_editor_settings.hpp"

#include <fstream>
#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>
#include <serialization/types/string.hpp>
#include <serialization/types/vector.hpp>
#include <engine/meta/assets/asset_handle.hpp>
#include <engine/meta/core/math/quaternion.hpp>
#include <engine/meta/core/math/vector.hpp>
#include <engine/meta/rendering/camera.hpp>

#include <logging/logging.h>

#include <algorithm>
#include <array>
#include <utility>

namespace unravel
{

namespace
{
/// The transform tools by the names a project's file gives them.
constexpr std::array<std::pair<const char*, ImGuizmo::OPERATION>, 5> TRANSFORM_TOOL_NAMES = {{
    {"translate", ImGuizmo::TRANSLATE},
    {"rotate", ImGuizmo::ROTATE},
    {"scale", ImGuizmo::SCALE},
    {"universal", ImGuizmo::UNIVERSAL},
    {"bounds", ImGuizmo::BOUNDS},
}};
} // namespace

REFLECT_INLINE(project_editor_settings::scene_setup)
{
    entt::meta_factory<project_editor_settings::scene_setup>{}
        .type("scene_setup"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "scene_setup"},
            entt::attribute{"pretty_name", "Scene Setup"},
        })
        .data<&project_editor_settings::scene_setup::opened_scene>("opened_scene"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "opened_scene"},
            entt::attribute{"pretty_name", "Opened Scene"},
            entt::attribute{"tooltip", "The scene that was last opened in the editor."},
        });
}

SAVE_INLINE(project_editor_settings::scene_setup)
{
    try_save(ar, ser20::make_nvp("opened_scene", obj.opened_scene));
}

LOAD_INLINE(project_editor_settings::scene_setup)
{
    try_load(ar, ser20::make_nvp("opened_scene", obj.opened_scene));
}

SAVE_INLINE(project_editor_settings::profile_setup)
{
    try_save(ar, ser20::make_nvp("deploy_profile", obj.deploy_profile));
    try_save(ar, ser20::make_nvp("preview_profile", obj.preview_profile));
}

LOAD_INLINE(project_editor_settings::profile_setup)
{
    try_load(ar, ser20::make_nvp("deploy_profile", obj.deploy_profile));
    try_load(ar, ser20::make_nvp("preview_profile", obj.preview_profile));
}

SAVE_INLINE(project_editor_settings::game_view_setup)
{
    try_save(ar, ser20::make_nvp("show_gizmos", obj.show_gizmos));
}

LOAD_INLINE(project_editor_settings::game_view_setup)
{
    try_load(ar, ser20::make_nvp("show_gizmos", obj.show_gizmos));
}

SAVE_INLINE(script_window_state)
{
    try_save(ar, ser20::make_nvp("type_name", obj.type_name));
    try_save(ar, ser20::make_nvp("title", obj.title));
    try_save(ar, ser20::make_nvp("is_open", obj.is_open));
    try_save(ar, ser20::make_nvp("fields", obj.fields));
}

LOAD_INLINE(script_window_state)
{
    try_load(ar, ser20::make_nvp("type_name", obj.type_name));
    try_load(ar, ser20::make_nvp("title", obj.title));
    try_load(ar, ser20::make_nvp("is_open", obj.is_open));
    try_load(ar, ser20::make_nvp("fields", obj.fields));
}

SERIALIZE_INLINE(billboard_gizmos)
{
    try_serialize(ar, ser20::make_nvp("opacity", obj.opacity));
    try_serialize(ar, ser20::make_nvp("size", obj.size));
    try_serialize(ar, ser20::make_nvp("depth_aware", obj.depth_aware));
    try_serialize(ar, ser20::make_nvp("show_camera", obj.show_camera));
    try_serialize(ar, ser20::make_nvp("show_light", obj.show_light));
    try_serialize(ar, ser20::make_nvp("show_reflection_probe", obj.show_reflection_probe));
    try_serialize(ar, ser20::make_nvp("show_audio_source", obj.show_audio_source));
    try_serialize(ar, ser20::make_nvp("show_particle_emitter", obj.show_particle_emitter));
    try_serialize(ar, ser20::make_nvp("show_decal", obj.show_decal));
}

SERIALIZE_INLINE(gizmos_data)
{
    try_serialize(ar, ser20::make_nvp("show_selection_outline", obj.show_selection_outline));
    try_serialize(ar, ser20::make_nvp("show_selection_wireframe", obj.show_selection_wireframe));
    try_serialize(ar, ser20::make_nvp("selection_wireframe_color", obj.selection_wireframe_color));
    try_serialize(ar, ser20::make_nvp("selection_wireframe_thickness", obj.selection_wireframe_thickness));
    try_serialize(ar, ser20::make_nvp("show_camera", obj.show_camera));
    try_serialize(ar, ser20::make_nvp("show_light", obj.show_light));
    try_serialize(ar, ser20::make_nvp("show_reflection_probe", obj.show_reflection_probe));
    try_serialize(ar, ser20::make_nvp("show_volume", obj.show_volume));
    try_serialize(ar, ser20::make_nvp("show_decal", obj.show_decal));
    try_serialize(ar, ser20::make_nvp("show_model_bounds", obj.show_model_bounds));
    try_serialize(ar, ser20::make_nvp("show_model_submesh_bounds", obj.show_model_submesh_bounds));
    try_serialize(ar, ser20::make_nvp("show_text", obj.show_text));
    try_serialize(ar, ser20::make_nvp("show_particle_emitter", obj.show_particle_emitter));
    try_serialize(ar, ser20::make_nvp("show_component_gizmos", obj.show_component_gizmos));
    try_serialize(ar, ser20::make_nvp("show_particle_emitter_bounds", obj.show_particle_emitter_bounds));
    try_serialize(ar, ser20::make_nvp("show_particle_emitter_shape", obj.show_particle_emitter_shape));
    try_serialize(ar, ser20::make_nvp("show_particle_emitter_direction", obj.show_particle_emitter_direction));
    try_serialize(ar, ser20::make_nvp("show_particle_emitter_forces", obj.show_particle_emitter_forces));
    try_serialize(ar, ser20::make_nvp("show_script_gizmos", obj.show_script_gizmos));
    try_serialize(ar, ser20::make_nvp("show_script_gizmos_selected", obj.show_script_gizmos_selected));
    try_serialize(ar, ser20::make_nvp("show_nav_volume", obj.show_nav_volume));
    try_serialize(ar, ser20::make_nvp("show_navigation", obj.show_navigation));
    try_serialize(ar, ser20::make_nvp("show_nav_agent", obj.show_nav_agent));
    try_serialize(ar, ser20::make_nvp("show_nav_agents", obj.show_nav_agents));
}

SERIALIZE_INLINE(gizmo_setup)
{
    try_serialize(ar, ser20::make_nvp("show_gizmos", obj.show_gizmos));
    try_serialize(ar, ser20::make_nvp("billboards", obj.billboards));
    try_serialize(ar, ser20::make_nvp("selection", obj.selection));
}

SERIALIZE_INLINE(view_camera)
{
    try_serialize(ar, ser20::make_nvp("is_kept", obj.is_kept));
    try_serialize(ar, ser20::make_nvp("position", obj.position));
    try_serialize(ar, ser20::make_nvp("rotation", obj.rotation));
    try_serialize(ar, ser20::make_nvp("lens", obj.lens));
}

SERIALIZE_INLINE(snap_steps)
{
    try_serialize(ar, ser20::make_nvp("translation", obj.translation_snap));
    try_serialize(ar, ser20::make_nvp("rotation_degrees", obj.rotation_degree_snap));
    try_serialize(ar, ser20::make_nvp("scale", obj.scale_snap));
}

SERIALIZE_INLINE(view_grid)
{
    try_serialize(ar, ser20::make_nvp("is_shown", obj.is_shown));
    try_serialize(ar, ser20::make_nvp("opacity", obj.opacity));
    try_serialize(ar, ser20::make_nvp("depth_aware", obj.depth_aware));
}

SAVE_INLINE(view_tools)
{
    const auto tool = std::find_if(TRANSFORM_TOOL_NAMES.begin(),
                                   TRANSFORM_TOOL_NAMES.end(),
                                   [&](const auto& entry)
                                   {
                                       return entry.second == obj.operation;
                                   });
    const std::string name = tool != TRANSFORM_TOOL_NAMES.end() ? tool->first : TRANSFORM_TOOL_NAMES.front().first;
    try_save(ar, ser20::make_nvp("transform_tool", name));
    const bool is_local = obj.mode == ImGuizmo::LOCAL;
    try_save(ar, ser20::make_nvp("is_local", is_local));
    try_save(ar, ser20::make_nvp("snap", obj.snap));
}

LOAD_INLINE(view_tools)
{
    std::string name;
    try_load(ar, ser20::make_nvp("transform_tool", name));
    const auto tool = std::find_if(TRANSFORM_TOOL_NAMES.begin(),
                                   TRANSFORM_TOOL_NAMES.end(),
                                   [&](const auto& entry)
                                   {
                                       return name == entry.first;
                                   });
    obj.operation = tool != TRANSFORM_TOOL_NAMES.end() ? tool->second : TRANSFORM_TOOL_NAMES.front().second;
    bool is_local = true;
    try_load(ar, ser20::make_nvp("is_local", is_local));
    obj.mode = is_local ? ImGuizmo::LOCAL : ImGuizmo::WORLD;
    try_load(ar, ser20::make_nvp("snap", obj.snap));
}

SERIALIZE_INLINE(scene_view_setup)
{
    try_serialize(ar, ser20::make_nvp("camera", obj.camera));
    try_serialize(ar, ser20::make_nvp("fly_speed", obj.fly_speed));
    try_serialize(ar, ser20::make_nvp("is_handle_at_center", obj.is_handle_at_center));
    try_serialize(ar, ser20::make_nvp("tools", obj.tools));
    try_serialize(ar, ser20::make_nvp("grid", obj.grid));
}

REFLECT(project_editor_settings)
{
    entt::meta_factory<project_editor_settings>{}
        .type("project_editor_settings"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "project_editor_settings"},
            entt::attribute{"category", "EDITOR"},
            entt::attribute{"pretty_name", "Project Editor Settings"},
        })
        .data<&project_editor_settings::scene>("scene"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "scene"},
            entt::attribute{"pretty_name", "Scene"},
        });
}

SAVE(project_editor_settings)
{
    try_save(ar, ser20::make_nvp("scene", obj.scene));
    try_save(ar, ser20::make_nvp("profiles", obj.profiles));
    try_save(ar, ser20::make_nvp("gizmos", obj.gizmos));
    try_save(ar, ser20::make_nvp("scene_view", obj.scene_view));
    try_save(ar, ser20::make_nvp("game_view", obj.game_view));
    try_save(ar, ser20::make_nvp("script_windows", obj.script_windows));
}
SAVE_INSTANTIATE(project_editor_settings, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(project_editor_settings, ser20::oarchive_binary_t);

LOAD(project_editor_settings)
{
    try_load(ar, ser20::make_nvp("scene", obj.scene));
    try_load(ar, ser20::make_nvp("profiles", obj.profiles));
    try_load(ar, ser20::make_nvp("gizmos", obj.gizmos));
    try_load(ar, ser20::make_nvp("scene_view", obj.scene_view));
    try_load(ar, ser20::make_nvp("game_view", obj.game_view));
    // A file without the list keeps no windows.
    try_load(ar, ser20::make_nvp("script_windows", obj.script_windows));
}
LOAD_INSTANTIATE(project_editor_settings, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(project_editor_settings, ser20::iarchive_binary_t);

void save_to_file(const std::string& absolute_path, const project_editor_settings& obj)
{
    std::ofstream stream(absolute_path);
    if(stream.good())
    {
        try
        {
            auto ar = ser20::create_oarchive_associative(stream);
            try_save(ar, ser20::make_nvp("settings", obj));
        }
        catch(const std::exception& e)
        {
            APPLOG_WARNING("Failed to save project editor settings {}", absolute_path);
        }
    }
}

auto load_from_file(const std::string& absolute_path, project_editor_settings& obj) -> bool
{
    std::ifstream stream(absolute_path);
    if(stream.good())
    {
        try
        {
            auto ar = ser20::create_iarchive_associative(stream);
            return try_load(ar, ser20::make_nvp("settings", obj));
        }
        catch(const std::exception& e)
        {
            APPLOG_WARNING("Failed to load project editor settings {}", absolute_path);
        }
    }

    return false;
}

} // namespace unravel
