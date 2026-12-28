#include "header_panel.h"
#include "../panel.h"
#include "../panel_toolbar.h"
#include "../panels_defs.h"
#include "../mcp_panel/mcp_status.h"
#include "editor/imgui/integration/fonts/icons/icons_material_design_icons.h"

#include <editor/editing/editing_manager.h>
#include <editor/editing/editor_actions.h>
#include <editor/editing/script_commands.h>
#include <editor/editing/prefab_bake.h>
#include <editor/shortcuts.h>
#include <editor/imgui/integration/imgui_context_menu_style.h>
#include <editor/system/mcp_manager.h>
#include <editor/system/project_manager.h>
#include <editor/system/version_manager.h>
#include <editor/imgui/integration/imgui_style.h>
#include <editor/assets/asset_watcher.h>

#include <engine/input/input.h>
#include <engine/assets/asset_manager.h>
#include <engine/defaults/defaults.h>
#include <engine/ecs/ecs.h>
#include <engine/events.h>
#include <engine/play_mode.h>
#include <engine/meta/ecs/entity.hpp>
#include <engine/rendering/renderer.h>
#include <engine/saves/preferences.h>
#include <engine/saves/save_slots.h>
#include <engine/settings/boot_config.h>
#include <editor/hub/panels/profile_labels.h>
#include <editor/hub/panels/project_settings_panel/project_settings_panel.h>
#include <engine/scripting/ecs/systems/script_system.h>
#include <engine/threading/threader.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <iterator>
#include <string>
#include <simulation/simulation.h>
#include <version/version.h>

#include <editor/imgui/integration/imgui_messagebox.h>
#include <editor/imgui/integration/imgui_notify.h>
#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>
#include <engine/engine.h>


