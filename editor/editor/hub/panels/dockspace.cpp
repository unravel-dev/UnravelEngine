#include "dockspace.h"
#include "panels_defs.h"

#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>

#include <vector>

namespace unravel
{

namespace
{
void build_dockspace(ImGuiID dockspace_id /*, ImVec2 size*/)
{
    ImGui::DockBuilderRemoveNode(dockspace_id); // Clear out existing layout

    const ImGuiDockNodeFlags dockNodeFlags = ImGuiDockNodeFlags_None;
    ImGui::DockBuilderAddNode(dockspace_id, dockNodeFlags); // Add empty node

    ImGuiID dock_main_id = dockspace_id;
    ImGuiID dock_right_id = ImGui::DockBuilderSplitNode(dock_main_id, ImGuiDir_Right, 0.2f, nullptr, &dock_main_id);
    ImGuiID dock_right_down_id =
        ImGui::DockBuilderSplitNode(dock_right_id, ImGuiDir_Down, 0.3f, nullptr, &dock_right_id);

    ImGuiID dock_down_id = ImGui::DockBuilderSplitNode(dock_main_id, ImGuiDir_Down, 0.3f, nullptr, &dock_main_id);
    ImGuiID dock_down_right_id =
        ImGui::DockBuilderSplitNode(dock_down_id, ImGuiDir_Right, 0.6f, nullptr, &dock_down_id);

    ImGuiID dock_left_id = ImGui::DockBuilderSplitNode(dock_main_id, ImGuiDir_Left, 0.2f, nullptr, &dock_main_id);
    ImGui::DockBuilderDockWindow(HIERARCHY_VIEW, dock_left_id);
    ImGui::DockBuilderDockWindow(INSPECTOR_VIEW, dock_right_id);
    ImGui::DockBuilderDockWindow(PROFILER_VIEW, dock_right_down_id);
    ImGui::DockBuilderDockWindow(LAYOUTS_VIEW, dock_right_down_id);

    ImGui::DockBuilderDockWindow(CONSOLE_VIEW, dock_down_id);

    ImGui::DockBuilderDockWindow(CONTENT_VIEW, dock_down_id);
    ImGui::DockBuilderDockWindow(SCENE_VIEW, dock_main_id);
    ImGui::DockBuilderDockWindow(GAME_VIEW, dock_main_id);

    ImGui::DockBuilderFinish(dockspace_id);
}
} // namespace

auto dockspace::get_script_window_dock_id() -> ImGuiID
{
    const ImGuiWindow* inspector = ImGui::FindWindowByName(INSPECTOR_VIEW);
    return inspector != nullptr ? inspector->DockId : 0;
}

void dockspace::on_frame_ui_render(float headerSize, float footerSize)
{
    const ImGuiDockNodeFlags dockspace_flags = ImGuiDockNodeFlags_None;
    ImGuiWindowFlags windowFlags = 0;
    windowFlags |=
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize;
    windowFlags |= ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoFocusOnAppearing;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImVec2 dockspaceSize = ImVec2(viewport->WorkSize.x, viewport->WorkSize.y - headerSize - footerSize);
    const ImVec2 dockspacePos = ImVec2(viewport->WorkPos.x, viewport->WorkPos.y + headerSize);
    ImGui::SetNextWindowPos(dockspacePos);
    ImGui::SetNextWindowSize(dockspaceSize);
    // Like the header and footer: the dock space host always lives in the main window. Left to
    // ImGui, it gets a platform window of its own whenever the merge into the main viewport fails
    // on the frame it appears.
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));

    ImGui::Begin("Engine Dock Space", nullptr, windowFlags);

    auto dockspace_id = ImGui::GetID("Dockspace");

    if(!ImGui::DockBuilderGetNode(dockspace_id))
    {
        build_dockspace(dockspace_id);
        refresh();
        is_default_layout_new_ = true;
    }
    ImGui::DockSpace(dockspace_id, dockspaceSize, dockspace_flags);
    ImGui::End();

    ImGui::PopStyleVar();
}

void dockspace::refresh()
{
    reset_focus_counter_ = -1;
}

void dockspace::execute_dock_builder_order_and_focus_workaround()
{
    // only execute if we are in the second frame of our program
    int& i = reset_focus_counter_;

    /// A tab the sequence shows, and whether only a default layout built now asks for it.
    struct focused_dock_tab
    {
        const char* name;
        bool is_for_new_layout;
    };
    // The Inspector's node holds the windows opened by scripts in a default layout built now, and shows the tab added
    // last. In a layout read back, that node shows the tab it was left on.
    static const std::vector<focused_dock_tab> focused_dock_tabs{{SCENE_VIEW, false},
                                                                 {INSPECTOR_VIEW, true},
                                                                 {CONTENT_VIEW, false},
                                                                 {PROFILER_VIEW, false}};

    int tabs_count = int(focused_dock_tabs.size());
    if(i < tabs_count)
    {
        for(int tab_idx = 0; tab_idx < tabs_count; ++tab_idx)
        {
            const auto& tab = focused_dock_tabs[tab_idx];
            if(i == tab_idx && (!tab.is_for_new_layout || is_default_layout_new_))
            {
                ImGui::FocusWindow(ImGui::FindWindowByName(tab.name));
            }
        }

        i++;
    }
    if(i >= tabs_count)
    {
        is_default_layout_new_ = false;
    }

    
}

} // namespace unravel
