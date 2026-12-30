#include "inspector_lod_sizes.h"
#include "inspector_split_bar.h"

#include <editor/imgui/integration/fonts/icons/icons_material_design_icons.h>
#include <editor/imgui/integration/imgui.h>
#include <engine/rendering/lod_screen_sizes.h>
#include <engine/rendering/mesh.h>
#include <imgui_widgets/utils.h>
#include <string_utils/utils.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace unravel
{
namespace
{
/// The screen size at the bar's right end; a boundary below it sits there.
constexpr float LOD_BAR_END_SIZE = 0.001f;
/// The sizes the bar writes lie this share of their first digit's place apart: 0.3, 0.155, 0.0075.
constexpr double LOD_BAR_SPACING = 0.05;
constexpr double PERCENT = 100.0;
/// The scale of the sizes written under the bar.
constexpr float LOD_BAR_SIZES_SCALE = 0.8f;
/// How fast a typed size drags, as a share of its value per pixel.
constexpr float LOD_SIZE_DRAG_SPEED = 0.01f;

/// What a bar edits: the list @p own_sizes that a row of @p object holds, and the properties the other steps name.
struct lod_sizes_row
{
    rtti::context& ctx;
    entt::meta_any& object;
    const meta_any_proxy& object_proxy;
    const std::vector<lod_size_step>& steps;
    std::vector<float>& own_sizes;
};

/// A step the bar draws.
struct lod_bar_stretch
{
    const lod_size_step* step{};
    /// Its place among all the steps: its color, its grip's id and, for a level, its element of the list.
    size_t index{};
    /// The size at which the stretch after it takes over; 0 for the last one.
    float end{};
};

/// Where a step's boundary may move.
struct lod_size_range
{
    float min{};
    float max{};
    /// The sizes of the boundaries beside it that it stays between, where there are any.
    hpp::optional<float> next;
    hpp::optional<float> previous;
};

/// The bar on screen.
struct lod_bar_rect
{
    ImVec2 min;
    ImVec2 max;

    /// Where @p size lies: each halving takes the same room, from the whole view at the left.
    auto get_x(float size) const -> float
    {
        const float share = std::log(std::max(size, LOD_BAR_END_SIZE)) / std::log(LOD_BAR_END_SIZE);
        return min.x + (max.x - min.x) * std::clamp(share, 0.0f, 1.0f);
    }

    /// The size at @p x; 0 at the right end and past it.
    auto get_size(float x) const -> float
    {
        const float share = (x - min.x) / std::max(max.x - min.x, 1.0f);
        return share >= 1.0f ? 0.0f : std::pow(LOD_BAR_END_SIZE, std::max(share, 0.0f));
    }

    /// The grip of the boundary at @p size; the last ones stay inside the bar.
    auto get_grip(float size) const -> ImRect
    {
        const float width = split_bar::get_grip_width();
        const float left = std::min(get_x(size) - width * 0.5f, max.x - width);
        return {left, min.y, left + width, max.y};
    }
};

/// The color of step @p index, from green for the finest level on.
auto get_lod_step_color(size_t index) -> ImU32
{
    static constexpr std::array<ImVec4, 8> colors{{
        {0.30f, 0.55f, 0.30f, 1.0f},
        {0.20f, 0.51f, 0.51f, 1.0f},
        {0.30f, 0.42f, 0.68f, 1.0f},
        {0.46f, 0.36f, 0.66f, 1.0f},
        {0.62f, 0.32f, 0.54f, 1.0f},
        {0.66f, 0.32f, 0.32f, 1.0f},
        {0.66f, 0.44f, 0.24f, 1.0f},
        {0.62f, 0.56f, 0.24f, 1.0f},
    }};
    return ImGui::GetColorU32(colors[std::min(index, colors.size() - 1)]);
}

auto format_lod_size(float size) -> std::string
{
    return fmt::format("{:.3g}%", double(size) * PERCENT);
}

/// The size the bar writes for @p size, moved by @p steps of the sizes it writes.
auto snap_lod_size(float size, int steps = 0) -> float
{
    if(!(size > 0.0f))
    {
        return 0.0f;
    }
    const double spacing = LOD_BAR_SPACING * std::pow(10.0, std::floor(std::log10(double(size))));
    return float((std::round(double(size) / spacing) + steps) * spacing);
}

/// The steps that draw: one whose size is a property of its own leaves out every one before it that starts below it.
auto get_drawn_lod_steps(const std::vector<lod_size_step>& steps) -> std::vector<lod_bar_stretch>
{
    std::vector<lod_bar_stretch> drawn;
    for(size_t index = 0; index < steps.size(); ++index)
    {
        const bool is_left_out = std::any_of(steps.begin() + std::ptrdiff_t(index) + 1,
                                             steps.end(),
                                             [&](const lod_size_step& later)
                                             {
                                                 return !later.property.empty() && later.size >= steps[index].size;
                                             });
        if(index > 0 && is_left_out)
        {
            continue;
        }
        if(!drawn.empty())
        {
            drawn.back().end = steps[index].size;
        }
        drawn.push_back({&steps[index], index});
    }
    return drawn;
}

/// How far the boundary where stretch @p place starts moves: a level's between the ones beside it, and that of a step
/// with a property of its own over the levels, which it leaves out, up to one like it.
auto get_lod_size_range(const std::vector<lod_bar_stretch>& drawn, size_t place) -> lod_size_range
{
    const auto& step = *drawn[place].step;
    lod_size_range range{step.is_hidden ? 0.0f : LOD_BAR_END_SIZE, 1.0f};
    if(place + 1 < drawn.size())
    {
        range.next = drawn[place].end;
        range.min = std::max(snap_lod_size(*range.next, 1), LOD_BAR_END_SIZE);
    }
    // The first stretch has no boundary of its own: it draws at every size above the next one's.
    const auto& before = *drawn[place - 1].step;
    if(place > 1 && before.property.empty() == step.property.empty())
    {
        range.previous = before.size;
        range.max = snap_lod_size(*range.previous, -1);
    }
    // Sizes set elsewhere may lie closer together than the bar writes them, or above the whole view.
    range.max = std::max(range.max, range.min);
    return range;
}

/// What the tooltip of stretch @p drawn says while the mouse is on it.
auto describe_lod_step(const lod_bar_stretch& drawn, hpp::optional<float> shown_size) -> std::string
{
    const auto& step = *drawn.step;
    const std::string from = format_lod_size(step.size);
    const std::string to = format_lod_size(drawn.end);
    std::string text;
    if(drawn.index == 0)
    {
        text = drawn.end > 0.0f ? fmt::format("{}: above {} of the view's height.", step.name, to)
                                : fmt::format("{}: at every size.", step.name);
    }
    else
    {
        text = drawn.end > 0.0f ? fmt::format("{}: from {} down to {} of the view's height.", step.name, from, to)
                                : fmt::format("{}: below {} of the view's height.", step.name, from);
    }
    if(!step.details.empty())
    {
        text += "\n" + step.details;
    }
    if(shown_size)
    {
        text += fmt::format("\nThe Scene view shows it at {} now.", format_lod_size(*shown_size));
    }
    return text;
}

/// What the tooltip of the boundary where @p step takes over says.
auto describe_lod_boundary(const lod_size_step& step) -> std::string
{
    if(step.is_hidden && !(step.size > 0.0f))
    {
        return "It is never hidden for its size. Drag this edge to hide it below a size.";
    }
    const std::string size = format_lod_size(step.size);
    const std::string what = step.is_hidden
                                 ? fmt::format("Below {} of the view's height nothing draws.", size)
                                 : fmt::format("{} takes over at {} of the view's height.", step.name, size);
    const char* end_hint = step.is_hidden ? " At the right end it is never hidden." : "";
    return what + "\nDrag to move it, or right-click to type a size." + end_hint;
}

/// The room of the bar the current row's value takes, beside the button for the default sizes.
auto layout_lod_bar() -> lod_bar_rect
{
    const float button_room = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x;
    const float width = std::max(ImGui::CalcItemWidth() - button_room, ImGui::GetFrameHeight());
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    return {origin, ImVec2(origin.x + width, origin.y + split_bar::get_height())};
}

/// The stretches of @p bar; the one under the mouse shows its tooltip.
void draw_lod_bar_steps(const std::vector<lod_bar_stretch>& drawn,
                        const lod_bar_rect& bar,
                        hpp::optional<float> shown_size)
{
    auto* draw_list = ImGui::GetWindowDrawList();
    draw_list->AddRectFilled(bar.min, bar.max, ImGui::GetColorU32(ImGuiCol_FrameBg));
    for(const auto& stretch : drawn)
    {
        const auto& step = *stretch.step;
        const float left = stretch.index == 0 ? bar.min.x : bar.get_x(step.size);
        const ImRect rect(left, bar.min.y, bar.get_x(stretch.end), bar.max.y);
        if(!step.is_hidden)
        {
            ImGui::AddRectFilledSnapped(draw_list, rect.Min, rect.Max, get_lod_step_color(stretch.index));
        }
        split_bar::draw_label(rect,
                              {step.name.c_str(), step.short_name.c_str()},
                              step.is_hidden ? ImGui::GetColorU32(ImGuiCol_TextDisabled) : 0);
        if(ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(rect.Min, rect.Max) && !ImGui::IsAnyItemActive())
        {
            ImGui::SetTooltip("%s", describe_lod_step(stretch, shown_size).c_str());
        }
    }
    draw_list->AddRect(bar.min, bar.max, ImGui::GetColorU32(ImGuiCol_Border));
}

/// The size of every boundary under it, in small print, where the one before leaves room.
void draw_lod_bar_sizes(const std::vector<lod_bar_stretch>& drawn, const lod_bar_rect& bar)
{
    ImGui::PushWindowFontScale(LOD_BAR_SIZES_SCALE);
    const ImU32 color = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    float free_x = bar.min.x;
    for(size_t place = 1; place < drawn.size(); ++place)
    {
        const float size = drawn[place].step->size;
        const std::string text = format_lod_size(size);
        const float width = ImGui::CalcTextSize(text.c_str()).x;
        const float x = std::min(bar.get_x(size) - width * 0.5f, bar.max.x - width);
        if(size > 0.0f && x >= free_x)
        {
            ImGui::GetWindowDrawList()->AddText(ImVec2(x, bar.max.y), color, text.c_str());
            free_x = x + width + ImGui::GetStyle().ItemInnerSpacing.x;
        }
    }
    ImGui::PopWindowFontScale();
}

/// A marker at the size the Scene view shows the object at.
void draw_lod_bar_marker(const lod_bar_rect& bar, float shown_size)
{
    const float x = bar.get_x(shown_size);
    const float half_width = ImGui::GetFontSize() * 0.3f;
    auto* draw_list = ImGui::GetWindowDrawList();
    const std::array<ImVec2, 3> arrow{{{x - half_width, bar.min.y},
                                       {x + half_width, bar.min.y},
                                       {x, bar.min.y + half_width * 1.5f}}};
    draw_list->AddTriangleFilled(arrow[0], arrow[1], arrow[2], IM_COL32(255, 255, 255, 240));
    draw_list->AddTriangle(arrow[0], arrow[1], arrow[2], IM_COL32(0, 0, 0, 160));
}

/// The menu a right-click on a boundary opens, where its size is typed. Returns the size typed now, if any.
auto type_lod_size(const lod_size_step& step, const lod_size_range& range, inspect_result& result)
    -> hpp::optional<float>
{
    hpp::optional<float> typed;
    if(!ImGui::BeginPopupContextItem("##type_size"))
    {
        return typed;
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(step.is_hidden ? "Hidden below" : fmt::format("{} takes over at", step.name).c_str());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5.0f);
    if(ImGui::IsWindowAppearing())
    {
        ImGui::SetKeyboardFocusHere();
    }
    float percent = float(double(step.size) * PERCENT);
    const float speed = std::max(percent, 0.1f) * LOD_SIZE_DRAG_SPEED;
    if(ImGui::DragScalarT("##size",
                          &percent,
                          speed,
                          float(double(range.min) * PERCENT),
                          float(double(range.max) * PERCENT),
                          "%.4g%%",
                          ImGuiSliderFlags_AlwaysClamp))
    {
        typed = float(double(percent) / PERCENT);
    }
    result.edit_finished |= ImGui::IsItemDeactivatedAfterEdit();
    ImGui::EndPopup();
    return typed;
}

/// The size a drag to @p x gives a boundary. It keeps the grips beside it uncovered, so each can be dragged again.
auto get_dragged_lod_size(const lod_size_range& range, const lod_bar_rect& bar, float x) -> float
{
    const float half_grip = split_bar::get_grip_width() * 0.5f;
    if(range.next)
    {
        x = std::min(x, bar.get_grip(*range.next).Min.x - half_grip);
    }
    if(range.previous)
    {
        x = std::max(x, bar.get_grip(*range.previous).Max.x + half_grip);
    }
    return std::clamp(snap_lod_size(bar.get_size(x)), range.min, range.max);
}

/// The grip of a boundary over the bar, the last item drawn after it. Returns the size a drag gives it now, if any.
auto drag_lod_boundary(const lod_size_step& step,
                       const lod_size_range& range,
                       const lod_bar_rect& bar,
                       inspect_result& result) -> hpp::optional<float>
{
    const auto grip = split_bar::draw_grip(bar.get_grip(step.size), bar.get_x(step.size));
    if(grip.is_engaged)
    {
        ImGui::SetTooltip("%s", describe_lod_boundary(step).c_str());
    }
    result.edit_finished |= grip.is_drag_finished;
    if(!grip.is_dragged)
    {
        return hpp::nullopt;
    }
    const float size = get_dragged_lod_size(range, bar, ImGui::GetIO().MousePos.x);
    return size != step.size ? hpp::optional<float>(size) : hpp::nullopt;
}

/// Gives the level @p level of @p row the size @p size. Every level gets a size of its own then, so the ones beside it
/// stay where they are.
void set_lod_level_size(const lod_sizes_row& row, size_t level, float size)
{
    const auto level_count = size_t(std::count_if(row.steps.begin(),
                                                  row.steps.end(),
                                                  [](const lod_size_step& step)
                                                  {
                                                      return step.property.empty();
                                                  }));
    auto& sizes = row.own_sizes;
    sizes.resize(std::max(level_count, sizes.size()));
    // The levels are the first steps, each with the size it takes over at now.
    for(size_t shown = 0; shown < level_count; ++shown)
    {
        sizes[shown] = row.steps[shown].size;
    }
    sizes[level] = size;
    // Level 0 draws at every size above level 1's; its own only holds the others below it.
    sizes[0] = std::max(sizes[0], size);
}

/// Gives the step of @p stretch the size @p size: a level in the row's list, any other in its own property.
void write_lod_step_size(const lod_sizes_row& row, const lod_bar_stretch& stretch, float size, inspect_result& result)
{
    if(stretch.step->property.empty())
    {
        set_lod_level_size(row, stretch.index, size);
        result.changed = true;
        return;
    }
    const auto property = row.object.type().data(entt::hashed_string::value(stretch.step->property.c_str()));
    result |= write_sibling_property(row.ctx, row.object, row.object_proxy, property, entt::meta_any{size});
}

/// The boundaries of @p bar, which a drag or a typed size moves.
void edit_lod_boundaries(const lod_sizes_row& row,
                         const std::vector<lod_bar_stretch>& drawn,
                         const lod_bar_rect& bar,
                         inspect_result& result)
{
    for(size_t place = 1; place < drawn.size(); ++place)
    {
        const auto& stretch = drawn[place];
        const auto range = get_lod_size_range(drawn, place);
        ImGui::PushID(int(stretch.index));
        const auto dragged = drag_lod_boundary(*stretch.step, range, bar, result);
        const auto typed = type_lod_size(*stretch.step, range, result);
        ImGui::PopID();
        if(dragged || typed)
        {
            write_lod_step_size(row, stretch, dragged ? *dragged : *typed, result);
        }
    }
}

/// The button beside @p bar that empties @p own_sizes, which takes the default sizes.
void draw_default_lod_sizes_button(const lod_bar_rect& bar, std::vector<float>& own_sizes, inspect_result& result)
{
    const float drop = 0.5f * (bar.max.y - bar.min.y - ImGui::GetFrameHeight());
    ImGui::SetCursorScreenPos(ImVec2(bar.max.x + ImGui::GetStyle().ItemInnerSpacing.x, bar.min.y + drop));
    const bool is_changed = !own_sizes.empty();
    if(ImGui::IconButton("##default_sizes",
                         ICON_MDI_RESTORE,
                         is_changed ? "Take the default LOD sizes again." : "The LOD sizes are the default ones.",
                         is_changed))
    {
        own_sizes.clear();
        result.changed = true;
        result.edit_finished = true;
    }
}

/// The value of the row: the bar with its sizes and boundaries, and the button for the default sizes.
auto draw_lod_size_bar(const lod_sizes_row& row, hpp::optional<float> shown_size) -> inspect_result
{
    if(row.steps.empty())
    {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", "The levels show once a mesh is loaded.");
        return {};
    }
    inspect_result result{};
    const auto bar = layout_lod_bar();
    const auto drawn = get_drawn_lod_steps(row.steps);
    ImGui::BeginDisabled(ImGui::IsReadonly());
    draw_lod_bar_steps(drawn, bar, shown_size);
    draw_lod_bar_sizes(drawn, bar);
    if(shown_size)
    {
        draw_lod_bar_marker(bar, *shown_size);
    }
    edit_lod_boundaries(row, drawn, bar, result);
    draw_default_lod_sizes_button(bar, row.own_sizes, result);
    ImGui::EndDisabled();

    // The room of the bar and of the sizes under it.
    ImGui::SetCursorScreenPos(bar.min);
    ImGui::Dummy(ImVec2(bar.max.x - bar.min.x, bar.max.y - bar.min.y + ImGui::GetFontSize() * LOD_BAR_SIZES_SCALE));
    return result;
}
} // namespace

auto make_lod_level_steps(const std::vector<float>& own_sizes,
                          const lod_unseen_sizes& unseen_sizes,
                          const std::vector<asset_handle<mesh>>& lods) -> std::vector<lod_size_step>
{
    const auto base = !lods.empty() ? lods.front().try_get() : nullptr;
    if(!base || asset_handle<mesh>::is_empty(base))
    {
        return {};
    }
    const bool is_mesh_per_level = lods.size() > 1;
    const auto level_count = is_mesh_per_level ? uint32_t(lods.size()) : base->get_lod_count();
    const auto sizes = resolve_lod_screen_sizes(own_sizes, unseen_sizes, level_count);
    const auto base_faces = base->get_lod_face_count(0);

    std::vector<lod_size_step> steps(level_count);
    for(uint32_t level = 0; level < level_count; ++level)
    {
        auto& step = steps[level];
        step.name = fmt::format("LOD {}", level);
        step.short_name = std::to_string(level);
        step.size = sizes[level];
        const auto drawn = is_mesh_per_level ? lods[level].try_get() : base;
        const auto faces = drawn ? drawn->get_lod_face_count(is_mesh_per_level ? 0 : level) : 0;
        if(faces > 0 && base_faces > 0)
        {
            const std::string count = string_utils::format_grouped_count(faces);
            const auto share = PERCENT * double(faces) / double(base_faces);
            step.details = level == 0 ? fmt::format("{} triangles.", count)
                                      : fmt::format("{} triangles, {:.0f}% of LOD 0.", count, share);
        }
    }
    return steps;
}

auto make_hidden_lod_step(float cull_screen_size) -> lod_size_step
{
    return {.name = "Hidden",
            .short_name = ICON_MDI_EYE_OFF,
            .details = "It is not drawn and casts no shadow. This is the Cull Screen Size.",
            .size = cull_screen_size,
            .property = "cull_screen_size",
            .is_hidden = true};
}

auto inspect_lod_screen_sizes(rtti::context& ctx,
                              entt::meta_any& object,
                              const meta_any_proxy& object_proxy,
                              const entt::meta_data& prop,
                              const std::vector<lod_size_step>& steps,
                              hpp::optional<float> shown_size) -> inspect_result
{
    const auto draw_bar = [&](entt::meta_any& value) -> inspect_result
    {
        return draw_lod_size_bar({ctx, object, object_proxy, steps, value.cast<std::vector<float>&>()}, shown_size);
    };
    return inspect_property(ctx, object, object_proxy, prop, {}, draw_bar);
}

} // namespace unravel