namespace unravel
{

namespace
{
constexpr ImU32 HEADER_PLAYING_COLOR = IM_COL32(46, 125, 50, 255);
constexpr ImU32 HEADER_PAUSED_COLOR = IM_COL32(178, 106, 20, 255);
constexpr ImU32 HEADER_DEBUGGER_ATTACHED_COLOR = IM_COL32(90, 220, 90, 255);
constexpr float HEADER_TITLE_SCENE_ALPHA = 0.5f;
// Sizes are in units of the font size, so the header follows the UI scale of the editor.
constexpr float HEADER_TITLE_MARGIN = 2.0f;
constexpr float HEADER_PLAY_STATE_LINE_HEIGHT = 0.12f;
constexpr float HEADER_POPUP_SLIDER_WIDTH = 11.0f;
constexpr const char* HEADER_TITLE_SEPARATOR = "  /  ";
constexpr float HEADER_TIME_SCALE_MAX = 3.0f;
constexpr float HEADER_TIME_SCALE_DEFAULT = 1.0f;
// Half a step of the two decimals the time scale is shown with.
constexpr float HEADER_TIME_SCALE_TOLERANCE = 0.005f;
constexpr std::array<float, 6> HEADER_TIME_SCALE_PRESETS = {0.1f, 0.25f, 0.5f, 1.0f, 2.0f, 3.0f};
constexpr int HEADER_MAX_FPS_LIMIT = 240;
// 0 is uncapped.
constexpr std::array<int, 6> HEADER_MAX_FPS_PRESETS = {0, 30, 60, 120, 144, 240};
// The MCP state at the right end of the menu bar: a dot and a label on a button as tall as most of
// the bar. Sizes in units of the font size.
constexpr const char* HEADER_MCP_LABEL = "MCP";
constexpr float HEADER_MCP_PADDING_X = 0.5f;
constexpr float HEADER_MCP_DOT_RADIUS = 0.24f;
constexpr float HEADER_MCP_DOT_GAP = 0.4f;
constexpr float HEADER_MCP_HEIGHT_SHARE = 0.8f;
constexpr float HEADER_MCP_ROUNDING = 0.3f;
constexpr ImU32 HEADER_MCP_HOVERED_COLOR = IM_COL32(255, 255, 255, 26);

/// The menus of the menu bar a script's [MenuItem] path can name; its items go at their ends.
constexpr std::array<const char*, 7> HEADER_BUILTIN_MENUS = {"File", "Edit", "Deploy", "Build", "Developer", "Windows", "Help"};

/// The segments of a menu item's path.
auto split_header_menu_path(const std::string& path) -> std::vector<std::string>
{
    std::vector<std::string> segments;
    size_t start = 0;
    while(start <= path.size())
    {
        const size_t slash = std::min(path.find('/', start), path.size());
        segments.push_back(path.substr(start, slash - start));
        start = slash + 1;
    }
    return segments;
}

/// The scripts' menu items under menu @p menu, by priority, then path.
auto get_header_script_items(rtti::context& ctx, const std::string& menu) -> std::vector<const script_commands::command*>
{
    std::vector<const script_commands::command*> items;
    for(const auto& cmd : script_commands::get_commands(ctx))
    {
        if(cmd.kind == script_system::script_command_kind::menu_item && split_header_menu_path(cmd.path).front() == menu)
        {
            items.push_back(&cmd);
        }
    }
    std::stable_sort(items.begin(),
                     items.end(),
                     [](const script_commands::command* a, const script_commands::command* b)
                     {
                         return a->priority != b->priority ? a->priority < b->priority : a->path < b->path;
                     });
    return items;
}

/// Draws @p items, whose path segments before @p depth name the menus open now; a deeper segment opens a submenu at
/// the place of its first item.
void draw_header_script_items(rtti::context& ctx,
                              const std::vector<const script_commands::command*>& items,
                              size_t depth,
                              const std::string& refusal)
{
    std::vector<std::string> drawn_submenus;
    for(const auto* cmd : items)
    {
        const auto segments = split_header_menu_path(cmd->path);
        if(segments.size() == depth + 1)
        {
            ImGui::PushID(cmd->id.c_str());
            if(ImGui::MenuItem(cmd->label.c_str(), nullptr, false, refusal.empty()))
            {
                const auto selection = cmd->takes_selection
                                           ? ctx.get_cached<editing_manager>().try_get_selections_as_copy<entt::handle>()
                                           : std::vector<entt::handle>{};
                script_commands::queue_run(ctx, cmd->id, selection);
            }
            ImGui::SetItemTooltipEx("%s",
                                    !refusal.empty()        ? refusal.c_str()
                                    : !cmd->summary.empty() ? cmd->summary.c_str()
                                                            : "A command of the project's scripts.");
            ImGui::PopID();
            continue;
        }
        const auto& submenu = segments[depth];
        if(std::find(drawn_submenus.begin(), drawn_submenus.end(), submenu) != drawn_submenus.end())
        {
            continue;
        }
        drawn_submenus.push_back(submenu);
        if(ImGui::BeginMenu(submenu.c_str()))
        {
            std::vector<const script_commands::command*> inside;
            std::copy_if(items.begin(),
                         items.end(),
                         std::back_inserter(inside),
                         [&](const script_commands::command* other)
                         {
                             const auto other_segments = split_header_menu_path(other->path);
                             return other_segments.size() > depth + 1 && other_segments[depth] == submenu;
                         });
            draw_header_script_items(ctx, inside, depth + 1, refusal);
            ImGui::EndMenu();
        }
    }
}

/// The scripts' items of the built-in menu @p menu, after a separator at its end.
void draw_header_script_menu_end(rtti::context& ctx, const char* menu)
{
    const auto items = get_header_script_items(ctx, menu);
    if(items.empty())
    {
        return;
    }
    ImGui::Separator();
    draw_header_script_items(ctx, items, 1, script_commands::get_refusal(ctx));
}

/// The menus the scripts' menu items name that the menu bar does not have, by name.
void draw_header_script_menus(rtti::context& ctx)
{
    std::vector<std::string> menus;
    for(const auto& cmd : script_commands::get_commands(ctx))
    {
        if(cmd.kind != script_system::script_command_kind::menu_item)
        {
            continue;
        }
        auto menu = split_header_menu_path(cmd.path).front();
        const bool is_builtin = std::any_of(HEADER_BUILTIN_MENUS.begin(),
                                            HEADER_BUILTIN_MENUS.end(),
                                            [&](const char* builtin)
                                            {
                                                return menu == builtin;
                                            });
        if(!is_builtin && std::find(menus.begin(), menus.end(), menu) == menus.end())
        {
            menus.push_back(std::move(menu));
        }
    }
    std::sort(menus.begin(), menus.end());
    for(const auto& menu : menus)
    {
        if(ImGui::BeginMenu(menu.c_str()))
        {
            draw_header_script_items(ctx, get_header_script_items(ctx, menu), 1, script_commands::get_refusal(ctx));
            ImGui::EndMenu();
        }
    }
}

void draw_script_mode_items()
{
    const bool is_debug_mode = script_system::get_script_debug_mode();
    if(ImGui::MenuItem(ICON_MDI_BUG_CHECK " Debug", nullptr, is_debug_mode))
    {
        editor_actions::set_script_debug_mode(true);
    }
    ImGui::SetItemTooltipEx("%s",
                            "Debug mode enables C# debugging\n"
                            "but reduces C# performance.\n"
                            "Switching to Debug mode will recompile\n"
                            "and reload all scripts.");
    if(ImGui::MenuItem(ICON_MDI_BUG " Release", nullptr, !is_debug_mode))
    {
        editor_actions::set_script_debug_mode(false);
    }
    ImGui::SetItemTooltipEx("%s",
                            "Release mode disables C# debugging\n"
                            "but improves C# performance.\n"
                            "Switching to Release mode will recompile\n"
                            "and reload all scripts.");
}

/// The open scene, or the prefab in prefab mode, with a star while it has unsaved changes.
auto make_scene_title(rtti::context& ctx) -> std::string
{
    auto& em = ctx.get_cached<editing_manager>();
    if(em.is_prefab_mode())
    {
        return em.edited_prefab.name() + (em.has_unsaved_prefab_changes() ? "*" : "");
    }
    std::string name = em.get_active_scene(ctx)->source.name();
    if(name.empty())
    {
        name = "Untitled";
    }
    if(em.has_unsaved_changes())
    {
        name.append("*");
    }
    return name;
}

auto is_time_scale_at(float time_scale, float value) -> bool
{
    return std::abs(time_scale - value) < HEADER_TIME_SCALE_TOLERANCE;
}

void draw_time_scale_popup(simulation& sim, float time_scale)
{
    ImGui::SeparatorText("Time Scale");
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * HEADER_POPUP_SLIDER_WIDTH);
    if(ImGui::KnobSliderScalarT("##time_scale_slider", &time_scale, 0.0f, HEADER_TIME_SCALE_MAX, "%.2fx"))
    {
        sim.set_time_scale(time_scale);
    }
    for(const float preset : HEADER_TIME_SCALE_PRESETS)
    {
        const std::string name = fmt::format("{}x", preset);
        if(ImGui::MenuItem(name.c_str(), nullptr, is_time_scale_at(time_scale, preset)))
        {
            sim.set_time_scale(preset);
        }
    }
}

auto make_max_fps_name(int max_fps) -> std::string
{
    return max_fps <= 0 ? std::string("Uncapped") : fmt::format("{} FPS", max_fps);
}

/// As many zeros as the highest limit has digits: the limit changes while its slider is dragged, and a changing width
/// would move the whole right aligned group.
auto make_widest_max_fps_name() -> std::string
{
    const std::string zeros(std::to_string(HEADER_MAX_FPS_LIMIT).size(), '0');
    return zeros + " FPS";
}

void set_max_fps(simulation& sim, int max_fps)
{
    sim.set_max_fps(static_cast<uint32_t>(max_fps < 0 ? 0 : max_fps));
}

/// The renderer a profile's builds start with: Android's player renders with Vulkan, the browser player with
/// WebGPU (OpenGL ES, which runs WebGL 2, for a WebGL 2 only profile), and a desktop build with the one its settings
/// prefer on this platform.
auto get_profile_renderer(const settings_profile& profile, const settings& profile_settings) -> bgfx::RendererType::Enum
{
    switch(profile.platform)
    {
        case target_platform::android:
            return bgfx::RendererType::Vulkan;
        case target_platform::web:
            return profile.web.graphics == web_graphics::webgl2 ? bgfx::RendererType::OpenGLES
                                                                 : bgfx::RendererType::WebGPU;
        case target_platform::desktop:
        default:
            return preferred_renderer_to_gfx_type(profile_settings.graphics.renderer.get_for_current_platform());
    }
}

void draw_frame_pacing_popup(renderer& rend, simulation& sim, bool is_vsync_on, int max_fps)
{
    ImGui::SeparatorText("Presentation");
    if(ImGui::MenuItem("VSync", nullptr, is_vsync_on))
    {
        rend.set_vsync(!is_vsync_on);
    }
    ImGui::SetItemTooltipEx("%s", "Wait for the display before presenting a frame");
    ImGui::SeparatorText("Max FPS");
    const char* max_fps_format = (max_fps <= 0) ? "Uncapped" : "%d FPS";
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * HEADER_POPUP_SLIDER_WIDTH);
    if(ImGui::KnobSliderScalarT("##max_fps_slider", &max_fps, 0, HEADER_MAX_FPS_LIMIT, max_fps_format, ImGuiSliderFlags_AlwaysClamp))
    {
        set_max_fps(sim, max_fps);
    }
    for(const int preset : HEADER_MAX_FPS_PRESETS)
    {
        if(ImGui::MenuItem(make_max_fps_name(preset).c_str(), nullptr, preset == max_fps))
        {
            set_max_fps(sim, preset);
        }
    }
}

