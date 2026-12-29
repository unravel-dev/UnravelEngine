#pragma once
#include "../entity_panel.h"
#include <editor/imgui/integration/imgui.h>
#include <math/math.h>

#include "camera_controller.h"
#include "camera_preview_overlay.h"
#include "gizmos_menu.h"
#include "gizmos/gizmos_renderer.h"
#include "../viewport_stats_overlay.h"
#include "../panel_toolbar.h"
#include "terrain_tool.h"
#include "view_culling.h"
#include "foliage_tool.h"
#include "path_probe_tool.h"
#include "../view_render_scale.h"
#include "../viewport_device_frame.h"
#include "../viewport_image.h"
#include "../visualization_menu.h"
#include <editor/rendering/path_tracer/path_tracer.h>

#include <engine/frame_times.h>
#include <engine/settings/settings.h>
#include <hpp/optional.hpp>

namespace unravel
{
/// The Scene view's editing of the points of the one selected Line or Nav Link: a handle on each point, and the gizmo on the one
/// that was picked by its handle.
struct line_point_edit
{
    /// The Line or Nav Link whose points have handles; none while the selection is anything but one entity with one.
    entt::handle entity;
    /// The point that holds the gizmo, or -1 while the entity's own gizmo shows.
    int picked = -1;
    /// The point whose handle is under the mouse this frame, or -1.
    int hovered = -1;
    /// A press on a handle is still held: it moves nothing, and the drag that follows it draws no selection rectangle.
    bool holds_press = false;
    /// Where the view's image is in the window.
    viewport_image image;
};

class scene_panel : public entity_panel

{
public:
    scene_panel(imgui_panels* parent, const char* name);

    void init(rtti::context& ctx);

    auto get_window_name() const -> const char* override;
    void deinit(rtti::context& ctx);

    void on_frame_update(rtti::context& ctx, const frame_times& times);
    void on_frame_render(rtti::context& ctx, const frame_times& times);
    void on_frame_before_render(rtti::context& ctx, const frame_times& times);
    auto get_window_flags() const -> ImGuiWindowFlags override;

    auto get_camera() -> entt::handle;
    auto get_center() -> entt::handle;
    /// Which camera the view is culled for: its own, or another one's.
    auto get_view_culling() -> view_culling&;
    /// The camera the view was culled for last, whose levels of detail it draws; null before the view has a camera.
    auto get_culling_camera() -> const camera*;
    /// What the camera of the panel rendered last, null before its first render.
    auto get_output() -> gfx::frame_buffer::ptr;

    /// Recreate the Scene panel editor camera at the default pose (UI "Reset Camera").
    void reset_camera(rtti::context& ctx);

    /// Stops the camera's coasting (wheel dolly, flight inertia) and its focus animation, so a pose set
    /// from outside the panel stays where it was put.
    void stop_camera_motion();

    /// The point an Alt-drag orbits: the selection's depth along the view, or a default distance
    /// ahead without a selection in front of the camera.
    auto get_orbit_pivot(const editing_manager& em) -> math::vec3;

    /// Orbits the panel camera around @p pivot as an Alt-drag does: @p yaw_degrees turns about the world up (positive
    /// turns right), @p pitch_degrees about the camera's right (positive tilts the view down), and the camera stays
    /// on the sphere around the pivot - at @p distance from it when given.
    void orbit_camera_by_degrees(const math::vec3& pivot, float yaw_degrees, float pitch_degrees, hpp::optional<float> distance);

    auto get_auto_save_prefab() const -> bool;

