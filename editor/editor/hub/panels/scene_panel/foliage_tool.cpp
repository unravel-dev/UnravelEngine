#include "foliage_tool.h"
#include "brush_view.h"

#include <editor/editing/editing_manager.h>
#include <editor/editing/thumbnail_manager.h>
#include <editor/foliage/foliage_brush.h>
#include <editor/hub/panels/content_browser_panel/content_browser_item.h>
#include <editor/hub/panels/panel_toolbar.h>
#include <editor/imgui/integration/fonts/icons/icons_material_design_icons.h>
#include <editor/imgui/integration/imgui_style.h>
#include <editor/shortcuts.h>

#include <engine/ecs/components/tag_component.h>
#include <engine/engine.h>
#include <engine/foliage/ecs/components/foliage_component.h>
#include <engine/foliage/ecs/systems/foliage_system.h>
#include <engine/foliage/foliage_query.h>
#include <engine/play_mode.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/ecs/components/camera_component.h>
#include <engine/rendering/mesh.h>

#include <logging/logging.h>

#include <imgui/imgui_internal.h>
#include <imgui_widgets/utils.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <string>
#include <vector>

namespace unravel
{

namespace
{
constexpr float FOLIAGE_TOOL_MIN_RADIUS = 0.5f;
constexpr float FOLIAGE_TOOL_MAX_RADIUS = 200.0f;
/// The outline of the selected plant.
constexpr ImU32 FOLIAGE_SELECTED_PLANT_COLOR = IM_COL32(255, 200, 60, 230);
/// The card's width, and the least height it keeps however short the view, in font heights.
constexpr float FOLIAGE_PANEL_WIDTH = 23.0f;
constexpr float FOLIAGE_PANEL_MIN_HEIGHT = 12.0f;
/// The height of the mode buttons, in font heights.
constexpr float FOLIAGE_MODE_HEIGHT = 1.9f;
/// The width of the brush settings' label column, in font heights.
constexpr float FOLIAGE_LABEL_WIDTH = 4.5f;
/// The narrowest a type's card gets in the palette, and the space between cards, in font heights: the cards of a row
/// share its width.
constexpr float FOLIAGE_TYPE_CARD_MIN_WIDTH = 4.4f;
constexpr float FOLIAGE_TYPE_CARD_GAP = 0.4f;
/// The card's title.
constexpr const char* FOLIAGE_PANEL_TITLE = "Foliage";
/// The palette shows its search from this many types on.
constexpr size_t FOLIAGE_PALETTE_SEARCH_MIN_TYPES = 9;
/// The luminance above which text on the accent is dark.
constexpr float FOLIAGE_ACCENT_LIGHT_LUMINANCE = 0.62f;
/// The text of a mode that is not on.
constexpr float FOLIAGE_MODE_IDLE_TEXT_ALPHA = 0.8f;
constexpr const char* FOLIAGE_TYPE_CLICK_HINT = "Click chooses this type alone. Ctrl+click adds or removes it, and "
                                                "Shift+click chooses the types from the last one clicked to this one.";

/// Whether the gizmo moved, turned or scaled a plant from @p before to @p after by more than the float noise of a press
/// that does not drag: a millimetre of travel, or a millionth of the plant's distance from the origin where float
/// steps grow past that, or a ten-thousandth of the plant's size along its axes.
auto is_plant_matrix_changed(const math::mat4& before, const math::mat4& after) -> bool
{
    const float size = std::max(math::length(math::vec3(before[0])), 1e-3f);
    for(int axis = 0; axis < 3; ++axis)
    {
        if(math::length(math::vec3(after[axis] - before[axis])) > 1e-4f * size)
        {
            return true;
        }
    }
    const float travel = std::max(1e-3f, math::length(math::vec3(before[3])) * 1e-6f);
    return math::length(math::vec3(after[3] - before[3])) > travel;
}

/// @p dragged, which a scale gizmo made from @p start, scaled as a whole: by the axis whose length changed most, as the
/// uniform gizmo's axis handles scale one axis alone.
auto make_uniform_scale(const math::mat4& start, const math::mat4& dragged) -> math::mat4
{
    float ratio = 1.0f;
    for(int axis = 0; axis < 3; ++axis)
    {
        const float before = math::length(math::vec3(start[axis]));
        const float now = before > 0.0f ? math::length(math::vec3(dragged[axis])) / before : 1.0f;
        ratio = std::abs(now - 1.0f) > std::abs(ratio - 1.0f) ? now : ratio;
    }
    math::mat4 uniform = start;
    for(int axis = 0; axis < 3; ++axis)
    {
        uniform[axis] = start[axis] * ratio;
    }
    return uniform;
}

/// One button of a segmented control: its text, its tooltip and whether it is on.
struct foliage_segment
{
    const char* text;
    const char* tooltip;
    bool is_active;
};

/// The text color that reads on @p fill.
auto get_foliage_text_color(const ImVec4& fill) -> ImU32
{
    const float luminance = 0.299f * fill.x + 0.587f * fill.y + 0.114f * fill.z;
    return luminance > FOLIAGE_ACCENT_LIGHT_LUMINANCE ? IM_COL32(0, 0, 0, 255) : IM_COL32(255, 255, 255, 255);
}

/**
 * @brief Buttons of equal width on one rounded track across the rest of the line, @p height tall, the ones that are
 * on filled with the theme's accent.
 * @return The index of the button pressed; none without a press.
 */
template<size_t Count>
auto draw_foliage_segments(const char* id, const std::array<foliage_segment, Count>& segments, float height)
    -> hpp::optional<size_t>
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
    for(size_t index = 0; index < Count; ++index)
    {
        const auto& segment = segments[index];
        const float left = ImFloor(width * float(index) / float(Count));
        const float right = ImFloor(width * float(index + 1) / float(Count));
        const ImRect button(origin + ImVec2(left, 0.0f), origin + ImVec2(right, height));
        ImGui::SetCursorScreenPos(button.Min);
        ImGui::PushID(int(index));
        if(ImGui::InvisibleButton("##segment", button.GetSize()))
        {
            pressed = index;
        }
        ImGui::PopID();
        ImGui::SetItemTooltip("%s", segment.tooltip);
        const ImRect fill(button.Min + ImVec2(inset, inset), button.Max - ImVec2(inset, inset));
        ImU32 text_color = ImGui::GetColorU32(ImGuiCol_Text, FOLIAGE_MODE_IDLE_TEXT_ALPHA);
        if(segment.is_active)
        {
            draw_list->AddRectFilled(fill.Min, fill.Max, ImGui::ColorConvertFloat4ToU32(accent), rounding);
            text_color = get_foliage_text_color(accent);
        }
        else if(ImGui::IsItemHovered() || ImGui::IsItemActive())
        {
            const ImGuiCol fill_color = ImGui::IsItemActive() ? ImGuiCol_ButtonActive : ImGuiCol_ButtonHovered;
            draw_list->AddRectFilled(fill.Min, fill.Max, ImGui::GetColorU32(fill_color), rounding);
            text_color = ImGui::GetColorU32(ImGuiCol_Text);
        }
        const ImVec2 text_size = ImGui::CalcTextSize(segment.text);
        draw_list->AddText(ImFloor(button.GetCenter() - text_size * 0.5f), text_color, segment.text);
    }
    ImGui::PopID();
    return pressed;
}

/// A row's label in the card's label column; the row's control follows on the same line.
void draw_foliage_row_label(const char* label, const char* tooltip)
{
    const float start = ImGui::GetCursorPosX();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::SetItemTooltip("%s", tooltip);
    ImGui::SameLine(start + ImGui::GetFontSize() * FOLIAGE_LABEL_WIDTH);
}

/// A slider across its row, its label in the card's label column.
void draw_foliage_slider_row(const char* label,
                             float* value,
                             float min,
                             float max,
                             const char* format,
                             const char* tooltip,
                             ImGuiSliderFlags flags = ImGuiSliderFlags_None)
{
    draw_foliage_row_label(label, tooltip);
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::PushID(label);
    ImGui::SliderFloat("##value", value, min, max, format, flags);
    ImGui::PopID();
    ImGui::SetItemTooltip("%s", tooltip);
}

/// @p count with its thousands set apart: 12,345.
auto format_foliage_count(size_t count) -> std::string
{
    std::string digits = std::to_string(count);
    for(size_t at = digits.size(); at > 3; at -= 3)
    {
        digits.insert(at - 3, 1, ',');
    }
    return digits;
}

/// How many of the palette entries @p chosen names the component's @p types hold: the brush passes over the others,
/// which another Foliage component's palette may hold.
auto count_foliage_chosen_types(const std::vector<uint16_t>& chosen, size_t types) -> size_t
{
    return size_t(std::count_if(chosen.begin(),
                                chosen.end(),
                                [types](uint16_t entry)
                                {
                                    return entry < types;
                                }));
}

/// "1 plant", "12,345 plants".
auto format_foliage_plants(size_t count) -> std::string
{
    return format_foliage_count(count) + (count == 1 ? " plant" : " plants");
}
} // namespace

