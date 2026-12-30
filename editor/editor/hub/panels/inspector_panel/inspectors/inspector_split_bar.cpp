#include "inspector_split_bar.h"

#include <algorithm>

namespace unravel::split_bar
{
namespace
{
/// The height of a bar in frame heights, and the width of a grip in font sizes and at least in pixels.
constexpr float SPLIT_BAR_HEIGHT = 1.25f;
constexpr float SPLIT_BAR_GRIP_WIDTH = 0.5f;
constexpr float SPLIT_BAR_MIN_GRIP_WIDTH = 4.0f;
constexpr ImVec4 SPLIT_BAR_TEXT_COLOR{1.0f, 1.0f, 1.0f, 0.9f};
} // namespace

auto get_height() -> float
{
    return ImGui::GetFrameHeight() * SPLIT_BAR_HEIGHT;
}

auto get_grip_width() -> float
{
    return std::max(ImGui::GetFontSize() * SPLIT_BAR_GRIP_WIDTH, SPLIT_BAR_MIN_GRIP_WIDTH);
}

void draw_label(const ImRect& stretch, std::initializer_list<const char*> labels, ImU32 color)
{
    const float room = stretch.GetWidth() - ImGui::GetStyle().ItemInnerSpacing.x;
    for(const char* label : labels)
    {
        const ImVec2 size = ImGui::CalcTextSize(label);
        if(size.x <= room)
        {
            const ImVec2 center = stretch.GetCenter();
            ImGui::GetWindowDrawList()->AddText(ImVec2(center.x - size.x * 0.5f, center.y - size.y * 0.5f),
                                                color != 0 ? color : ImGui::GetColorU32(SPLIT_BAR_TEXT_COLOR),
                                                label);
            return;
        }
    }
}

auto draw_grip(const ImRect& grip, float x) -> grip_state
{
    ImGui::SetCursorScreenPos(grip.Min);
    ImGui::InvisibleButton("##boundary", grip.GetSize());
    grip_state state;
    state.is_engaged = ImGui::IsItemHovered() || ImGui::IsItemActive();
    // The frame of the press may carry the move that brought the mouse here.
    state.is_dragged =
        ImGui::IsItemActive() && !ImGui::IsItemActivated() && ImGui::GetIO().MouseDelta.x != 0.0f;
    state.is_drag_finished = ImGui::IsItemDeactivatedAfterEdit();
    if(state.is_dragged)
    {
        ImGui::MarkItemEdited(ImGui::GetItemID());
    }
    if(state.is_engaged)
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    }
    // On the whole pixel where the stretches beside it meet.
    ImGui::GetWindowDrawList()->AddLineV(ImRoundSigned(x), grip.Min.y, grip.Max.y,
                                        ImGui::GetColorU32(state.is_engaged ? ImGuiCol_Text : ImGuiCol_Border),
                                        state.is_engaged ? 2.0f : 1.0f,
                                        ImDrawFlags_StrokeCenterBiased);
    return state;
}

} // namespace unravel::split_bar