    /// Debug visualization mode the panel drives into the scene camera's pipeline every frame
    /// (see draw_scene_viewport). -1 = full render; other values match the visualization menu
    /// and deferred::debug_pass_* ids. Exposed for MCP tooling - writing the pipeline directly
    /// would be overwritten by the panel on the next frame.
    void set_visualization_mode(int mode);
    auto get_visualization_mode() const -> int;
    /// Shows the reference path tracer's image in place of the rendered one, or the rendered one again; false when
    /// its shaders failed to load, which keeps the rendered image.
    auto set_path_tracing(rtti::context& ctx, bool is_on) -> bool;
    /// The reference path tracer while the view shows its image, else null.
    auto get_path_tracer() const -> const path_tracer*;
    /// The share of the view, from its left edge, that shows the path traced image while it is on, 0 to 1: the
    /// rendered image shows right of the divider. Kept while the path tracer is off.
    void set_path_tracer_share(float share);
    auto get_path_tracer_share() const -> float;
    /// How the path tracer spends its samples and what it shows of them, kept while it is off.
    void set_path_tracer_settings(const path_tracer_settings& settings);
    auto get_path_tracer_settings() const -> const path_tracer_settings&;
    /// Linear readback scale of the radiance-valued debug views (pipeline::set_debug_view_scale).
    void set_visualization_scale(float scale);
    auto get_visualization_scale() const -> float;
    /// The world-space GI visualizations the panel drives into the scene camera's pipeline every frame.
    void set_gi_visualize(const gi_visualize_pass::world_settings& settings);
    auto get_gi_visualize() const -> const gi_visualize_pass::world_settings&;
    /// A cursor the GI visualizations use instead of the mouse's (negative: the view's centre); empty follows the
    /// mouse again. An MCP hook for repeatable captures.
    void set_gi_cursor_override(const hpp::optional<math::vec2>& cursor);
    auto get_gi_cursor_override() const -> const hpp::optional<math::vec2>&;
    /// Opens the debug view popover on @p tab, or closes it, on the next frame. An MCP hook for screenshots.
    void request_debug_popover(bool is_open, visualization_menu::popover_tab tab);
    /// Renders the Scene camera at exactly @p width x @p height and shows it scaled into the panel (aspect kept);
    /// 0 x 0 follows the panel again. Picking, gizmos and brushes follow the scaled image (view_image_).
    void set_forced_render_size(uint32_t width, uint32_t height);
    auto get_forced_render_size() const -> std::pair<uint32_t, uint32_t>;

    /// Shows the scene as the project's user left it: the camera and the tools the project keeps.
    void on_project_opened(rtti::context& ctx);
    void on_close_project(rtti::context& ctx);

    /// Keeps the camera and the tools in the open project's settings, which are saved as it closes.
    void keep_view_setup(rtti::context& ctx);

    // Drag selection methods
    auto is_drag_selection_active() const -> bool { return is_drag_selecting_; }
    auto get_drag_selection_rect() const -> ImRect { return ImRect(drag_start_pos_, drag_current_pos_); }
    auto get_drag_selection_bounds() const -> std::pair<ImVec2, ImVec2> 
    { 
        return {
            ImVec2(std::min(drag_start_pos_.x, drag_current_pos_.x), std::min(drag_start_pos_.y, drag_current_pos_.y)),
            ImVec2(std::max(drag_start_pos_.x, drag_current_pos_.x), std::max(drag_start_pos_.y, drag_current_pos_.y))
        };
    }

private:
    void draw_scene(rtti::context& ctx, const frame_times& times);

    void draw_ui(rtti::context& ctx) override;
    /// Preview card of the selected camera at the bottom right corner of view_rect.
    void draw_selected_camera(rtti::context& ctx, entt::handle editor_camera, const ImRect& view_rect);
    auto begin_panel(const char* name, ImGuiWindowFlags flags) -> bool override;

    // Floating toolbar (panel_toolbar): the tools bar on the left, the view bar on the right,
    // the prefab bar centered on a row of its own while a prefab is edited.
    /// Picks the full, compact or stacked layout for the width and sets toolbar_extent_.
    void update_toolbar_layout(rtti::context& ctx, const ImRect& area);
    void draw_toolbar(rtti::context& ctx, const ImRect& area);
    void draw_tools_bar(editing_manager& em, const ImRect& area);
    void draw_view_bar(rtti::context& ctx, editing_manager& em, const ImRect& area);
    void draw_prefab_bar(rtti::context& ctx, const ImRect& area);
    void draw_transform_tools(editing_manager& em);
    void draw_pivot_mode_toggle();
    void draw_coordinate_system_toggle(editing_manager& em);
    void draw_snapping_dropdown(editing_manager& em);
    void draw_grid_controls(rtti::context& ctx, editing_manager& em);
    void draw_inverse_kinematics_dropdown(editing_manager& em);
    void draw_camera_dropdown(rtti::context& ctx);
    /// The toolbar's switch between the rendered image and the reference path tracer's.
    void draw_path_tracer_toggle(rtti::context& ctx);
    void draw_path_tracer_settings();
    void draw_path_tracer_status(const ImRect& view) const;
    void draw_path_tracer_divider(const ImRect& image);


    // Drag selection helper functions
    void handle_drag_selection(rtti::context& ctx, const camera& camera, editing_manager& em);
    void draw_drag_selection_rect(const ImVec2& start_pos, const ImVec2& current_pos);

