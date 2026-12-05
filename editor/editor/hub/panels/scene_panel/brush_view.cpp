#include "brush_view.h"

#include <editor/hub/panels/content_browser_panel/content_browser_item.h>
#include <editor/hub/panels/panel_toolbar.h>
#include <editor/imgui/integration/fonts/icons/icons_material_design_icons.h>
#include <editor/imgui/integration/imgui_style.h>

#include <engine/ecs/components/tag_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/rendering/camera.h>
#include <engine/terrain/ecs/components/terrain_component.h>

#include <entt/entity/registry.hpp>
#include <imgui/imgui_internal.h>

#include <array>
#include <cfloat>
#include <cmath>

namespace unravel
{
namespace brush_view
{

namespace
{
/// Points around a brush's ring.
constexpr int BRUSH_RING_POINTS = 48;
/// The radius a press of [ or ] scales a brush's by.
constexpr float BRUSH_RADIUS_STEP = 1.25f;
/// A card's width, and the least height it keeps however short the view, in font heights.
constexpr float BRUSH_PANEL_WIDTH = 23.0f;
constexpr float BRUSH_PANEL_MIN_HEIGHT = 12.0f;
/// The height of a card's mode buttons, in font heights.
constexpr float BRUSH_MODE_HEIGHT = 1.9f;
/// The width of a card's label column, in font heights.
constexpr float BRUSH_LABEL_WIDTH = 6.0f;
/// The narrowest a palette's card gets, and the space between them, in font heights: the cards of a row share its
/// width.
constexpr float BRUSH_CARD_MIN_WIDTH = 4.4f;
constexpr float BRUSH_CARD_GAP = 0.4f;
/// The luminance above which text on the accent is dark.
constexpr float BRUSH_ACCENT_LIGHT_LUMINANCE = 0.62f;
/// The text of a segment that is not on.
constexpr float BRUSH_SEGMENT_IDLE_TEXT_ALPHA = 0.8f;

/// The text color that reads on @p fill.
auto get_brush_text_color(const ImVec4& fill) -> ImU32
{
    const float luminance = 0.299f * fill.x + 0.587f * fill.y + 0.114f * fill.z;
    return luminance > BRUSH_ACCENT_LIGHT_LUMINANCE ? IM_COL32(0, 0, 0, 255) : IM_COL32(255, 255, 255, 255);
}
} // namespace

auto viewport_to_image(const camera& camera, const ImRect& image, const math::vec3& point) -> ImVec2
{
    const auto& viewport = camera.get_viewport_size();
    return {image.Min.x + (point.x - image.Min.x) * image.GetWidth() / float(viewport.width),
            image.Min.y + (point.y - image.Min.y) * image.GetHeight() / float(viewport.height)};
}

auto get_mouse_ray(const camera& camera, const ImRect& image, math::vec3& start, math::vec3& direction) -> bool
{
    const ImVec2 mouse = ImGui::GetMousePos();
    if(!image.Contains(mouse) || image.GetWidth() <= 0.0f || image.GetHeight() <= 0.0f)
    {
        return false;
    }
    const auto& viewport = camera.get_viewport_size();
    const math::vec2 viewport_point(image.Min.x + (mouse.x - image.Min.x) * float(viewport.width) / image.GetWidth(),
                                    image.Min.y + (mouse.y - image.Min.y) * float(viewport.height) / image.GetHeight());
    if(!camera.viewport_to_ray(viewport_point, start, direction))
    {
        return false;
    }
    direction = math::normalize(direction);
    return true;
}

auto raycast_terrain(const terrain_component& terrain, const math::vec3& start, const math::vec3& direction) -> hpp::optional<math::vec3>
{
    const auto& data = terrain.get_data();
    if(!data)
    {
        return hpp::nullopt;
    }
    const math::vec3 origin = terrain.get_origin();
    const auto hit = data->raycast(start - origin, direction, MAX_RAY_DISTANCE);
    if(!hit)
    {
        return hpp::nullopt;
    }
    return hit->position + origin;
}

auto raycast_terrains(entt::registry& registry, const math::vec3& start, const math::vec3& direction) -> hpp::optional<math::vec3>
{
    hpp::optional<math::vec3> nearest;
    float nearest_distance = 0.0f;
    registry.view<terrain_component, active_component>().each(
        [&](auto /*entity*/, const terrain_component& terrain, auto&& /*active*/)
        {
            const auto hit = raycast_terrain(terrain, start, direction);
            if(!hit)
            {
                return;
            }
            const math::vec3 point = *hit;
            const float distance = math::length(point - start);
            if(!nearest || distance < nearest_distance)
            {
                nearest = point;
                nearest_distance = distance;
            }
        });
    return nearest;
}

void draw_ring(const camera& camera,
               const ImRect& image,
               const std::function<hpp::optional<float>(const math::vec3&)>& ground,
               const math::vec3& point,
               float radius,
               ImU32 color)
{
    std::array<ImVec2, BRUSH_RING_POINTS> ring{};
    int count = 0;
    for(int i = 0; i < BRUSH_RING_POINTS; ++i)
    {
        const float angle = float(i) / float(BRUSH_RING_POINTS) * math::two_pi<float>();
        math::vec3 around = point + math::vec3(std::cos(angle), 0.0f, std::sin(angle)) * radius;
        around.y = ground ? ground(around).value_or(point.y) : point.y;
        if(camera.world_to_view_depth(around) <= 0.0f)
        {
            continue;
        }
        ring[size_t(count++)] = viewport_to_image(camera, image, camera.world_to_viewport(around));
    }
    if(count < 3)
    {
        return;
    }
    auto* draw_list = ImGui::GetWindowDrawList();
    draw_list->AddPolyline(ring.data(), count, color, ImDrawFlags_Closed, 2.0f);
    draw_list->AddCircleFilled(viewport_to_image(camera, image, camera.world_to_viewport(point)), 3.0f, color);
}

void resize_with_keys(float& radius, float min, float max)
{
    if(ImGui::IsKeyPressed(ImGuiKey_LeftBracket))
    {
        radius = std::max(radius / BRUSH_RADIUS_STEP, min);
    }
    if(ImGui::IsKeyPressed(ImGuiKey_RightBracket))
    {
        radius = std::min(radius * BRUSH_RADIUS_STEP, max);
    }
}

auto panel_frame::get_content_bottom() const -> float
{
    return top_left.y + max_height - panel_toolbar::get_overlay_padding();
}

auto begin_panel(const char* id, const ImRect& area, panel_frame& frame) -> bool
{
    const float font = ImGui::GetFontSize();
    const float margin = panel_toolbar::get_bar_margin();
    const float width = ImFloor(font * BRUSH_PANEL_WIDTH);
    frame.top_left = ImVec2(area.Min.x + margin, area.Min.y + margin);
    frame.max_height = ImMax(area.Max.y - margin - frame.top_left.y, font * BRUSH_PANEL_MIN_HEIGHT);
    return panel_toolbar::begin_overlay(id,
                                        ImVec2(frame.top_left.x + width, frame.top_left.y),
                                        width,
                                        frame.max_height);
}

auto end_panel() -> ImRect
{
    panel_toolbar::end_overlay();
    return {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
}

auto get_panel_room() -> float
{
    return ImFloor(ImGui::GetFontSize() * BRUSH_PANEL_WIDTH) + panel_toolbar::get_bar_margin();
}

void draw_panel_header(const char* icon,
                       const char* title,
                       entt::handle entity,
                       bool& is_folded,
                       const std::function<std::string()>& get_summary)
{
    const auto& style = ImGui::GetStyle();
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    const float height = ImGui::GetFrameHeight();
    // The whole row folds and unfolds the card.
    if(ImGui::InvisibleButton("##panel_fold", ImVec2(width, height)))
    {
        is_folded = !is_folded;
    }
    const bool is_hovered = ImGui::IsItemHovered();
    ImGui::SetItemTooltip("%s",
                          is_folded ? "Unfolds the card." : "Folds the card to this row. The brush works on as it is.");
    auto* draw_list = ImGui::GetWindowDrawList();
    if(is_hovered)
    {
        draw_list->AddRectFilled(start,
                                 start + ImVec2(width, height),
                                 ImGui::GetColorU32(ImGuiCol_HeaderHovered),
                                 style.FrameRounding);
    }
    const float text_y = start.y + style.FramePadding.y;
    ImGui::PushFont(ImGui::Font::Bold);
    const std::string heading = std::string(icon) + " " + title;
    const float heading_right = start.x + ImGui::CalcTextSize(heading.c_str()).x;
    draw_list->AddText(ImVec2(start.x, text_y), ImGui::GetColorU32(ImGuiCol_Text), heading.c_str());
    ImGui::PopFont();
    ImGui::RenderIconCentered(draw_list,
                              ImVec2(start.x + width - height * 0.5f, start.y + height * 0.5f),
                              is_folded ? ICON_MDI_CHEVRON_DOWN : ICON_MDI_CHEVRON_UP,
                              ImGui::GetColorU32(is_hovered ? ImGuiCol_Text : ImGuiCol_TextDisabled));
    // Between them, what the folded brush does, or the entity's name, cut short where it would reach the title.
    const auto* tag = entity ? entity.try_get<tag_component>() : nullptr;
    const bool shows_name = tag != nullptr && !tag->name.empty() && tag->name != title;
    const std::string summary = is_folded && get_summary ? get_summary() : std::string();
    const std::string* text = is_folded ? &summary : (shows_name ? &tag->name : nullptr);
    if(text == nullptr || text->empty())
    {
        return;
    }
    const float right = start.x + width - height - style.ItemSpacing.x;
    const float left = heading_right + style.ItemSpacing.x * 2.0f;
    const ImVec2 size = ImGui::CalcTextSize(text->c_str());
    const ImVec2 min(ImMax(left, right - size.x), text_y);
    const ImVec2 max(right, text_y + size.y);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(is_folded ? ImGuiCol_Text : ImGuiCol_TextDisabled));
    ImGui::RenderTextEllipsis(draw_list, min, max, right, text->c_str(), nullptr, &size);
    ImGui::PopStyleColor();
}

auto get_mode_height() -> float
{
    return ImFloor(ImGui::GetFontSize() * BRUSH_MODE_HEIGHT);
}

auto draw_segments(const char* id, const segment* segments, size_t count, float height) -> hpp::optional<size_t>
{
    ImGui::PushID(id);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    const float rounding = ImGui::GetStyle().FrameRounding;
    const float inset = ImMax(1.0f, ImFloor(ImGui::GetFontSize() * 0.12f));
    const ImVec4 accent = imgui_style::get_accent_color();
    auto* draw_list = ImGui::GetWindowDrawList();
    draw_list->AddRectFilled(origin, origin + ImVec2(width, height), ImGui::GetColorU32(ImGuiCol_FrameBg), rounding);
    hpp::optional<size_t> pressed;
    for(size_t index = 0; index < count; ++index)
    {
        const auto& item = segments[index];
        const float left = ImFloor(width * float(index) / float(count));
        const float right = ImFloor(width * float(index + 1) / float(count));
        const ImRect button(origin + ImVec2(left, 0.0f), origin + ImVec2(right, height));
        ImGui::SetCursorScreenPos(button.Min);
        ImGui::PushID(int(index));
        if(ImGui::InvisibleButton("##segment", button.GetSize()))
        {
            pressed = index;
        }
        ImGui::PopID();
        ImGui::SetItemTooltip("%s", item.tooltip);
        const ImRect fill(button.Min + ImVec2(inset, inset), button.Max - ImVec2(inset, inset));
        ImU32 text_color = ImGui::GetColorU32(ImGuiCol_Text, BRUSH_SEGMENT_IDLE_TEXT_ALPHA);
        if(item.is_active)
        {
            draw_list->AddRectFilled(fill.Min, fill.Max, ImGui::ColorConvertFloat4ToU32(accent), rounding);
            text_color = get_brush_text_color(accent);
        }
        else if(ImGui::IsItemHovered() || ImGui::IsItemActive())
        {
            const ImGuiCol fill_color = ImGui::IsItemActive() ? ImGuiCol_ButtonActive : ImGuiCol_ButtonHovered;
            draw_list->AddRectFilled(fill.Min, fill.Max, ImGui::GetColorU32(fill_color), rounding);
            text_color = ImGui::GetColorU32(ImGuiCol_Text);
        }
        const ImVec2 text_size = ImGui::CalcTextSize(item.text);
        draw_list->AddText(ImFloor(button.GetCenter() - text_size * 0.5f), text_color, item.text);
    }
    ImGui::PopID();
    return pressed;
}

void draw_row_label(const char* label, const char* tooltip)
{
    const float start = ImGui::GetCursorPosX();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::SetItemTooltip("%s", tooltip);
    ImGui::SameLine(start + ImGui::GetFontSize() * BRUSH_LABEL_WIDTH);
}

void draw_slider_row(const char* label,
                     float* value,
                     float min,
                     float max,
                     const char* format,
                     const char* tooltip,
                     ImGuiSliderFlags flags)
{
    draw_row_label(label, tooltip);
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::PushID(label);
    ImGui::SliderFloat("##value", value, min, max, format, flags);
    ImGui::PopID();
    ImGui::SetItemTooltip("%s", tooltip);
}

auto draw_card_grid(const char* id,
                    size_t count,
                    float bottom,
                    const std::function<bool(size_t position, float width)>& draw_card) -> hpp::optional<size_t>
{
    hpp::optional<size_t> pressed;
    if(count == 0)
    {
        return pressed;
    }
    const auto& style = ImGui::GetStyle();
    const float font = ImGui::GetFontSize();
    const float gap = ImFloor(font * BRUSH_CARD_GAP);
    // The scrollbar's room is kept either way, so the columns do not change when it comes and goes.
    const float avail = ImGui::GetContentRegionAvail().x - style.ScrollbarSize;
    const size_t columns = size_t(ImMax(1, int((avail + gap) / (font * BRUSH_CARD_MIN_WIDTH + gap))));
    const float card_width = ImFloor((avail - float(columns - 1) * gap) / float(columns));
    const float card_height = get_content_card_height(card_width);
    const size_t rows = (count + columns - 1) / columns;
    const float content_height = float(rows) * (card_height + gap) - gap;
    const float room = bottom - ImGui::GetCursorScreenPos().y;
    const float height = ImMax(ImMin(content_height, room), ImMin(content_height, card_height));
    if(ImGui::BeginChild(id, ImVec2(0.0f, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground))
    {
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(gap, gap));
        ImGuiListClipper clipper;
        clipper.Begin(int(rows), card_height + gap);
        while(clipper.Step())
        {
            for(int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
            {
                for(size_t column = 0; column < columns; ++column)
                {
                    const size_t position = size_t(row) * columns + column;
                    if(position >= count)
                    {
                        break;
                    }
                    if(column > 0)
                    {
                        ImGui::SameLine(0.0f, gap);
                    }
                    ImGui::PushID(int(position));
                    if(draw_card(position, card_width))
                    {
                        pressed = position;
                    }
                    ImGui::PopID();
                }
            }
        }
        ImGui::PopStyleVar();
    }
    ImGui::EndChild();
    return pressed;
}

} // namespace brush_view
} // namespace unravel
