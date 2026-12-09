#include "nav_status_chip.h"
#include "nav_bake_service.h"

#include <editor/hub/panels/panel_toolbar.h>
#include <editor/imgui/integration/imgui_style.h>

#include <engine/play_mode.h>

#include <imgui/imgui_internal.h>

#include <cmath>

namespace unravel
{

auto get_nav_chip_text(rtti::context& ctx) -> nav_chip_text
{
    nav_chip_text chip;
    if(ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active())
    {
        return chip;
    }
    size_t tiles = 0;
    size_t built = 0;
    size_t building = 0;
    size_t stale = 0;
    size_t waiting = 0;
    size_t problems = 0;
    for(const auto& status : ctx.get_cached<nav_bake_service>().get_statuses())
    {
        problems += status.problems.size();
        if(status.state == nav_volume_state::building)
        {
            tiles += status.tiles;
            built += std::min(status.tiles_built, status.tiles);
            building += status.tiles_building;
        }
        stale += status.state == nav_volume_state::stale ? 1 : 0;
        waiting += status.state == nav_volume_state::waiting ? 1 : 0;
    }
    if(building > 0)
    {
        chip.is_shown = true;
        chip.progress = tiles > 0 ? float(built) / float(tiles) : 0.0f;
        chip.text = fmt::format("Navigation: building {} of {} tiles", building, tiles);
        chip.tooltip = "Tiles build on worker threads and fill in as they finish. Click to open the Navigation window.";
    }
    else if(problems > 0)
    {
        chip.is_shown = true;
        chip.is_warning = true;
        chip.text = fmt::format("Navigation: {} problem{}", problems, problems == 1 ? "" : "s");
        chip.tooltip = "Click to open the Navigation window, which lists them.";
    }
    else if(waiting > 0)
    {
        chip.is_shown = true;
        chip.text = "Navigation: waiting for assets";
        chip.tooltip = "A volume builds once the meshes, terrains or plants it reads have loaded.";
    }
    else if(stale > 0)
    {
        chip.is_shown = true;
        chip.is_warning = true;
        chip.text = fmt::format("Navigation: {} volume{} out of date", stale, stale == 1 ? "" : "s");
        chip.tooltip = "Rebuild Automatically is off. Click to open the Navigation window and build them.";
    }
    return chip;
}

auto draw_nav_status_chip(rtti::context& ctx, const ImRect& view) -> bool
{
    const auto chip = get_nav_chip_text(ctx);
    if(!chip.is_shown)
    {
        return false;
    }
    const float padding = panel_toolbar::get_overlay_padding();
    const float ring = chip.progress >= 0.0f ? ImGui::GetFontSize() + ImGui::GetStyle().ItemSpacing.x : 0.0f;
    const ImVec2 text_size = ImGui::CalcTextSize(chip.text.c_str());
    const ImVec2 card_size(text_size.x + ring + padding * 2.0f + ImGui::GetStyle().FramePadding.x * 2.0f,
                           ImGui::GetFrameHeight() + padding * 2.0f);
    const ImVec2 min(view.Min.x + padding, view.Max.y - padding - card_size.y);
    bool clicked = false;
    if(panel_toolbar::begin_overlay("##navigation_chip", ImRect(min, min + card_size)))
    {
        if(chip.progress >= 0.0f)
        {
            const float radius = ImGui::GetFontSize() * 0.4f;
            const ImVec2 cursor = ImGui::GetCursorScreenPos();
            const ImVec2 center(cursor.x + radius + 1.0f, cursor.y + ImGui::GetFrameHeight() * 0.5f);
            auto* draw_list = ImGui::GetWindowDrawList();
            draw_list->AddCircle(center, radius, ImGui::GetColorU32(ImGuiCol_TextDisabled), 0, 2.0f);
            const float start = -IM_PI * 0.5f;
            draw_list->PathArcTo(center, radius, start, start + IM_PI * 2.0f * chip.progress);
            draw_list->PathStroke(ImGui::GetColorU32(ImGuiCol_CheckMark), 0, 2.0f);
            ImGui::Dummy(ImVec2(ring - ImGui::GetStyle().ItemSpacing.x, ImGui::GetFrameHeight()));
            ImGui::SameLine();
        }
        if(chip.is_warning)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, imgui_style::get_warning_color());
        }
        clicked = ImGui::Button(chip.text.c_str());
        if(chip.is_warning)
        {
            ImGui::PopStyleColor();
        }
        ImGui::SetItemTooltip("%s", chip.tooltip.c_str());
    }
    panel_toolbar::end_overlay();
    return clicked;
}

} // namespace unravel
