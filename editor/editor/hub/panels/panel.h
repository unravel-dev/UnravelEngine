#pragma once

#include <base/basetypes.hpp>
#include <context/context.hpp>
#include <engine/frame_times.h>
#include <graphics/texture.h>

#include "panel_base.h"
#include "layout_manager.h"
#include "animation_panel/animation_panel.h"
#include "material_graph_panel/material_graph_panel.h"
#include "mcp_panel/mcp_panel.h"
#include "packages_panel/packages_panel.h"
#include "audit_panel/audit_panel.h"
#include "navigation_panel/navigation_panel.h"
#include "console_log_panel/console_log_panel.h"
#include "content_browser_panel/content_browser_panel.h"
#include "deploy_panel/deploy_panel.h"
#include "dockspace.h"
#include "editor_settings_panel/editor_settings_panel.h"
#include "footer_panel/footer_panel.h"
#include "game_panel/game_panel.h"
#include "header_panel/header_panel.h"
#include "hierarchy_panel/hierarchy_panel.h"
#include "inspector_panel/inspector_panel.h"
#include "layout_panel/layout_panel.h"
#include "project_settings_panel/project_settings_panel.h"
#include "scene_panel/scene_panel.h"
#include "profiler_panel/profiler_timeline_panel.h"
#include "style_panel/style_panel.h"
#include "undo_redo_panel/undo_redo_panel.h"

namespace unravel
{

class imgui_panels
{
public:
    imgui_panels();
    ~imgui_panels();

    void init(rtti::context& ctx);
    void deinit(rtti::context& ctx);

    void on_frame_update(rtti::context& ctx, const frame_times& times);
    void on_frame_before_render(rtti::context& ctx, const frame_times& times);
    void on_frame_render(rtti::context& ctx, const frame_times& times);
    void on_frame_ui_render(rtti::context& ctx);

    auto get_deploy_panel() -> deploy_panel&;
    auto get_project_settings_panel() -> project_settings_panel&;
    auto get_editor_settings_panel() -> editor_settings_panel&;
    auto get_scene_panel() -> scene_panel&;
    auto get_game_panel() -> game_panel&;
    auto get_console_log_panel() -> console_log_panel&;
    auto get_content_browser_panel() -> content_browser_panel&;
    auto get_style_panel() -> style_panel&;
    auto get_undo_redo_panel() -> undo_redo_panel&;
    auto get_animation_panel() -> animation_panel&;
    auto get_material_graph_panel() -> material_graph_panel&;
    auto get_mcp_panel() -> mcp_panel&;
    auto get_packages_panel() -> packages_panel&;
    auto get_audit_panel() -> audit_panel&;
    auto get_navigation_panel() -> navigation_panel&;
    auto get_profiler_timeline_panel() -> profiler_timeline_panel&;
    auto get_dockspace() -> dockspace&;
    void set_external_drop_in_progress(bool in_progress);

    auto get_external_drop_in_progress() const -> bool;

    void set_external_drop_position(ImVec2 pos);

    auto get_external_drop_position() const -> const ImVec2&;

    void add_external_drop_file(const std::string& file);

    void clear_external_drop_files();

    auto get_external_drop_files() const -> const std::vector<std::string>&;

    auto get_layout_manager() -> layout_manager&;
    auto get_layout_panel() -> layout_panel&;

    /// Shared with @ref profiler_timeline_panel for gfx view/encoder timing (Render Passes section).
    auto gpu_profiler_enabled() -> bool& { return gpu_profiler_enabled_; }

private:

    panel_base* full_screen_panel_{};
    panel_base* last_focused_panel_{};
    std::shared_ptr<console_log_panel> console_log_panel_;
    std::unique_ptr<content_browser_panel> content_browser_panel_;
    std::unique_ptr<hierarchy_panel> hierarchy_panel_;
    std::unique_ptr<inspector_panel> inspector_panel_;
    std::unique_ptr<scene_panel> scene_panel_;
    std::unique_ptr<game_panel> game_panel_;
    std::unique_ptr<profiler_timeline_panel> profiler_timeline_panel_;
    std::unique_ptr<header_panel> header_panel_;
    std::unique_ptr<footer_panel> footer_panel_;
    std::unique_ptr<deploy_panel> deploy_panel_;
    std::unique_ptr<project_settings_panel> project_settings_panel_;
    std::unique_ptr<editor_settings_panel> editor_settings_panel_;
    std::unique_ptr<style_panel> style_panel_;
    std::unique_ptr<undo_redo_panel> undo_redo_panel_;

    std::unique_ptr<animation_panel> animation_panel_;
    std::unique_ptr<material_graph_panel> material_graph_panel_;
    std::unique_ptr<mcp_panel> mcp_panel_;
    std::unique_ptr<packages_panel> packages_panel_;
    std::unique_ptr<audit_panel> audit_panel_;
    std::unique_ptr<navigation_panel> navigation_panel_;

    std::unique_ptr<dockspace> cenral_dockspace_;
    layout_manager layout_manager_;
    std::unique_ptr<layout_panel> layout_panel_;

    struct external_drop_data
    {
        bool drop_in_progress{};
        ImVec2 drop_position{};
        std::vector<std::string> drop_files{};
    } external_drop_data_;

    bool gpu_profiler_enabled_{false};
};
} // namespace unravel