    // UI interaction functions
    void handle_viewport_interaction(rtti::context& ctx, const camera& camera, editing_manager& em);
    void handle_keyboard_shortcuts(editing_manager& em);
    void handle_camera_movement(entt::handle camera);
    /// Applies pan, mouse look and wheel; returns the world-space fly direction of the held keys.
    auto process_camera_input(entt::handle camera, float fly_speed) -> math::vec3;
    /// Wheel while flying changes the fly speed, otherwise it dollies. Returns true for a dolly.
    auto handle_camera_wheel(const math::vec3& view_direction, float fly_speed) -> bool;
    /// Orbit, dolly or mouse look, whichever drag is held. Returns true when the view changed.
    auto handle_camera_mouse_drag(entt::handle camera, float fly_speed) -> bool;
    /// Fixes the orbit pivot on the view axis, at the depth of the selection when there is one.
    void begin_camera_orbit(const editing_manager& em);
    void draw_camera_fly_speed_hint(const ImVec2& size, const ImVec2& pos);
    /// Gives the camera its viewport, @p size pixels, and records where its image goes in the window, @p image.
    void setup_camera_viewport(camera_component& camera_comp, const ImVec2& size, const ImRect& image);
    /// The resolution the scene renders at: the preset's pixels; empty for the view's size, with an aspect-only
    /// preset or while a capture forces the view's size.
    auto get_render_resolution(rtti::context& ctx) const -> usize32_t;
    /// Draws the image at pos, size big, or on the screen of the device frame when the preset has one.
    void draw_scene_viewport(rtti::context& ctx,
                             const ImVec2& size,
                             const ImVec2& pos,
                             const hpp::optional<viewport_device_frame::layout>& device_frame);

    // Handle prefab mode changes
    void handle_prefab_mode_changes(rtti::context& ctx);

    bool is_dragging_{};
    int visualize_passes_{-1};
    float visualize_scale_{1.0f};
    int current_resolution_index_{0};
    /// How this view holds a phone or a tablet preset. The view's own, as its preset is.
    settings::resolution_settings::screen_orientation resolution_orientation_{
        settings::resolution_settings::screen_orientation::portrait};
    /// The render scale the scene renders at in this view: full resolution until the user picks another.
    view_render_scale::state render_scale_{view_render_scale::source::full};
    uint32_t forced_render_width_{0};
    uint32_t forced_render_height_{0};
    scene panel_scene_{"scene_panel"};

    bool gizmo_at_center_{true};

    camera_controller camera_controller_{};
    /// Speed the fly camera settles at, in metres per second. The wheel changes it while flying.
    float camera_fly_speed_{8.0f};
    /// Seconds the viewport keeps showing the fly speed after the wheel changed it.
    float camera_fly_speed_hint_time_{};
    /// True while the orbit drag holds the left button; the pivot stays fixed for the whole drag.
    bool is_orbiting_{};
    math::vec3 camera_orbit_pivot_{0.0f, 0.0f, 0.0f};

    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);

    dd_2d_raii dd_2d_{};
    gizmos_renderer gizmos_{};
    view_culling view_culling_{};
    /// Where the view's image is in the window this frame: every point between the window (the mouse, ImGui drawing)
    /// and the camera goes through it.
    viewport_image view_image_{};

    // Track prefab mode state
    bool was_prefab_mode_{false};

    // Auto-save prefabs when exiting prefab mode
    bool auto_save_prefab_{true};

    // Drag selection state
    bool is_drag_selecting_{false};
    ImVec2 drag_start_pos_{};
    ImVec2 drag_current_pos_{};
    bool was_using_gizmo_{false};
    line_point_edit line_point_edit_{};
    /// The terrain brushes, while a terrain is selected.
    terrain_tool terrain_tool_{};
    foliage_tool foliage_tool_{};
    /// The Path Probe's card and its clicks on the navigation mesh, while the probe shows.
    path_probe_tool path_probe_tool_{};
    /// The terrain tool took the mouse this frame: clicks neither select nor drag a selection.
    bool terrain_tool_has_mouse_ = false;
    /// Whether the terrain's brush was on after the last frame: of two brushes on, the one turned on last stays on.
    bool was_terrain_brush_active_ = false;

    std::string fullscreen_name_{};

    viewport_stats_overlay::state stats_overlay_state_{};
    visualization_menu::state visualization_menu_state_{};
    /// The reference path tracer, while the view shows its image.
    std::unique_ptr<path_tracer> path_tracer_;
    /// The share of the view that shows the path traced image (set_path_tracer_share).
    float path_tracer_share_ = 1.0f;
    path_tracer_settings path_tracer_settings_{};
    gizmos_menu::state gizmos_menu_state_{};
    camera_preview_overlay::state camera_preview_state_{};

    /// Compact drops the text labels; stacked also moves the view bar to a second row.
    panel_toolbar::layout_state toolbar_layout_{};
    /// Height the toolbar rows take off the top of the viewport area. The view cube and the
    /// statistics overlay start below it.
    float toolbar_extent_{};
    /// Tallest a toolbar popup may get before it scrolls: it has to stay inside the panel.
    float toolbar_popup_max_height_{};

    int m_skip_frames_{0};
};
} // namespace unravel
