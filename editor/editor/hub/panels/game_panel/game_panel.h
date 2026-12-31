#pragma once
#include "../panel_base.h"
#include <editor/imgui/integration/imgui.h>

#include <base/basetypes.hpp>
#include <context/context.hpp>
#include <engine/frame_times.h>
#include <engine/ecs/ecs.h>
#include <graphics/frame_buffer.h>
#include "../viewport_stats_overlay.h"
#include "../panel_toolbar.h"
#include "../view_render_scale.h"
#include "../visualization_menu.h"

#include <functional>

namespace unravel
{
class imgui_panels;
class camera_component;
class game_panel : public panel_base
{
public:
    game_panel(imgui_panels* parent, const char* name);

    void init(rtti::context& ctx);
    void deinit(rtti::context& ctx);

    void on_frame_update(rtti::context& ctx, const frame_times& times);
    /**
     * @brief Play brings this panel to the front, but the scripts start before it draws again: from now on it counts
     * as shown for a few frames, and the game view's size and device are set before they start, so Start already
     * reads the phone or tablet the preset stands for.
     */
    void on_play_before_begin(rtti::context& ctx);
    void on_frame_before_render(rtti::context& ctx, const frame_times& times);
    void on_frame_render(rtti::context& ctx, const frame_times& times);
    void on_project_opened();

    void draw_ui(rtti::context& ctx) override;
    void on_after_render(rtti::context& ctx) override;
    auto get_window_flags() const -> ImGuiWindowFlags override;

    /**
     * @brief The game's screen as the panel last rendered it: every camera that draws to the screen in its rect, with
     * the screen-space UI over them (rendering_system::render_scene). Captures and tools take the game view from it,
     * so they show what the panel shows.
     * @return The screen, null while no camera draws to it.
     */
    auto get_output() const -> gfx::frame_buffer::ptr;
    /// Calls @p visitor with the pipeline of every game camera that renders: also those the panel does not show.
    static void for_each_rendered_pipeline(rtti::context& ctx, const std::function<void(rendering::pipeline&)>& visitor);
    /// What every game camera that rendered this frame drew, together: also those the panel does not show,
    /// since each costs frame time.
    static auto get_rendered_pipeline_stats(rtti::context& ctx) -> rendering::pipeline_stats;

    /**
     * @brief Renders the game view at exactly @p width x @p height pixels, shown scaled into the
     * panel; 0 x 0 follows the resolution setting and the panel again. Input maps to the rendered
     * pixels either way.
     */
    void set_forced_render_size(uint32_t width, uint32_t height);
    /// Gives every camera of @p scn the size the game view draws it at, also while the panel is hidden or was never drawn.
    void size_cameras(rtti::context& ctx, scene& scn) const;
    auto get_forced_render_size() const -> std::pair<uint32_t, uint32_t>;

private:
    /**
     * @brief Sizes the game view and every camera of @p scn from the panel area of the last draw.
     *
     * Runs in the frame update ahead of the scripts, where the player sizes them too, so a
     * frame's scripts read the size that frame renders at. The area is only known once the
     * panel has been drawn; until then a free-aspect preset leaves the sizes as they are.
     */
    void apply_view_size(rtti::context& ctx, scene& scn) const;
    /// The size the game view renders at: the forced one, the one its preset gives in the panel's area, or, while that
    /// area is not known, the one the view has or a stand-in.
    auto find_view_size(rtti::context& ctx) const -> usize32_t;
    /// Draws the screen and points the input at it, and each camera's GI visualization and labels at its rect of it.
    void draw_screen_image(rtti::context& ctx, const gfx::frame_buffer::ptr& screen, const ImVec2& area_size);
    /// Points the GI visualization of each camera that draws to the screen, and its debug view's labels, at its rect
    /// of the image drawn between @p image_min and @p image_max.
    void apply_camera_visualizations(rtti::context& ctx, const usize32_t& screen_size, const ImVec2& image_min, const ImVec2& image_max);
    /**
     * @brief Lets the game hold the cursor (Cursor.lockState, Cursor.visible) only while play runs and
     * this view has focus. Escape frees it until the view is clicked again, so a locked cursor never
     * keeps the user from the editor.
     */
    void update_cursor_hold(rtti::context& ctx, bool is_view_hovered);

    // Floating toolbar (panel_toolbar), one bar on the right like the view bar of the scene.
    /// Fades the bar out while the game plays, unless the pointer is at the top edge or a
    /// dropdown is open: the image belongs to the game then, HUD corners included. Only a
    /// passive frame rate readout stays.
    void update_toolbar_visibility(rtti::context& ctx, const ImRect& area);
    void draw_toolbar(rtti::context& ctx, const ImRect& area);
    void draw_resolution_dropdown(rtti::context& ctx);
    void draw_ui_debugger_toggle(rtti::context& ctx);
    /// Shows or hides the shapes and labels scripts draw (Gizmos.Draw*); the user's choice is the project's.
    void draw_gizmos_toggle(rtti::context& ctx);
    auto begin_panel(const char* name, ImGuiWindowFlags flags) -> bool override;

    int visualize_passes_{-1};
    int m_skip_frames_{0};

    imgui_panels* parent_{};
    viewport_stats_overlay::state stats_overlay_state_{};
    visualization_menu::state visualization_menu_state_{};

    panel_toolbar::layout_state toolbar_layout_{};
    /// The render scale the game's cameras render at in this view.
    view_render_scale::state render_scale_{};
    /// Opacity of the toolbar, 0 while it stays out of the way of a running game.
    float toolbar_alpha_{1.0f};
    /// Content area of the panel at its last draw, the area the game view is sized against.
    ImVec2 view_area_size_{};
    /// Render size set by set_forced_render_size; 0 x 0 when not forced.
    uint32_t forced_render_width_{0};
    uint32_t forced_render_height_{0};
    std::shared_ptr<int> sentinel_ = std::make_shared<int>();
    /// The screen the last render drew (get_output); null while the panel renders none.
    gfx::frame_buffer::ptr screen_;
    /// Escape freed the cursor; a click in the view gives it back to the game.
    bool is_cursor_released_{};
};
} // namespace unravel