auto foliage_tool::find_foliage(editing_manager& em) -> entt::handle
{
    return brush_view::find_selected<foliage_component>(em);
}

auto foliage_tool::update(rtti::context& ctx, editing_manager& em, const camera_component& view, const ImRect& image, bool is_mouse_taken)
    -> bool
{
    const auto& camera = view.get_camera();
    auto& brushes = ctx.get_cached<foliage_brush_service>();
    // A store whose file was read back stale since the last stroke takes the newest content back before it is drawn.
    brushes.check_reloads();
    const auto foliage = find_foliage(em);
    // Another entity selected lets go the plant selected in the one shown before.
    if(foliage != shown_foliage_)
    {
        // A drag of the plant of the entity shown before ends here: the view draws no gizmo for it any more.
        end_plant_drag(ctx);
        if(shown_foliage_)
        {
            brushes.select_plant(shown_foliage_, 0);
        }
        shown_foliage_ = foliage;
    }
    brushes.let_go_missing_plant(foliage);
    const bool is_playing = ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active();
    if(!foliage || !brushes.is_tool_active || is_playing)
    {
        if(is_stroking_)
        {
            brushes.end_stroke(ctx);
            is_stroking_ = false;
        }
        // Select: a click picks a plant of the selected Foliage component, or selects as without the tool. A press
        // that picked one keeps the mouse until it is let go, so the view's box selection does not start from it.
        if(foliage && !is_playing)
        {
            draw_selected_plant(ctx, foliage, view, image);
            const bool picks = !is_mouse_taken && pick_plant(ctx, em, foliage, view, image);
            is_holding_pick_ = picks || (is_holding_pick_ && ImGui::IsMouseDown(ImGuiMouseButton_Left));
            return is_holding_pick_;
        }
        is_holding_pick_ = false;
        return false;
    }
    is_holding_pick_ = false;
    if(ImGui::IsItemHovered())
    {
        brush_view::resize_with_keys(brushes.settings.radius, FOLIAGE_TOOL_MIN_RADIUS, FOLIAGE_TOOL_MAX_RADIUS);
    }
    auto& registry = *foliage.registry();
    hpp::optional<math::vec3> point;
    math::vec3 start;
    math::vec3 direction;
    if(ImGui::IsItemHovered() && brush_view::get_mouse_ray(camera, image, start, direction))
    {
        point = brush_view::raycast_terrains(registry, start, direction);
    }
    const bool is_hovered = point.has_value();
    const bool starts = is_hovered && ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGuizmo::IsOver() &&
                        !ImGui::IsKeyDown(shortcuts::modifier_camera_orbit);
    if(starts)
    {
        is_stroking_ = true;
    }
    if(is_stroking_ && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
    {
        brushes.end_stroke(ctx);
        is_stroking_ = false;
    }
    if(is_stroking_ && is_hovered)
    {
        auto brush = brushes.settings;
        brush.invert = ImGui::GetIO().KeyShift;
        brushes.apply(ctx, foliage, brush, *point);
    }
    if(is_hovered)
    {
        const bool erases = brushes.settings.mode == foliage_brush_mode::erase || ImGui::GetIO().KeyShift;
        const ImU32 color = erases ? IM_COL32(255, 140, 110, 230) : IM_COL32(130, 230, 120, 230);
        brush_view::draw_ring(
            camera,
            image,
            [&registry](const math::vec3& around) -> hpp::optional<float>
            {
                math::vec3 ground;
                math::vec3 normal;
                return foliage_brush_service::find_ground(registry, around, ground, normal) ? hpp::optional<float>(ground.y)
                                                                                           : hpp::optional<float>();
            },
            *point,
            brushes.settings.radius,
            color);
    }
    return is_hovered || is_stroking_;
}

auto foliage_tool::pick_plant(rtti::context& ctx, editing_manager& em, entt::handle foliage, const camera_component& view, const ImRect& image)
    -> bool
{
    const auto& camera = view.get_camera();
    const bool is_click = ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGuizmo::IsOver() &&
                          !ImGui::IsKeyDown(shortcuts::modifier_camera_orbit);
    math::vec3 start;
    math::vec3 direction;
    if(!is_click || !brush_view::get_mouse_ray(camera, image, start, direction))
    {
        return false;
    }
    auto* scn = em.get_active_scene(ctx);
    const auto hit = scn != nullptr ? foliage_brush_service::pick_visible_plant(ctx, *scn, foliage, scene_ray{start, direction}, view)
                                    : hpp::nullopt;
    ctx.get_cached<foliage_brush_service>().select_plant(foliage, hit ? hit->id : 0);
    return hit.has_value();
}

void foliage_tool::draw_selected_plant(rtti::context& ctx, entt::handle foliage, const camera_component& view, const ImRect& image)
{
    const auto& camera = view.get_camera();
    auto& brushes = ctx.get_cached<foliage_brush_service>();
    const uint32_t id = brushes.get_selected_plant(foliage);
    const auto plant = brushes.find_plant(foliage, id);
    // The box where the plant is drawn: in an unevenly scaled component it leans with the component, as the plant does.
    const auto drawn = brushes.find_plant_matrix(ctx, foliage, id, view);
    if(!plant || !drawn)
    {
        return;
    }
    const auto shape = get_foliage_palette_mesh(foliage.get<foliage_component>(), plant->type);
    if(!shape || !shape->get_bounds().is_populated())
    {
        return;
    }
    const auto& bounds = shape->get_bounds();
    const math::mat4& matrix = *drawn;
    std::array<ImVec2, 8> corners;
    std::array<bool, 8> in_front{};
    for(size_t corner = 0; corner < corners.size(); ++corner)
    {
        const math::vec3 local((corner & 1u) != 0 ? bounds.max.x : bounds.min.x,
                               (corner & 2u) != 0 ? bounds.max.y : bounds.min.y,
                               (corner & 4u) != 0 ? bounds.max.z : bounds.min.z);
        const math::vec3 world = math::vec3(matrix * math::vec4(local, 1.0f));
        // A corner behind the camera has no place in the view: its edges are not drawn, the others are.
        in_front[corner] = math::dot(world - camera.get_position(), camera.z_unit_axis()) > camera.get_near_clip();
        if(in_front[corner])
        {
            corners[corner] = brush_view::viewport_to_image(camera, image, camera.world_to_viewport(world));
        }
    }
    constexpr std::array<std::pair<int, int>, 12> edges = {{{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}}};
    auto* draw_list = ImGui::GetWindowDrawList();
    draw_list->PushClipRect(image.Min, image.Max, true);
    for(const auto& [from, to] : edges)
    {
        if(in_front[size_t(from)] && in_front[size_t(to)])
        {
            draw_list->AddLine(corners[size_t(from)], corners[size_t(to)], FOLIAGE_SELECTED_PLANT_COLOR, 1.5f);
        }
    }
    draw_list->PopClipRect();
}

auto foliage_tool::manipulate_plant(rtti::context& ctx, editing_manager& em, const camera& camera, const float* snap) -> bool
{
    auto& brushes = ctx.get_cached<foliage_brush_service>();
    const auto foliage = find_foliage(em);
    const bool is_playing = ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active();
    // While playing, and while a brush paints or erases, the entity keeps its own gizmo: plants are edited in edit mode
    // with Select.
    const uint32_t id = foliage && !is_playing && !brushes.is_tool_active ? brushes.get_selected_plant(foliage) : 0;
    const auto plant = brushes.find_plant(foliage, id);
    if(!plant)
    {
        // A plant that went away while its gizmo was dragged (Delete, an undo) ends the drag here, this frame: the
        // entity's gizmo, which the view draws once no plant is selected, does not carry it on.
        const bool was_dragging = is_dragging_plant_ && ImGuizmo::IsUsing();
        end_plant_drag(ctx);
        return was_dragging;
    }
    // Plants scale as a whole: the scale gizmo is the uniform one, whose axis handles scale the whole plant too.
    const auto operation = em.operation == ImGuizmo::SCALE    ? ImGuizmo::SCALEU
                           : em.operation == ImGuizmo::ROTATE ? ImGuizmo::ROTATE
                                                              : ImGuizmo::TRANSLATE;
    // A drag turns the tool's own matrix from the press to the release: the store rounds a plant's turn, which would
    // swallow the small turn of each frame of a slow drag.
    if(!ImGuizmo::IsUsing())
    {
        gizmo_plant_ = id;
        gizmo_matrix_ = get_foliage_plant_matrix(*plant);
        applied_matrix_ = gizmo_matrix_;
        drag_start_matrix_ = gizmo_matrix_;
        is_move_refusal_told_ = false;
    }
    // The press that picked the plant is not a press on the gizmo that appears under it.
    ImGuizmo::Enable(!is_holding_pick_);
    ImGuizmo::Manipulate(camera.get_view(),
                         camera.get_projection_unjittered(),
                         operation,
                         em.mode,
                         math::value_ptr(gizmo_matrix_),
                         nullptr,
                         snap);
    is_dragging_plant_ = ImGuizmo::IsUsing();
    if(is_dragging_plant_ && operation == ImGuizmo::SCALEU)
    {
        gizmo_matrix_ = make_uniform_scale(drag_start_matrix_, gizmo_matrix_);
    }
    if(is_dragging_plant_)
    {
        // The edit opens with the first real change, and a move waits for one: a press that does not drag leaves the
        // plant as it is and adds no undo step.
        const bool is_changed = gizmo_plant_ == id && is_plant_matrix_changed(applied_matrix_, gizmo_matrix_);
        // An edit something else closed meanwhile (an MCP stroke ends the open one) opens again.
        if(is_changed && (!is_moving_plant_ || !brushes.is_editing_plants(foliage)))
        {
            is_moving_plant_ = brushes.begin_plant_edit(ctx, foliage);
        }
        std::string refused;
        if(is_changed && is_moving_plant_)
        {
            if(brushes.move_plant(ctx, foliage, id, make_foliage_world_instance(gizmo_matrix_, plant->type), &refused))
            {
                applied_matrix_ = gizmo_matrix_;
            }
            else if(!is_move_refusal_told_)
            {
                // The plant stays where the store kept it; the gizmo snaps back to it on release.
                APPLOG_WARNING("The plant was not moved there. {}", refused);
                is_move_refusal_told_ = true;
            }
        }
    }
    else if(is_moving_plant_)
    {
        brushes.end_stroke(ctx);
        is_moving_plant_ = false;
    }
    return true;
}

void foliage_tool::end_plant_drag(rtti::context& ctx)
{
    if(is_moving_plant_)
    {
        ctx.get_cached<foliage_brush_service>().end_stroke(ctx);
        is_moving_plant_ = false;
    }
    if(is_dragging_plant_ && ImGuizmo::IsUsing())
    {
        ImGuizmo::Enable(false);
    }
    is_dragging_plant_ = false;
}

auto foliage_tool::delete_selected_plant(rtti::context& ctx, editing_manager& em) -> bool
{
    auto& brushes = ctx.get_cached<foliage_brush_service>();
    const auto foliage = find_foliage(em);
    const bool is_playing = ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active();
    // A plant selected in edit mode with Select takes the key, also while its store loads again: the entity is not
    // what the press meant.
    if(!foliage || is_playing || brushes.is_tool_active || !brushes.holds_plant_selection(foliage))
    {
        return false;
    }
    const uint32_t id = brushes.get_selected_plant(foliage);
    if(id == 0)
    {
        return true;
    }
    brushes.erase_instances(ctx, foliage, {id});
    brushes.select_plant(foliage, 0);
    return true;
}

void foliage_tool::draw_header(entt::handle foliage)
{
    ImGui::PushFont(ImGui::Font::Bold);
    ImGui::AlignTextToFramePadding();
    ImGui::Text(ICON_MDI_SPROUT " %s", FOLIAGE_PANEL_TITLE);
    ImGui::PopFont();
    const auto* tag = foliage.try_get<tag_component>();
    if(tag == nullptr || tag->name.empty() || tag->name == FOLIAGE_PANEL_TITLE)
    {
        return;
    }
    // The entity's name at the right end of the title, cut short where it would reach the tool's name.
    ImGui::SameLine();
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const float right = start.x + ImGui::GetContentRegionAvail().x;
    const ImVec2 size = ImGui::CalcTextSize(tag->name.c_str());
    const ImVec2 min(ImMax(start.x, right - size.x), start.y + ImGui::GetStyle().FramePadding.y);
    const ImVec2 max(right, min.y + size.y);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), min, max, right, tag->name.c_str(), nullptr, &size);
    ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(ImGui::GetContentRegionAvail().x, ImGui::GetFrameHeight()));
}

