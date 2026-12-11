#include "navigation_panel.h"
#include "../panel.h"

#include <editor/editing/editing_manager.h>
#include <editor/format/format_bytes.h>
#include <editor/hub/hub.h>
#include <editor/imgui/integration/imgui_style.h>
#include <editor/navigation/nav_bake_service.h>
#include <editor/navigation/nav_editing.h>
#include <editor/navigation/nav_overlay.h>
#include <editor/navigation/nav_probe.h>

#include <engine/ecs/ecs.h>
#include <engine/ecs/scene.h>
#include <engine/navigation/ecs/systems/nav_system.h>
#include <engine/navigation/nav_world.h>
#include <engine/play_mode.h>

#include <entt/entity/registry.hpp>

namespace unravel
{

namespace
{
/// While the game plays, what the runtime builder does: obstacles cut out or steered round, tiles building, the last
/// game build.
void draw_nav_runtime_row(rtti::context& ctx)
{
    if(!ctx.has<nav_system>())
    {
        return;
    }
    const auto& runtime = ctx.get_cached<nav_system>().get_runtime();
    if(!runtime.is_active())
    {
        return;
    }
    const auto& stats = runtime.get_stats();
    std::string line = fmt::format("{} obstacles: {} cut out of the mesh, {} steered round. {} tiles building.",
                                   stats.obstacles,
                                   stats.carved_obstacles,
                                   stats.avoided_obstacles,
                                   stats.pending_tiles);
    if(stats.rebuilt_tiles != 0)
    {
        line += fmt::format(" {} tiles rebuilt, the last in {:.1f} ms.", stats.rebuilt_tiles, stats.last_rebuild_ms);
    }
    if(stats.is_game_build_running)
    {
        line += fmt::format(" The game build of {} tiles is running: {:.0f} ms so far.",
                            stats.game_build_tiles,
                            stats.game_build_ms);
    }
    else if(stats.game_build_tiles != 0)
    {
        line += fmt::format(" The last game build made {} tiles in {:.0f} ms.", stats.game_build_tiles, stats.game_build_ms);
    }
    if(stats.geometry_check_ms > 0.0f)
    {
        line += fmt::format(" Reading the colliders took {:.2f} ms.", stats.geometry_check_ms);
    }
    if(stats.around_entities != 0)
    {
        line += fmt::format(" {} tiles are kept built round {} Nav Build Around {}; reading their colliders took {:.2f} ms.",
                            stats.around_tiles,
                            stats.around_entities,
                            stats.around_entities == 1 ? "entity" : "entities",
                            stats.around_check_ms);
    }
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("%s", line.c_str());
    ImGui::PopTextWrapPos();
}

/// Which agent type's mesh the Scene view draws, and whether by area or by island.
void draw_nav_overlay_row(rtti::context& ctx)
{
    auto& overlay = ctx.get_cached<nav_overlay>();
    auto& em = ctx.get_cached<editing_manager>();
    bool is_shown = em.gizmos.show_navigation;
    if(ImGui::Checkbox("Show Mesh", &is_shown))
    {
        em.gizmos.show_navigation = is_shown;
    }
    ImGui::SetItemTooltip("%s", "Draws the navigation mesh in the Scene view, as the Gizmos menu's Navigation row does.");
    ImGui::SameLine();
    const auto& types = ctx.get_cached<nav_world>().get_agent_types();
    const uint32_t current = overlay.get_agent_type();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.0f);
    if(ImGui::BeginCombo("##nav_overlay_agent_type", current < types.size() ? types[current].name.c_str() : "None"))
    {
        for(uint32_t i = 0; i < uint32_t(types.size()); ++i)
        {
            if(ImGui::Selectable(types[i].name.c_str(), i == current))
            {
                overlay.set_agent_type(i);
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("%s", "The agent type whose mesh the Scene view draws: each agent type has a mesh of its own.");
    ImGui::SameLine();
    bool by_island = overlay.get_colors() == nav_overlay_colors::islands;
    if(ImGui::Checkbox("Color by Island", &by_island))
    {
        overlay.set_colors(by_island ? nav_overlay_colors::islands : nav_overlay_colors::areas);
    }
    ImGui::SetItemTooltip("%s",
                          "Draws each island in a colour of its own in place of the areas' colours: ground in two "
                          "colours has no walkable way between.");
}

auto get_volume_handle(rtti::context& ctx, const nav_volume_status& status) -> entt::handle
{
    auto& scn = ctx.get_cached<ecs>().get_scene();
    if(!scn.registry || !scn.registry->valid(status.entity))
    {
        return {};
    }
    return entt::handle(*scn.registry, status.entity);
}

auto get_state_color(nav_volume_state state) -> ImVec4
{
    switch(state)
    {
        case nav_volume_state::ready:
            return ImVec4(0.35f, 0.8f, 0.45f, 1.0f);
        case nav_volume_state::failed:
            return imgui_style::get_error_color();
        case nav_volume_state::stale:
        case nav_volume_state::waiting:
            return imgui_style::get_warning_color();
        default:
            return ImGui::GetStyleColorVec4(ImGuiCol_Text);
    }
}
} // namespace

void select_nav_volume(rtti::context& ctx, const nav_volume_status& status)
{
    if(auto handle = get_volume_handle(ctx, status))
    {
        ctx.get_cached<editing_manager>().select(handle);
    }
}

void draw_nav_volume_buttons(rtti::context& ctx, const nav_volume_status& status, bool is_playing)
{
    auto& bakes = ctx.get_cached<nav_bake_service>();
    const bool is_in_game = status.state == nav_volume_state::in_game;
    const bool is_building = status.state == nav_volume_state::building;
    ImGui::BeginDisabled(is_playing || is_in_game || is_building);
    if(ImGui::Button(is_building ? "Building..." : "Build"))
    {
        bakes.build(ctx, status.owner);
    }
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("%s",
                          is_playing   ? "Navigation is built in edit mode: stop play first."
                          : is_in_game ? "The volume is set to Bake In Game: the game builds it when it asks."
                                       : "Builds the tiles of the volume that changed since they were built, and a cleared "
                                         "volume whole. It runs on worker threads and the mesh fills in as tiles finish.");
    ImGui::SameLine();
    ImGui::BeginDisabled(is_playing || is_in_game || status.state == nav_volume_state::cleared);
    if(ImGui::Button("Clear"))
    {
        bakes.clear(ctx, status.owner);
    }
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("%s",
                          "Takes the volume's mesh out of the scene. It stays without one, even when the scene changes, "
                          "until Build is pressed.");
    ImGui::SameLine();
    ImGui::BeginDisabled(is_playing);
    if(ImGui::Button("Fit to Scene"))
    {
        const auto outcome = fit_nav_volume_to_scene(ctx, get_volume_handle(ctx, status));
        if(outcome.is_fitted)
        {
            APPLOG_INFO("{}", outcome.message);
        }
        else
        {
            APPLOG_WARNING("{}", outcome.message);
        }
    }
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("%s",
                          "Sizes the box to the geometry of the scene it reads, in whole tiles, with room above the "
                          "highest ground for the tallest agent type. It is one undo step.");
}

navigation_panel::navigation_panel(imgui_panels* parent) : parent_(parent)
{
}

void navigation_panel::show(bool s)
{
    show_request_ = s;
}

void navigation_panel::on_frame_ui_render(rtti::context& ctx, const char* name)
{
    if(show_request_)
    {
        show_request_ = false;
        show_ = true;
        ImGui::SetWindowFocus(name);
    }
    if(!show_)
    {
        return;
    }
    ImGui::SetNextWindowSize(ImVec2(560.0f, 420.0f), ImGuiCond_FirstUseEver);
    if(ImGui::Begin(name, &show_))
    {
        draw_ui(ctx);
    }
    ImGui::End();
}

void navigation_panel::draw_toolbar(rtti::context& ctx)
{
    auto& bakes = ctx.get_cached<nav_bake_service>();
    const bool is_playing = ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active();
    ImGui::BeginDisabled(is_playing);
    if(ImGui::Button("Build All"))
    {
        bakes.build_all(ctx);
    }
    ImGui::SetItemTooltip("%s", "Builds every volume's tiles that changed, and cleared volumes whole.");
    ImGui::SameLine();
    if(ImGui::Button("Add Nav Mesh Volume"))
    {
        queue_create_fitted_nav_volume(ctx);
    }
    ImGui::SetItemTooltip("%s",
                          "Adds a Nav Mesh Volume to the active scene, fitted to the geometry it reads, as one undo "
                          "step.");
    ImGui::EndDisabled();
    ImGui::SameLine();
    auto& probe = ctx.get_cached<nav_probe>();
    bool is_probing = probe.is_active();
    if(ImGui::Checkbox("Path Probe", &is_probing))
    {
        probe.set_active(ctx, is_probing);
    }
    ImGui::SetItemTooltip("%s",
                          "Shows the Path Probe in the Scene view: click the mesh to measure a path, see what a point "
                          "reaches, or read a polygon and open its tile's build stages.");
    ImGui::SameLine();
    bool auto_rebuild = bakes.get_auto_rebuild();
    if(ImGui::Checkbox("Rebuild Automatically", &auto_rebuild))
    {
        bakes.set_auto_rebuild(auto_rebuild);
    }
    ImGui::SetItemTooltip("%s",
                          "Builds the tiles an edit changes as it is made, so the mesh follows a drag. Off, volumes "
                          "show Out of Date until Build is pressed.");
    ImGui::SameLine();
    if(ImGui::Button("Settings"))
    {
        ctx.get_cached<hub>().open_project_settings(ctx, "Navigation");
    }
    ImGui::SetItemTooltip("%s", "Opens the project's agent types and areas.");
}

void navigation_panel::draw_volume(rtti::context& ctx, const nav_volume_status& status, bool is_playing)
{
    ImGui::PushID(&status);
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    const std::string label = status.name.empty() ? std::string("Nav Mesh Volume") : status.name;
    if(ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap))
    {
        select_nav_volume(ctx, status);
    }
    ImGui::SetItemTooltip("%s", "Selects the volume.");
    ImGui::TableNextColumn();
    ImGui::TextColored(get_state_color(status.state), "%s", get_nav_volume_state_name(status.state));
    ImGui::SetItemTooltip("%s", describe_nav_volume_status(status).c_str());
    ImGui::TableNextColumn();
    if(status.state == nav_volume_state::building)
    {
        ImGui::Text("%zu / %zu", status.tiles_built, status.tiles);
    }
    else
    {
        ImGui::Text("%zu", status.tiles);
    }
    ImGui::TableNextColumn();
    ImGui::Text("%zu", status.polygons);
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(format_bytes(uint64_t(status.mesh_bytes + status.graph_bytes + status.cache_bytes), 1).c_str());
    ImGui::SetItemTooltip("Mesh %s, graphs for long paths %s, voxel cache %s.",
                          format_bytes(uint64_t(status.mesh_bytes), 1).c_str(),
                          format_bytes(uint64_t(status.graph_bytes), 1).c_str(),
                          format_bytes(uint64_t(status.cache_bytes), 1).c_str());
    ImGui::TableNextColumn();
    if(status.last_build_ms > 0.0)
    {
        ImGui::Text("%.0f ms", status.last_build_ms);
    }
    else
    {
        ImGui::TextDisabled("-");
    }
    ImGui::TableNextColumn();
    draw_nav_volume_buttons(ctx, status, is_playing);
    for(const auto& problem : status.problems)
    {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TableNextColumn();
        ImGui::TableSetColumnIndex(1);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(imgui_style::get_warning_color(), "%s", problem.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::PopID();
}

void navigation_panel::draw_ui(rtti::context& ctx)
{
    draw_toolbar(ctx);
    draw_nav_overlay_row(ctx);
    draw_nav_runtime_row(ctx);
    ImGui::Separator();
    const auto& statuses = ctx.get_cached<nav_bake_service>().get_statuses();
    if(statuses.empty())
    {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted("The scene has no Nav Mesh Volume. Add one to build navigation for the geometry it "
                               "covers: agents walk only where a volume built a mesh.");
        ImGui::PopTextWrapPos();
        return;
    }
    const bool is_playing = ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active();
    const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_Resizable |
                                  ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp;
    if(ImGui::BeginTable("##nav_volumes", 7, flags))
    {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Volume", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("State", ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableSetupColumn("Tiles", ImGuiTableColumnFlags_WidthStretch, 0.8f);
        ImGui::TableSetupColumn("Polygons", ImGuiTableColumnFlags_WidthStretch, 0.9f);
        ImGui::TableSetupColumn("Memory", ImGuiTableColumnFlags_WidthStretch, 0.9f);
        ImGui::TableSetupColumn("Last Build", ImGuiTableColumnFlags_WidthStretch, 0.9f);
        ImGui::TableSetupColumn("##actions", ImGuiTableColumnFlags_WidthFixed, 0.0f);
        ImGui::TableHeadersRow();
        for(const auto& status : statuses)
        {
            draw_volume(ctx, status, is_playing);
        }
        ImGui::EndTable();
    }
}

} // namespace unravel