/// An editor action that deletes game data: the game data delete actions of editor_actions.
using game_data_delete_action = auto (*)(rtti::context&, uint32_t&, std::string*) -> bool;

/// Asks before @p remove deletes game data, with @p title and @p message.
void confirm_game_data_delete(const char* title, const std::string& message, game_data_delete_action remove)
{
    ImBox::ShowDeleteConfirmation(title,
                                  message,
                                  [remove](ImBox::ModalResult result)
                                  {
                                      if(result != ImBox::ModalResult::Delete)
                                      {
                                          return;
                                      }
                                      auto& ctx = engine::context();
                                      uint32_t job{};
                                      std::string error;
                                      if(!remove(ctx, job, &error))
                                      {
                                          ImBox::ShowError("Game data not deleted", error);
                                          return;
                                      }
                                      // Nobody waits for the delete here, so the queue logs it if it fails.
                                      if(job != 0)
                                      {
                                          ctx.get_cached<user_file_queue>().forget(job);
                                      }
                                  });
}

/// Edit > Game Data: the folder the game keeps its preferences and saves in, and their deletes, which wait for edit
/// mode.
void draw_header_game_data_menu(rtti::context& ctx)
{
    if(!ImGui::BeginMenu("Game Data"))
    {
        return;
    }
    const bool has_project = ctx.get_cached<project_manager>().has_open_project();
    const bool is_playing = ctx.get_cached<play_mode>().is_active();
    if(ImGui::MenuItem("Open Folder", nullptr, false, has_project))
    {
        std::string error;
        if(!editor_actions::open_game_data_folder(ctx, &error))
        {
            ImBox::ShowError("Folder not opened", error);
        }
    }
    ImGui::SetItemTooltipEx("%s",
                            "Shows the folder the game keeps its preferences and saves in. The game deployed for "
                            "this computer uses the same folder.");
    ImGui::Separator();
    const bool can_delete = has_project && !is_playing;
    const char* stop_play_tooltip = "Stop play to delete the game data.";
    if(ImGui::MenuItem("Delete Preferences...", nullptr, false, can_delete))
    {
        confirm_game_data_delete(
            "Delete the game's preferences?",
            fmt::format("Delete the preferences the game keeps in {}? Scripts read their defaults again, also in the "
                        "game deployed for this computer, which uses the same file.\n\nThis cannot be undone.",
                        fs::to_utf8_string(ctx.get_cached<preferences>().get_file())),
            &editor_actions::delete_game_preferences);
    }
    ImGui::SetItemTooltipEx("%s",
                            is_playing ? stop_play_tooltip
                                       : "Deletes the values scripts keep with Preferences, so the game starts with "
                                         "its defaults.");
    if(ImGui::MenuItem("Delete Saves...", nullptr, false, can_delete))
    {
        confirm_game_data_delete(
            "Delete the game's saves?",
            fmt::format("Delete every save slot in {}? The game deployed for this computer uses the same folder."
                        "\n\nThis cannot be undone.",
                        fs::to_utf8_string(save_slots::get_folder())),
            &editor_actions::delete_game_saves);
    }
    ImGui::SetItemTooltipEx("%s",
                            is_playing ? stop_play_tooltip
                                       : "Deletes every save slot scripts wrote with Saves, so the game starts as on "
                                         "its first run.");
    ImGui::EndMenu();
}
} // namespace

header_panel::header_panel(imgui_panels* parent) : parent_(parent)
{
}