void foliage_tool::draw_modes(foliage_brush_service& brushes)
{
    auto& brush = brushes.settings;
    const std::array<foliage_segment, 3> modes = {{
        {ICON_MDI_CURSOR_DEFAULT " Select",
         "A click on one of the component's plants selects that plant: the gizmo moves, turns and scales it, and "
         "Delete removes it. Other clicks select as they do without the foliage tool.",
         !brushes.is_tool_active},
        {ICON_MDI_BRUSH " Paint",
         "Places plants of the chosen types on the ground under the brush, up to their density and keeping their "
         "spacing. Hold Shift to erase them.",
         brushes.is_tool_active && brush.mode == foliage_brush_mode::paint},
        {ICON_MDI_ERASER " Erase",
         "Removes the plants under the brush.",
         brushes.is_tool_active && brush.mode == foliage_brush_mode::erase},
    }};
    const auto pressed =
        draw_foliage_segments("##foliage_modes", modes, ImFloor(ImGui::GetFontSize() * FOLIAGE_MODE_HEIGHT));
    if(!pressed)
    {
        return;
    }
    brushes.is_tool_active = *pressed != 0;
    if(*pressed != 0)
    {
        brush.mode = *pressed == 1 ? foliage_brush_mode::paint : foliage_brush_mode::erase;
    }
}

