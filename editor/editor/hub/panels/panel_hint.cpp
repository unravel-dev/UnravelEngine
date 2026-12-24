#include "panel_hint.h"

#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>

namespace unravel::panel_hint
{
namespace
{

auto calc_wrapped_height(hpp::string_view text, float width) -> float
{
    return ImGui::CalcTextSize(text.data(), text.data() + text.size(), false, width).y;
}

/// Wraps @p text at @p width and centers every line of it.
void draw_centered_text(hpp::string_view text, float start_x, float width)
{
    const char* const text_end = text.data() + text.size();
    const char* line = text.data();
    while(line < text_end)
    {
        const char* const line_end = ImGui::GetFont()->CalcWordWrapPosition(ImGui::GetFontSize(), line, text_end, width);
        const float line_width = ImGui::CalcTextSize(line, line_end).x;
        ImGui::SetCursorPosX(start_x + ImMax(0.0f, (width - line_width) * 0.5f));
        ImGui::TextUnformatted(line, line_end);
        line = ImTextCalcWordWrapNextLineStart(line_end, text_end);
    }
}

} // namespace

void draw_centered(hpp::string_view title, hpp::string_view detail)
{
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    // A wrap width of 0 would mean no wrapping.
    const float width = ImMax(avail.x, 1.0f);
    const ImVec2 origin = ImGui::GetCursorPos();
    const float height = calc_wrapped_height(title, width) + calc_wrapped_height(detail, width);
    ImGui::SetCursorPosY(origin.y + ImMax(0.0f, (avail.y - height) * 0.5f));
    draw_centered_text(title, origin.x, width);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    draw_centered_text(detail, origin.x, width);
    ImGui::PopStyleColor();
}

} // namespace unravel::panel_hint