void header_panel::draw_menubar_child(rtti::context& ctx)
{
    ImGuiWindowFlags header_flags = ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoTitleBar |
                                    ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar |
                                    ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_MenuBar;
    ImGui::BeginChild("HEADER_menubar", ImVec2(0, ImGui::GetFrameHeight()), false, header_flags);

    // Draw menu bar.
    if(ImGui::BeginMenuBar())
    {
        if(ImGui::BeginMenu("File"))
        {
            if(ImGui::MenuItem("New Scene", ImGui::GetKeyCombinationName(shortcuts::new_scene).c_str()))
            {
                editor_actions::new_scene(ctx);
            }

            if(ImGui::MenuItem("Open Scene", ImGui::GetKeyCombinationName(shortcuts::open_scene).c_str()))
            {
                editor_actions::open_scene(ctx);
            }

            if(ImGui::MenuItem("Save Scene...", ImGui::GetKeyCombinationName(shortcuts::save_scene).c_str()))
            {
                editor_actions::save_scene(ctx);
            }

            if(ImGui::MenuItem("Save Scene As", ImGui::GetKeyCombinationName(shortcuts::save_scene_as).c_str()))
            {
                editor_actions::save_scene_as(ctx);
            }

            if(ImGui::MenuItem("Restart Editor", nullptr))
            {
                editor_actions::restart_editor(ctx);
            }

            if(ImGui::MenuItem("Reload Project", nullptr))
            {
                editor_actions::reload_project(ctx);
            }

            if(ImGui::MenuItem("Close Project", nullptr))
            {
                editor_actions::close_project(ctx);
            }
            draw_header_script_menu_end(ctx, "File");
            ImGui::EndMenu();
        }

        if(ImGui::BeginMenu("Edit"))
        {
            auto& em = ctx.get_cached<editing_manager>();
            auto undo = em.can_undo() ? "Undo*" : "Undo";
            auto redo = em.can_redo() ? "Redo*" : "Redo";
            if(ImGui::MenuItem(undo, ImGui::GetKeyCombinationName(shortcuts::undo).c_str()))
            {
                em.undo();
            }

            if(ImGui::MenuItem(redo, ImGui::GetKeyCombinationName(shortcuts::redo).c_str()))
            {
                em.redo();
            }

            if(ImGui::MenuItem("Undo History", ImGui::GetKeyCombinationName(shortcuts::undo_history).c_str()))
            {
                parent_->get_undo_redo_panel().show(true);
            }

            ImGui::Separator();
            const auto selections = em.try_get_selections_as_copy<entt::handle>();
            const entt::handle anchor = selections.empty() ? entt::handle{} : selections.back();
            entity_panel::draw_clipboard_menu_items(ctx, selections, anchor);
            if(ImGui::MenuItemIcon(ICON_MDI_DELETE, "Delete", ImGui::GetKeyName(shortcuts::delete_item), !selections.empty()))
            {
                parent_->get_scene_panel().delete_entities(selections);
            }
            if(ImGui::MenuItemIcon(ICON_MDI_SELECT_ALL,
                                   "Select All",
                                   ImGui::GetKeyCombinationName(shortcuts::select_all).c_str()))
            {
                entity_panel::select_all_entities(ctx);
            }
            ImGui::SetItemTooltipEx("Selects every entity of the scene.");
            ImGui::Separator();

            if(ImGui::MenuItem("Editor Settings..."))
            {
                parent_->get_editor_settings_panel().show(true);
            }

            if(ImGui::MenuItem("Project Settings..."))
            {
                parent_->get_project_settings_panel().show(true, "{}");
            }
            ImGui::Separator();
            draw_header_game_data_menu(ctx);

            draw_header_script_menu_end(ctx, "Edit");
            ImGui::EndMenu();
        }

        if(ImGui::BeginMenu("Deploy"))
        {
            if(ImGui::MenuItem("Deploy Project"))
            {
                editor_actions::open_deploy_window(ctx);
            }

            draw_header_script_menu_end(ctx, "Deploy");
            ImGui::EndMenu();
        }

        if(ImGui::BeginMenu("Build"))
        {
            if(ImGui::MenuItem(ICON_MDI_REFLECT_HORIZONTAL " Build Reflection Captures"))
            {
                const auto count = editor_actions::rebuild_reflection_probes(ctx, true);
                ImGui::PushNotification(ImGuiToast(ImGuiToastType_Info,
                                                   2000,
                                                   "Rebuilding %zu reflection probe(s)",
                                                   count));
            }
            ImGui::SetItemTooltip(
                "Force all reflection probes in loaded scenes to rebuild their cubemaps.\n"
                "Use after editing environment or static geometry.");

            ImGui::Separator();

            auto& em = ctx.get_cached<editing_manager>();
            if(ImGui::MenuItem("Auto Rebuild Reflection Probes", nullptr, em.auto_rebuild_reflection_probes))
            {
                em.auto_rebuild_reflection_probes = !em.auto_rebuild_reflection_probes;
            }
            ImGui::SetItemTooltip(
                "When enabled, reflection probes are automatically refreshed whenever the scene is\n"
                "modified (moving objects, editing materials, etc). Disable for large scenes where the\n"
                "background bakes become noticeable; use the Build menu to rebuild manually instead.");
            ImGui::Separator();
            if(ImGui::MenuItem("Migrate Prefabs"))
            {
                ImBox::ShowConfirmation(
                    "Migrate Prefabs?",
                    "Re-saves every prefab and scene in the project in the current format - nested\n"
                    "prefabs first, then the prefabs that contain them, then scenes. Files already in\n"
                    "the current format are rewritten unchanged.",
                    [](ImBox::ModalResult answer)
                    {
                        if(!ImBox::IsConfirmation(answer))
                        {
                            return;
                        }
                        auto& ctx = engine::context();
                        size_t total = 0;
                        const auto written = editor_actions::migrate_prefabs(ctx, &total);
                        ImGui::PushNotification(ImGuiToast(written == total ? ImGuiToastType_Success : ImGuiToastType_Warning,
                                                           4000,
                                                           "Migrated %zu of %zu prefab(s) and scene(s).",
                                                           written,
                                                           total));
                    });
            }
            ImGui::SetItemTooltip(
                "Re-save every prefab and scene in the project in the current format.\n"
                "Nested prefabs are written before the prefabs that contain them, scenes last.");
            if(ImGui::MenuItem("Migrate Color Spaces (Project)"))
            {
                editor_actions::migrate_texture_color_spaces("app:/");
            }
            ImGui::SetItemTooltip(
                "One-time: tag the textures referenced by material slots with their authored color\n"
                "space (base color / emissive = sRGB, data maps = linear), tag normal maps as normal\n"
                "maps, which compile to two channels, and recompile the changed ones.");
            draw_header_script_menu_end(ctx, "Build");
            ImGui::EndMenu();
        }

        if(ImGui::BeginMenu("Developer"))
        {
            auto& pm = ctx.get_cached<project_manager>();
            if(ImGui::MenuItem("Regenerate Agent Files", nullptr, false, pm.has_open_project()))
            {
                if(pm.regenerate_agent_files())
                {
                    ImGui::PushNotification(ImGuiToast(ImGuiToastType_Success,
                                                       3000,
                                                       "Regenerated the project's agent files."));
                }
                else
                {
                    ImGui::PushNotification(ImGuiToast(ImGuiToastType_Error,
                                                       4000,
                                                       "Failed to regenerate agent files. Check the log."));
                }
            }
            ImGui::SetItemTooltip(
                "Overwrite .agents/UNRAVEL.md in the open project, and add an AGENTS.md if it has none.\n"
                "Opening a project does the same, so this is only needed to restore deleted files.");

            if(ImGui::BeginMenu("Assets"))
            {
                if(ImGui::MenuItem("Validate Prefab Graph"))
                {
                    const auto report = validate_prefab_graph(ctx);
                    if(report.is_valid())
                    {
                        ImGui::PushNotification(
                            ImGuiToast(ImGuiToastType_Success,
                                       4000,
                                       "Prefab graph is buildable.\n%zu assets, %zu with nesting, "
                                       "deepest nesting %zu.",
                                       report.asset_count,
                                       report.nesting_count,
                                       report.max_depth));
                    }
                    else
                    {
                        ImGui::PushNotification(ImGuiToast(ImGuiToastType_Error,
                                                           6000,
                                                           "%zu asset(s) take part in a prefab "
                                                           "nesting cycle. See the log.",
                                                           report.cyclic_ids.size()));
                    }
                }
                ImGui::SetItemTooltip(
                    "Check that every prefab and scene can be ordered for a build.\n"
                    "A prefab instancing another must be built after it, so a cycle -\n"
                    "A inside B inside A - has no valid order and is reported here.\n"
                    "Read-only: nothing is written.");

                if(ImGui::BeginMenu("Regenerate"))
                {
                    if(ImGui::MenuItem("Meta(Engine)"))
                    {
                        auto& am = ctx.get_cached<asset_watcher>();
                        am.recreate_meta_files(ctx, "engine:/");
                    }
                    if(ImGui::MenuItem("Meta(Editor)"))
                    {
                        auto& am = ctx.get_cached<asset_watcher>();
                        am.recreate_meta_files(ctx, "editor:/");
                    }
                    ImGui::EndMenu();
                }

                if(ImGui::BeginMenu("Recompile"))
                {
                    if(ImGui::BeginMenu("Shaders"))
                    {
                        if(ImGui::MenuItem("Shaders (Engine)"))
                        {
                            editor_actions::recompile_shaders("engine:/");
                        }

                        if(ImGui::MenuItem("Shaders (Editor)"))
                        {
                            editor_actions::recompile_shaders("editor:/");
                        }

                        if(ImGui::MenuItem("Shaders (Project)"))
                        {
                            editor_actions::recompile_shaders("app");
                        }
                        ImGui::EndMenu();
                    }
                    if(ImGui::BeginMenu("Textures"))
                    {
                        if(ImGui::MenuItem("Textures (Engine)"))
                        {
                            editor_actions::recompile_textures("engine:/");
                        }

                        if(ImGui::MenuItem("Textures (Editor)"))
                        {
                            editor_actions::recompile_textures("editor:/");
                        }

                        if(ImGui::MenuItem("Textures (Project)"))
                        {
                            editor_actions::recompile_textures("app:/");
                        }

                        ImGui::EndMenu();
                    }

                    if(ImGui::BeginMenu("Meshes"))
                    {
                        if(ImGui::MenuItem("Meshes (Engine)"))
                        {
                            editor_actions::recompile_meshes("engine:/");
                        }
                        if(ImGui::MenuItem("Meshes (Editor)"))
                        {
                            editor_actions::recompile_meshes("editor:/");
                        }
                        if(ImGui::MenuItem("Meshes (Project)"))
                        {
                            editor_actions::recompile_meshes("app:/");
                        }
                        ImGui::EndMenu();
                    }

                    if(ImGui::MenuItem("UI", ImGui::GetKeyCombinationName(shortcuts::recompile_ui).c_str()))
                    {
                        editor_actions::recompile_ui();
                    }


                    if(ImGui::BeginMenu("Scripts"))
                    {
                        if(ImGui::MenuItem("Scripts (Engine)"))
                        {
                            editor_actions::recompile_scripts("engine:/");
                        }

                        if(ImGui::MenuItem("Scripts (Editor)"))
                        {
                            editor_actions::recompile_scripts("editor:/");
                        }

                        if(ImGui::MenuItem("Scripts (Project)"))
                        {
                            editor_actions::recompile_scripts("app:/");
                        }
                        ImGui::EndMenu();
                    }

                    if(ImGui::BeginMenu("All"))
                    {
                        if(ImGui::MenuItem("All (Engine)"))
                        {
                            editor_actions::recompile_all("engine:/");
                        }
                        if(ImGui::MenuItem("All (Editor)"))
                        {
                            editor_actions::recompile_all("editor:/");
                        }
    
                        if(ImGui::MenuItem("All (Project)"))
                        {
                            editor_actions::recompile_all("app:/");
                        }
                        ImGui::EndMenu();
                    }

                    ImGui::EndMenu();
                }
                ImGui::EndMenu();
            }

            

            if(ImGui::BeginMenu("Crash"))
            {
                if(ImGui::MenuItem("Abort"))
                {
                    std::abort();
                }
                if(ImGui::MenuItem("Terminate"))
                {
                    std::terminate();
                }
                if(ImGui::MenuItem("Segmentation Fault"))
                {
                    *(volatile int*)0 = 0;
                }
                ImGui::EndMenu();
            }

            draw_header_script_menu_end(ctx, "Developer");
            ImGui::EndMenu();
        }
        draw_header_script_menus(ctx);
        if(ImGui::BeginMenu("Windows"))
        {
            if(ImGui::MenuItem("Style"))
            {
                parent_->get_style_panel().show(true);
            }
            if(ImGui::MenuItem("Layouts"))
            {
                parent_->get_layout_panel().focus();
            }
            if(ImGui::MenuItem("Animation Controller"))
            {
                parent_->get_animation_panel().show(true);
            }
            if(ImGui::MenuItem("Material Graph"))
            {
                parent_->get_material_graph_panel().show(true);
            }
            if(ImGui::MenuItem("MCP Server"))
            {
                parent_->get_mcp_panel().show(true);
            }
            if(ImGui::MenuItem("Navigation"))
            {
                parent_->get_navigation_panel().show(true);
            }
            if(ImGui::MenuItem("Packages"))
            {
                parent_->get_packages_panel().show(true);
            }
            if(ImGui::MenuItem("Project Audit"))
            {
                parent_->get_audit_panel().show(true);
            }
            if(ImGui::MenuItem("Profiler"))
            {
                parent_->get_profiler_timeline_panel().show(true);
            }

            draw_header_script_menu_end(ctx, "Windows");
            ImGui::EndMenu();
        }

        if(ImGui::BeginMenu("Help"))
        {
            if(ImGui::MenuItem("Check for Updates..."))
            {
                auto& vm = ctx.get_cached<version_manager>();
                vm.check_for_update_async();
            }
            ImGui::Separator();
            if(ImGui::MenuItem("About"))
            {
                about_window_.open();
            }

            draw_header_script_menu_end(ctx, "Help");
            ImGui::EndMenu();
        }

        // Right after the last menu, the cursor marks where the menus end.
        const float menus_end_x = ImGui::GetCursorScreenPos().x;
        const float status_min_x = draw_mcp_status(ctx);
        draw_title(ctx, menus_end_x, status_min_x);
        ImGui::EndMenuBar();
    }

    // A focused Animation Controller or Material Graph window undoes, redoes and saves its own document.
    const bool edits_controller = parent_->get_animation_panel().is_focused() || parent_->get_material_graph_panel().is_focused();
    // While the game plays with the keyboard (its panel focused), its keys are the game's: Ctrl+Z is not an undo.
    const bool game_has_keyboard =
        editor_actions::get_play_state(ctx).is_active && ctx.get_cached<input_system>().manager.is_input_allowed();
    if(!ImGui::IsAnyItemActive() && !game_has_keyboard)
    {
        if(ImGui::IsCombinationKeyPressed(shortcuts::new_scene))
        {
            editor_actions::new_scene(ctx);
        }
        else if(ImGui::IsCombinationKeyPressed(shortcuts::open_scene))
        {
            editor_actions::open_scene(ctx);
        }
        else if(ImGui::IsCombinationKeyPressed(shortcuts::save_scene_as))
        {
            editor_actions::save_scene_as(ctx);
        }
        else if(!edits_controller && ImGui::IsCombinationKeyPressed(shortcuts::save_scene))
        {
            editor_actions::save_scene(ctx);
        }

        else if(!edits_controller && ImGui::IsCombinationKeyPressed(shortcuts::redo, true))
        {
            ctx.get_cached<editing_manager>().redo();
        }
        else if(!edits_controller && ImGui::IsCombinationKeyPressed(shortcuts::redo_alt, true))
        {
            ctx.get_cached<editing_manager>().redo();
        }
        else if(!edits_controller && ImGui::IsCombinationKeyPressed(shortcuts::undo, true))
        {
            bool any_popup_open = ImGui::IsPopupOpen((ImGuiID)0, ImGuiPopupFlags_AnyPopupId);
            if(!any_popup_open)
            {
                ctx.get_cached<editing_manager>().undo();
            }
        }
        else if(ImGui::IsCombinationKeyPressed(shortcuts::undo_history))
        {
            bool any_popup_open = ImGui::IsPopupOpen((ImGuiID)0, ImGuiPopupFlags_AnyPopupId);
            if(!any_popup_open)
            {
                parent_->get_undo_redo_panel().show(true);
            }
        }
        else if(ImGui::IsCombinationKeyPressed(shortcuts::recompile_ui))
        {
            editor_actions::recompile_ui();
        }
    }
    ImGui::EndChild();
}