void foliage_tool::draw_brush_settings(foliage_brush_settings& brush)
{
    draw_foliage_slider_row("Radius",
                            &brush.radius,
                            FOLIAGE_TOOL_MIN_RADIUS,
                            FOLIAGE_TOOL_MAX_RADIUS,
                            "%.1f m",
                            "The brush's radius, in metres. [ and ] make it smaller and larger.",
                            ImGuiSliderFlags_Logarithmic);
    if(brush.mode == foliage_brush_mode::paint)
    {
        draw_foliage_slider_row(
            "Density",
            &brush.density,
            0.0f,
            2.0f,
            "%.2f",
            "The share of each type's Density the brush paints to: 1 paints each type at its own Density.");
        return;
    }
    constexpr const char* tooltip =
        "Which plants the brush removes: of every type, or of the types chosen in the palette.";
    draw_foliage_row_label("Removes", tooltip);
    const std::array<foliage_segment, 2> choices = {{
        {"Every Type", "Removes the plants of every type under the brush.", !brush.erase_chosen_only},
        {"Chosen Types", "Removes only the plants of the types chosen in the palette.", brush.erase_chosen_only},
    }};
    if(const auto pressed = draw_foliage_segments("##erase_types", choices, ImGui::GetFrameHeight()))
    {
        brush.erase_chosen_only = *pressed == 1;
    }
}

