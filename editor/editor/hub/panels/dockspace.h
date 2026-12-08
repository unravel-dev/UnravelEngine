#pragma once

#include <imgui/imgui.h>

namespace unravel
{
/// The editor's main dock space and the default layout it builds when it has no dock nodes.
class dockspace
{
public:
    /**
     * @brief The dock node a window an editor script opens joins the first time it opens: the Inspector's, so the
     * window is a tab beside it.
     *
     * 0 while the Inspector is not docked; the window then floats in the middle of the editor.
     */
    static auto get_script_window_dock_id() -> ImGuiID;

    void on_frame_ui_render(float headerSize, float footerSize);

    void execute_dock_builder_order_and_focus_workaround();
    void refresh();

    int reset_focus_counter_{-1};

private:
    /// The default layout was built since the focus sequence last ran: the sequence also shows the Inspector's tab.
    bool is_default_layout_new_{false};
};
} // namespace unravel