void header_panel::draw_title(rtti::context& ctx, float menus_end_x, float right_limit_x)
{
    const std::string& project_name = ctx.get_cached<project_manager>().get_name();
    const std::string scene_text = HEADER_TITLE_SEPARATOR + make_scene_title(ctx);
    ImGui::PushFont(ImGui::Font::Bold);
    const ImVec2 project_size = ImGui::CalcTextSize(project_name.c_str());
    ImGui::PopFont();
    const ImVec2 scene_size = ImGui::CalcTextSize(scene_text.c_str());
    const ImRect bar = ImGui::GetCurrentWindow()->MenuBarRect();
    const float margin = ImGui::GetFontSize() * HEADER_TITLE_MARGIN;
    const float title_width = project_size.x + scene_size.x;
    // Centered on the editor, but never over the menus or the MCP state; a window too narrow drops it.
    const float title_x = ImMax(ImFloor(bar.GetCenter().x - title_width * 0.5f), menus_end_x + margin);
    if(title_x + title_width > right_limit_x - margin)
    {
        return;
    }
    const float title_y = ImFloor(bar.GetCenter().y - project_size.y * 0.5f);
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    ImGui::PushFont(ImGui::Font::Bold);
    draw_list->AddText(ImVec2(title_x, title_y), ImGui::GetColorU32(ImGuiCol_Text), project_name.c_str());
    ImGui::PopFont();
    draw_list->AddText(ImVec2(title_x + project_size.x, title_y),
                       ImGui::GetColorU32(ImGuiCol_Text, HEADER_TITLE_SCENE_ALPHA),
                       scene_text.c_str());
}