void foliage_tool::choose_type(std::vector<uint16_t>& chosen, const std::vector<uint16_t>& shown, uint16_t index)
{
    const auto& io = ImGui::GetIO();
    const auto found = std::find(chosen.begin(), chosen.end(), index);
    if(io.KeyCtrl)
    {
        if(found != chosen.end())
        {
            chosen.erase(found);
        }
        else
        {
            chosen.push_back(index);
        }
    }
    else if(io.KeyShift)
    {
        // The run between the anchor and the entry, in the order the palette shows them.
        const auto to = std::find(shown.begin(), shown.end(), index);
        auto from = std::find(shown.begin(), shown.end(), palette_anchor_);
        from = from != shown.end() ? from : to;
        const auto [first, last] = std::minmax(from, to);
        for(auto entry = first; entry != shown.end() && entry <= last; ++entry)
        {
            if(std::find(chosen.begin(), chosen.end(), *entry) == chosen.end())
            {
                chosen.push_back(*entry);
            }
        }
        return;
    }
    else
    {
        chosen.assign(1, index);
    }
    palette_anchor_ = index;
}

void foliage_tool::draw_palette(rtti::context& ctx, entt::handle foliage, foliage_brush_service& brushes, float bottom)
{
    const auto& component = foliage.get<foliage_component>();
    const auto& types = component.get_types();
    auto& brush = brushes.settings;
    auto& chosen = brush.types;
    if(types.empty())
    {
        ImGui::TextWrapped("The Foliage component has no types yet. Add Foliage Types under Types in the Inspector to paint them.");
        return;
    }

    std::vector<std::string> names(types.size());
    std::vector<uint16_t> shown;
    shown.reserve(types.size());
    for(size_t index = 0; index < types.size(); ++index)
    {
        names[index] = get_foliage_palette_name(component, index);
        if(palette_filter_.PassFilter(names[index].c_str()))
        {
            shown.push_back(uint16_t(index));
        }
    }

    // The title row: the count chosen, and All and None for the types the search shows.
    const auto& style = ImGui::GetStyle();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Types");
    ImGui::SameLine();
    ImGui::TextDisabled("%zu of %zu chosen", count_foliage_chosen_types(chosen, types.size()), types.size());
    const float all_width = ImGui::CalcTextSize("All").x + style.FramePadding.x * 2.0f;
    const float none_width = ImGui::CalcTextSize("None").x + style.FramePadding.x * 2.0f;
    ImGui::SameLine();
    const float buttons_left =
        ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - all_width - none_width - style.ItemSpacing.x;
    ImGui::SetCursorPosX(ImMax(ImGui::GetCursorPosX(), buttons_left));
    if(ImGui::Button("All"))
    {
        for(const uint16_t entry : shown)
        {
            if(std::find(chosen.begin(), chosen.end(), entry) == chosen.end())
            {
                chosen.push_back(entry);
            }
        }
    }
    ImGui::SetItemTooltip("%s", "Chooses every type the palette shows.");
    ImGui::SameLine();
    if(ImGui::Button("None"))
    {
        chosen.erase(std::remove_if(chosen.begin(),
                                    chosen.end(),
                                    [&](uint16_t entry)
                                    {
                                        return std::find(shown.begin(), shown.end(), entry) != shown.end();
                                    }),
                     chosen.end());
    }
    ImGui::SetItemTooltip("%s", "Leaves out every type the palette shows.");
    if(types.size() >= FOLIAGE_PALETTE_SEARCH_MIN_TYPES || palette_filter_.IsActive())
    {
        ImGui::DrawFilterWithHint(palette_filter_, ICON_MDI_MAGNIFY " Search types", -FLT_MIN);
        ImGui::SetItemTooltip("%s", "Shows only the types whose names hold this text.");
    }
    if(shown.empty())
    {
        ImGui::TextDisabled("%s", "No type's name holds the search.");
        return;
    }

    // The cards, in rows that fill the width, scrolling within the room the card leaves.
    const float font = ImGui::GetFontSize();
    const float gap = ImFloor(font * FOLIAGE_TYPE_CARD_GAP);
    // The scrollbar's room is kept either way, so the columns do not change when it comes and goes.
    const float avail = ImGui::GetContentRegionAvail().x - style.ScrollbarSize;
    const size_t columns = size_t(ImMax(1, int((avail + gap) / (font * FOLIAGE_TYPE_CARD_MIN_WIDTH + gap))));
    const float card_width = ImFloor((avail - float(columns - 1) * gap) / float(columns));
    const float card_height = get_content_card_height(card_width);
    const size_t rows = (shown.size() + columns - 1) / columns;
    const float content_height = float(rows) * (card_height + gap) - gap;
    const float room = bottom - ImGui::GetCursorScreenPos().y;
    const float height = ImMax(ImMin(content_height, room), ImMin(content_height, card_height));
    if(!ImGui::BeginChild("##palette_cards", ImVec2(0.0f, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground))
    {
        ImGui::EndChild();
        return;
    }
    const auto& stats = get_stats(ctx, foliage);
    auto& thumbnails = ctx.get_cached<thumbnail_manager>();
    // While Erase removes every type the choice does not count: the cards are veiled.
    const bool is_choice_unused = brush.mode == foliage_brush_mode::erase && !brush.erase_chosen_only;
    hpp::optional<uint16_t> clicked;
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
                if(position >= shown.size())
                {
                    break;
                }
                if(column > 0)
                {
                    ImGui::SameLine(0.0f, gap);
                }
                const uint16_t index = shown[position];
                const auto& type = types[index];
                const size_t plants = index < stats.per_type.size() ? stats.per_type[index] : 0;
                const std::string caption = format_foliage_plants(plants);
                const bool is_chosen = std::find(chosen.begin(), chosen.end(), index) != chosen.end();
                content_card_view card;
                card.name = names[index];
                card.caption = caption;
                card.is_loading = type.is_valid() && !type.try_get();
                if(const auto texture = card.is_loading ? nullptr : thumbnails.get_thumbnail(type))
                {
                    card.texture = ImGui::ToId(texture);
                    card.texture_size = ImGui::GetSize(texture);
                }
                card.glyph = ICON_MDI_SPROUT;
                card.is_selected = is_chosen;
                card.is_current = is_chosen;
                card.is_dimmed = is_choice_unused;
                card.size = card_width;
                ImGui::PushID(int(index));
                if(draw_content_card(card, ImGui::GetID("##type")))
                {
                    clicked = index;
                }
                ImGui::SetItemTooltip("%s\n%s\n\n%s", names[index].c_str(), caption.c_str(), FOLIAGE_TYPE_CLICK_HINT);
                ImGui::PopID();
            }
        }
    }
    ImGui::PopStyleVar();
    ImGui::EndChild();
    if(clicked)
    {
        choose_type(chosen, shown, *clicked);
    }
}

