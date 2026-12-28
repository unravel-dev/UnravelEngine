#pragma once

#include <base/basetypes.hpp>
#include <context/context.hpp>

#include <editor/hub/about_window/about_window.h>
#include <editor/imgui/integration/imgui.h>
#include <editor/shortcuts.h>

namespace unravel
{

class imgui_panels;

class header_panel
{
public:
    header_panel(imgui_panels* parent);

    /// Height of the header: the menu bar row plus the play toolbar under it, at the font of the window it is called in.
    static auto calc_height() -> float;

    void on_frame_ui_render(rtti::context& ctx, float header_size);

private:
    void draw_menubar_child(rtti::context& ctx);
    void draw_play_toolbar(rtti::context& ctx);

    /// Project and scene, centered on the menu bar between the menus, which end at @p menus_end_x,
    /// and @p right_limit_x. Call between BeginMenuBar and EndMenuBar.
    void draw_title(rtti::context& ctx, float menus_end_x, float right_limit_x);
    /// The state of the MCP server at the right end of the menu bar, over the frame pacing control;
    /// a click opens its window. Returns where it starts, for the title to keep clear of it.
    auto draw_mcp_status(rtti::context& ctx) -> float;
    /// A line along the bottom edge of the header in the color of the play state.
    void draw_play_state_line(rtti::context& ctx);
    // The play toolbar, a panel_toolbar strip: the play options on the left, the play controls and
    // Deploy and Run in the middle, the simulation and frame pacing on the right.
    void draw_play_options(rtti::context& ctx);
    /// The settings the editor runs with: the project settings, or a profile's.
    void draw_preview_profile(rtti::context& ctx);
    void draw_transport_controls(rtti::context& ctx);
    void draw_deploy_and_run_button(rtti::context& ctx);
    /// The time scale: its button stops time and lets it run again at the scale it had, its menu picks a scale.
    void draw_time_scale(rtti::context& ctx);
    /// The frame pacing: a button that turns VSync on and off, and a menu with the frame rate limit too.
    void draw_frame_pacing(rtti::context& ctx);

    imgui_panels* parent_{};
    about_window about_window_;
    bool play_splash_in_editor_ = false;
    /// The time scale the time scale button stopped time at, which it goes back to. 1 when something else stopped it.
    float resumed_time_scale_ = 1.0f;
};
} // namespace unravel