auto header_panel::draw_mcp_status(rtti::context& ctx) -> float
{
    const ImRect bar = ImGui::GetCurrentWindow()->MenuBarRect();
    if(!ctx.has<mcp_manager>())
    {
        return bar.Max.x;
    }
    const auto& mcp = ctx.get_cached<mcp_manager>();
    const mcp_status::status state = mcp_status::get_status(mcp);
    const float font_size = ImGui::GetFontSize();
    const ImVec2 label_size = ImGui::CalcTextSize(HEADER_MCP_LABEL);
    const float padding_x = font_size * HEADER_MCP_PADDING_X;
    const float dot_radius = font_size * HEADER_MCP_DOT_RADIUS;
    const float dot_gap = font_size * HEADER_MCP_DOT_GAP;
    const ImVec2 size(padding_x * 2.0f + dot_radius * 2.0f + dot_gap + label_size.x,
                      ImFloor(bar.GetHeight() * HEADER_MCP_HEIGHT_SHARE));
    // Its right edge lines up with the frame pacing control at the end of the toolbar under it.
    const ImVec2 min(ImFloor(bar.Max.x - panel_toolbar::get_bar_margin() - size.x),
                     ImFloor(bar.Min.y + (bar.GetHeight() - size.y) * 0.5f));
    ImGui::SetCursorScreenPos(min);
    const bool is_clicked = ImGui::InvisibleButton("##mcp_status", size);
    const bool is_hovered = ImGui::IsItemHovered();
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    if(is_hovered)
    {
        draw_list->AddRectFilled(min, min + size, HEADER_MCP_HOVERED_COLOR, font_size * HEADER_MCP_ROUNDING);
    }
    const float center_y = min.y + size.y * 0.5f;
    mcp_status::draw_dot(draw_list, ImVec2(min.x + padding_x + dot_radius, center_y), dot_radius, state);
    const bool is_quiet = state.state == mcp_status::server_state::listening ||
                          state.state == mcp_status::server_state::stopped;
    const ImU32 label_color = state.state == mcp_status::server_state::failed ? state.color
                              : is_quiet                                       ? imgui_style::get_muted_text_color_u32()
                                                                               : ImGui::GetColorU32(ImGuiCol_Text);
    draw_list->AddText(ImVec2(min.x + padding_x + dot_radius * 2.0f + dot_gap, ImFloor(center_y - label_size.y * 0.5f)),
                       is_hovered ? ImGui::GetColorU32(ImGuiCol_Text) : label_color,
                       HEADER_MCP_LABEL);
    if(is_hovered)
    {
        mcp_status::draw_tooltip(mcp, state);
    }
    if(is_clicked)
    {
        parent_->get_mcp_panel().show(true);
    }
    return min.x;
}

void header_panel::draw_play_state_line(rtti::context& ctx)
{
    auto& play = ctx.get_cached<play_mode>();
    if(!play.is_active())
    {
        return;
    }
    const ImU32 color = play.is_paused() ? HEADER_PAUSED_COLOR : HEADER_PLAYING_COLOR;
    const ImVec2 window_min = ImGui::GetWindowPos();
    const ImVec2 window_max = window_min + ImGui::GetWindowSize();
    const float line_height = ImMax(1.0f, ImFloor(ImGui::GetFontSize() * HEADER_PLAY_STATE_LINE_HEIGHT));
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(window_min.x, window_max.y - line_height), window_max, color);
}