void foliage_tool::draw_footer(rtti::context& ctx, entt::handle foliage, const foliage_brush_service& brushes)
{
    const float start = ImGui::GetCursorPosY();
    const auto& brush = brushes.settings;
    const bool needs_types = brush.mode == foliage_brush_mode::paint || brush.erase_chosen_only;
    ImGui::Separator();
    ImGui::PushTextWrapPos(0.0f);
    if(!brushes.is_tool_active)
    {
        ImGui::TextDisabled(
            "%s",
            "Click one of the plants to select it. The gizmo moves, turns and scales it, and Delete removes it.");
    }
    else if(const size_t types = foliage.get<foliage_component>().get_types().size();
            needs_types && types > 0 && count_foliage_chosen_types(brush.types, types) == 0)
    {
        ImGui::TextColored(imgui_style::get_warning_color(),
                           "%s",
                           brush.mode == foliage_brush_mode::paint ? "Choose the types to paint in the palette."
                                                                   : "Choose the types to remove in the palette.");
    }
    else if(brush.mode == foliage_brush_mode::paint)
    {
        ImGui::TextDisabled(
            "%s",
            "Drag on the ground to paint the chosen types. Hold Shift to erase them, and [ and ] resize the brush.");
    }
    else
    {
        ImGui::TextDisabled("%s", "Drag over the plants to remove them. [ and ] resize the brush.");
    }
    ImGui::PopTextWrapPos();
    const auto& stats = get_stats(ctx, foliage);
    ImGui::TextDisabled("%s in %s cells.",
                        format_foliage_plants(stats.instances).c_str(),
                        format_foliage_count(stats.used_cells).c_str());
    footer_height_ = ImGui::GetCursorPosY() - start;
}