/// Deploy and Run, beside the play controls: deploys the Deploy window's profile and starts the built game.
/// While a deploy runs it shows its progress, and a click opens the Deploy window on it.
void header_panel::draw_deploy_and_run_button(rtti::context& ctx)
{
    auto& deploy = parent_->get_deploy_panel();
    auto& pm = ctx.get_cached<project_manager>();
    const bool is_deploying = deploy.is_deploying();
    const std::string tooltip =
        is_deploying ? fmt::format("Deploying {}% - click to see the steps", static_cast<int>(deploy.get_progress() * 100.0f))
                     : fmt::format("Deploy and Run {}", pm.get_deploy_profile());
    panel_toolbar::begin_segment();
    const bool is_clicked = panel_toolbar::button("##deploy_and_run",
                                                  is_deploying ? ICON_MDI_PROGRESS_CLOCK : ICON_MDI_PACKAGE_VARIANT_CLOSED,
                                                  tooltip.c_str(),
                                                  false,
                                                  ICON_MDI_PACKAGE_VARIANT_CLOSED);
    panel_toolbar::end_segment();
    if(!is_clicked)
    {
        return;
    }
    if(is_deploying)
    {
        deploy.show(true);
        return;
    }
    auto deploy_settings = pm.get_deploy_request();
    deploy_settings.deploy_and_run = true;
    deploy_settings.deploy_dependencies = true;
    deploy.deploy_and_run(ctx, deploy_settings);
}

void header_panel::draw_play_options(rtti::context& ctx)
{
    auto& play = ctx.get_cached<play_mode>();
    const bool is_debugger_attached = script_system::is_debugger_attached();
    const bool is_debug_mode = script_system::get_script_debug_mode();
    const char* text = is_debug_mode ? ICON_MDI_BUG_CHECK " Debug" : ICON_MDI_BUG " Release";
    const char* state = is_debug_mode ? "Debugger Enabled" : "Debugger Disabled";
    const char* tooltip = is_debugger_attached ? "Debugger Attached" : state;
    const ImU32 text_color = is_debugger_attached ? HEADER_DEBUGGER_ATTACHED_COLOR : 0;
    // Both apply to the next play session, so they are locked during one.
    ImGui::BeginDisabled(play.is_active());
    if(panel_toolbar::begin_dropdown("##play_options", text, tooltip, text_color))
    {
        ImGui::SeparatorText("Script Mode");
        draw_script_mode_items();
        ImGui::SeparatorText("Play Mode");
        if(ImGui::MenuItem("Splash Screen", nullptr, play_splash_in_editor_))
        {
            play_splash_in_editor_ = !play_splash_in_editor_;
        }
        ImGui::SetItemTooltipEx("%s",
                                "Show the splash screen when play starts.\n"
                                "It also has to be enabled in the project settings.");
        panel_toolbar::end_dropdown();
    }
    ImGui::EndDisabled();
}

/// The settings profile the editor previews, beside the play options: its quality and budgets show in the
/// Scene and Game views as its builds have them. Settings applied at start keep the editor's.
void header_panel::draw_preview_profile(rtti::context& ctx)
{
    auto& pm = ctx.get_cached<project_manager>();
    if(!pm.has_open_project())
    {
        return;
    }
    const bool is_playing = ctx.get_cached<play_mode>().is_active();
    const auto& preview = pm.get_preview_profile();
    const auto* profile = pm.get_profiles().find(preview);
    // Named as a preview: the profile Deploy and Run builds is chosen in the Deploy window.
    const std::string text = profile != nullptr ? fmt::format(ICON_MDI_EYE_OUTLINE " Preview: {}", profile->name)
                                                : std::string(ICON_MDI_EYE_OUTLINE " Project Settings");
    const char* tooltip = is_playing ? "The game keeps the settings it started with. Stop play mode to change them."
                                     : "The settings the editor previews: the project settings, or a profile's, as its "
                                       "builds have them.";
    ImGui::BeginDisabled(is_playing);
    const ImU32 text_color = profile != nullptr ? imgui_style::get_changed_value_color_u32() : 0;
    if(panel_toolbar::begin_dropdown("##preview_profile", text.c_str(), tooltip, text_color))
    {
        ImGui::SeparatorText("Run the Editor With");
        if(ImGui::MenuItem(ICON_MDI_COG " Project Settings", nullptr, profile == nullptr))
        {
            pm.set_preview_profile(ctx, {});
        }
        for(const auto& listed : pm.get_profiles().get_all())
        {
            if(ImGui::MenuItem(profile_labels::get_label(listed).c_str(), nullptr, listed.name == preview))
            {
                pm.set_preview_profile(ctx, listed.name);
            }
        }
        if(profile != nullptr)
        {
            // The renderer starts with the editor, so a profile's own one shows only in its builds.
            const auto wanted = get_profile_renderer(*profile, pm.get_profile_settings(profile->name));
            if(wanted != bgfx::RendererType::Count && wanted != bgfx::getRendererType())
            {
                ImGui::Separator();
                ImGui::TextDisabled("%s builds render with %s, and the editor runs %s.",
                                    profile->name.c_str(),
                                    bgfx::getRendererName(wanted),
                                    bgfx::getRendererName(bgfx::getRendererType()));
            }
        }
        ImGui::Separator();
        ImGui::TextDisabled("Deploy and Run builds %s.", pm.get_deploy_profile().c_str());
        const std::string edit_label = profile != nullptr ? fmt::format(ICON_MDI_PENCIL " Edit {}'s Settings...", profile->name)
                                                          : std::string(ICON_MDI_PENCIL " Edit Project Settings...");
        if(ImGui::MenuItem(edit_label.c_str()))
        {
            parent_->get_project_settings_panel().show_profile(preview);
        }
        panel_toolbar::end_dropdown();
    }
    ImGui::EndDisabled();
}

void header_panel::draw_transport_controls(rtti::context& ctx)
{
    auto& play = ctx.get_cached<play_mode>();
    const ImGuiKeyChord play_chord = shortcuts::play_toggle;
    // Compile errors keep the editor out of play mode, but never inside it.
    const bool has_errors = !editor_actions::can_enter_play(ctx) && !play.is_active();
    // The controls are one segment, so the reason they are disabled has a whole area to show up on.
    panel_toolbar::begin_segment();
    ImGui::BeginDisabled(has_errors);
    const char* play_icon = play.is_active() ? ICON_MDI_STOP : ICON_MDI_PLAY;
    const std::string play_tooltip =
        fmt::format("{} ({})", play.is_active() ? "Stop" : "Run", ImGui::GetKeyChordName(play_chord));
    const bool is_play_clicked = panel_toolbar::toggle("##play",
                                                       play_icon,
                                                       play.is_active(),
                                                       play_tooltip.c_str(),
                                                       nullptr,
                                                       HEADER_PLAYING_COLOR);
    // A local: pausing changes the state the next toggle would read.
    const bool is_paused = play.is_paused();
    if(panel_toolbar::toggle("##pause", ICON_MDI_PAUSE, is_paused, "Pause", nullptr, HEADER_PAUSED_COLOR))
    {
        editor_actions::set_play_paused(ctx, !is_paused);
    }
    ImGui::PushItemFlag(ImGuiItemFlags_ButtonRepeat, true);
    if(panel_toolbar::button("##step", ICON_MDI_SKIP_NEXT, "Step one frame"))
    {
        editor_actions::skip_play_frame(ctx);
    }
    ImGui::PopItemFlag();
    ImGui::EndDisabled();
    panel_toolbar::end_segment();
    if(has_errors && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    {
        ImGui::SetTooltip("%s", "All compiler errors must be fixed before you can enter Play Mode!");
    }
    const bool is_play_pressed = is_play_clicked || ImGui::IsKeyChordPressed(play_chord);
    if(is_play_pressed && !has_errors)
    {
        editor_actions::toggle_play(ctx, play_splash_in_editor_);
    }
}

void header_panel::draw_time_scale(rtti::context& ctx)
{
    auto& sim = ctx.get_cached<simulation>();
    const float time_scale = sim.get_time_scale();
    const std::string text = fmt::format(ICON_MDI_PLAY_SPEED " {:.2f}x", time_scale);
    const bool is_default = is_time_scale_at(time_scale, HEADER_TIME_SCALE_DEFAULT);
    const ImU32 text_color = is_default ? 0 : imgui_style::get_changed_value_color_u32();
    const bool is_stopped = is_time_scale_at(time_scale, 0.0f);
    if(!is_stopped)
    {
        // Only what this button stops goes back to the scale it had: a slider dragged to 0, or a script that slows time
        // down to a stop, passes scales nobody asked for.
        resumed_time_scale_ = HEADER_TIME_SCALE_DEFAULT;
    }
    const std::string tooltip = is_stopped ? fmt::format("Let time run again at {:.2f}x.", resumed_time_scale_)
                                           : std::string("Stop time: set the time scale to 0.");
    if(panel_toolbar::toggle("##stop_time",
                             text.c_str(),
                             is_stopped,
                             tooltip.c_str(),
                             ICON_MDI_PLAY_SPEED " 0.00x",
                             HEADER_PAUSED_COLOR,
                             text_color))
    {
        sim.set_time_scale(is_stopped ? resumed_time_scale_ : 0.0f);
        resumed_time_scale_ = is_stopped ? HEADER_TIME_SCALE_DEFAULT : time_scale;
    }
    if(!panel_toolbar::begin_dropdown("##time_scale", nullptr, "Pick a time scale."))
    {
        return;
    }
    draw_time_scale_popup(sim, time_scale);
    panel_toolbar::end_dropdown();
}

void header_panel::draw_frame_pacing(rtti::context& ctx)
{
    auto& rend = ctx.get_cached<renderer>();
    auto& sim = ctx.get_cached<simulation>();
    const bool is_vsync_on = rend.get_vsync();
    const char* vsync_tooltip = is_vsync_on ? "Turn VSync off: present every frame as soon as it is ready."
                                            : "Turn VSync on: wait for the display before presenting a frame.";
    if(panel_toolbar::toggle("##vsync", ICON_MDI_SPEEDOMETER " VSync", is_vsync_on, vsync_tooltip))
    {
        rend.set_vsync(!is_vsync_on);
    }
    // The limit is named only where there is one.
    const int max_fps = static_cast<int>(sim.get_max_fps());
    const std::string limit = make_max_fps_name(max_fps);
    const std::string widest_limit = make_widest_max_fps_name();
    if(!panel_toolbar::begin_dropdown("##frame_pacing",
                                      max_fps > 0 ? limit.c_str() : nullptr,
                                      "Set VSync and the frame rate limit.",
                                      0,
                                      widest_limit.c_str()))
    {
        return;
    }
    draw_frame_pacing_popup(rend, sim, is_vsync_on, max_fps);
    panel_toolbar::end_dropdown();
}

void header_panel::draw_play_toolbar(rtti::context& ctx)
{
    if(panel_toolbar::begin_strip("##header_toolbar", panel_toolbar::strip_style::flat))
    {
        draw_play_options(ctx);
        draw_preview_profile(ctx);
        panel_toolbar::align_center();
        draw_transport_controls(ctx);
        draw_deploy_and_run_button(ctx);
        panel_toolbar::align_right();
        draw_time_scale(ctx);
        panel_toolbar::separator();
        draw_frame_pacing(ctx);
    }
    panel_toolbar::end_strip();
}

auto header_panel::calc_height() -> float
{
    return ImGui::GetFrameHeight() + panel_toolbar::get_strip_height();
}

void header_panel::on_frame_ui_render(rtti::context& ctx, float header_size)
{
    ImGuiWindowFlags header_flags = ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBringToFrontOnFocus |
                                    ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoDecoration;
    ImGuiViewport* viewport = ImGui::GetMainViewport();

    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x, viewport->WorkPos.y));
    ImGui::SetNextWindowSize(ImVec2(viewport->WorkSize.x, header_size));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);

    ImGui::SetNextWindowViewport(viewport->ID);

    bool open = ImGui::Begin("HEADER", nullptr, header_flags);

    ImGui::PopStyleVar();
    ImGui::PopStyleVar();

    if(open)
    {
        // ImGui::WindowTimeBlock block(ImGui::GetFont(ImGui::Font::Mono));

        // Draw a sep. child for the menu bar.
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetColorU32(ImGuiCol_MenuBarBg));
        draw_menubar_child(ctx);
        // The play toolbar follows flush. calc_height() is the two rows and nothing between them,
        // so the item spacing under the menu bar would push the toolbar down and crop its bottom.
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y);
        draw_play_toolbar(ctx);
        ImGui::PopStyleColor();
        draw_play_state_line(ctx);
    }

    ImGui::End();

    about_window_.draw(ctx);

}

} // namespace unravel