auto foliage_tool::get_stats(rtti::context& ctx, entt::handle foliage) -> const foliage_component_stats&
{
    const auto& component = foliage.get<foliage_component>();
    const auto store = ctx.get_cached<foliage_system>().find_store(component.get_store());
    const uint64_t revision = store ? store->get_revision() : 0;
    const bool is_stale = store.get() != stats_store_ || revision != stats_revision_ || component.get_types().size() != stats_types_;
    if(is_stale)
    {
        stats_ = foliage_brush_service::get_stats(ctx, foliage);
        stats_store_ = store.get();
        stats_revision_ = revision;
        stats_types_ = component.get_types().size();
    }
    return stats_;
}

void foliage_tool::draw_panel(rtti::context& ctx, editing_manager& em, const ImRect& area)
{
    const auto foliage = find_foliage(em);
    if(!foliage)
    {
        return;
    }
    auto& brushes = ctx.get_cached<foliage_brush_service>();
    const float font = ImGui::GetFontSize();
    const float margin = panel_toolbar::get_bar_margin();
    const float width = ImFloor(font * FOLIAGE_PANEL_WIDTH);
    const ImVec2 top_left(area.Min.x + margin, area.Min.y + margin);
    const float max_height = ImMax(area.Max.y - margin - top_left.y, font * FOLIAGE_PANEL_MIN_HEIGHT);
    // Before the footer was drawn once, room for its hint on two lines and its counts.
    if(footer_height_ <= 0.0f)
    {
        footer_height_ = ImGui::GetTextLineHeightWithSpacing() * 3.0f + ImGui::GetStyle().ItemSpacing.y;
    }
    if(panel_toolbar::begin_overlay("##foliage_tool", ImVec2(top_left.x + width, top_left.y), width, max_height))
    {
        draw_header(foliage);
        draw_modes(brushes);
        if(brushes.is_tool_active)
        {
            ImGui::Spacing();
            draw_brush_settings(brushes.settings);
            ImGui::Separator();
            // The palette scrolls within the card's height, over the room the footer takes.
            const float bottom = top_left.y + max_height - panel_toolbar::get_overlay_padding() - footer_height_ -
                                 ImGui::GetStyle().ItemSpacing.y;
            draw_palette(ctx, foliage, brushes, bottom);
        }
        draw_footer(ctx, foliage, brushes);
    }
    panel_toolbar::end_overlay();
}

} // namespace unravel
