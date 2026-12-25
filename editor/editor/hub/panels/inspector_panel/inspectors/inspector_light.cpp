#include "inspector_light.h"
#include "inspectors.h"

#include <editor/editing/editing_manager.h>
#include <editor/imgui/integration/imgui_style.h>
#include <engine/ecs/scene.h>
#include <engine/rendering/cascade_placement.h>
#include <engine/rendering/ecs/components/gi_component.h>
#include <engine/rendering/wind.h>
#include <imgui/imgui_internal.h>
#include <string_utils/utils.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace unravel
{

/// The light whose cascades are drawn: the cascade bar spans its Shadow Distance, and the first cascade starts at its Near
/// Plane. Unset while cascades are drawn without their light.
struct inspected_light_shadow_range
{
    bool is_set = false;
    float near_plane = 0.0f;
    float far_plane = 0.0f;
};
inspected_light_shadow_range g_inspected_light_shadow_range;

namespace
{

/// The bar's row label and its tooltip.
constexpr const char* CASCADE_BAR_LABEL = "Cascades";
constexpr const char* CASCADE_BAR_TOOLTIP =
    "Where each cascade ends over the Shadow Distance, in the colors of Show Coverage. Drag a boundary to move a split, "
    "or the edge of the fade to change the Fade Distance.";
/// The split properties, cascade i ending at the i-th.
constexpr const char* CASCADE_BAR_SPLITS[shadow::max_cascade_count - 1] = {"split_1", "split_2", "split_3"};
/// Smallest gap the bar keeps between two boundaries, in metres; values it writes round to this step.
constexpr float CASCADE_BAR_STEP = 0.1f;

/// The colors between the ends of a temperature slider's bar.
constexpr int TEMPERATURE_BAR_SEGMENTS = 24;
/// The value and the marker of a temperature slider, dark over the bright colors of its bar.
constexpr ImVec4 TEMPERATURE_BAR_INK(0.07f, 0.07f, 0.07f, 1.0f);
/// How solid the bar of a temperature that is off is under the mouse.
constexpr float HOVERED_IDLE_OPACITY = 0.8f;
/// The width of the swatch of a light's color, in frame heights.
constexpr float LIGHT_COLOR_SWATCH_WIDTH = 1.5f;

/// A known light source and its color temperature, in Kelvin.
struct temperature_preset
{
    const char* name;
    float kelvin;
};
constexpr std::array<temperature_preset, 10> TEMPERATURE_PRESETS{{{"Candle", 1900.0f},
                                                                  {"Street Lamp", 2100.0f},
                                                                  {"Warm Bulb", 2700.0f},
                                                                  {"Halogen Lamp", 3200.0f},
                                                                  {"Office Light", 4000.0f},
                                                                  {"Moonlight", 4100.0f},
                                                                  {"Midday Sun", 5500.0f},
                                                                  {"Daylight", 6500.0f},
                                                                  {"Overcast Sky", 7500.0f},
                                                                  {"Blue Sky", 12000.0f}}};

/// The color @p shown shines with, as the screen shows it.
auto get_light_display_color(const light& shown) -> ImVec4
{
    const auto color = shown.get_display_color().value;
    return {color.x, color.y, color.z, 1.0f};
}

/// The color a white light of @p kelvin shows on the screen.
auto get_temperature_display_color(float kelvin) -> ImVec4
{
    light shown;
    shown.use_temperature = true;
    shown.temperature = kelvin;
    return get_light_display_color(shown);
}

/// The colors from @p min_kelvin to @p max_kelvin over a slider's frame, each where the slider's logarithmic scale has
/// its temperature. Below full @p opacity the frame's own color shows through.
void draw_temperature_bar(const ImVec2& bar_min,
                          const ImVec2& bar_max,
                          float min_kelvin,
                          float max_kelvin,
                          float opacity = 1.0f)
{
    // Mixed here and drawn solid: the pieces of the bar overlap, which see-through ones would show.
    const ImVec4 frame = ImGui::GetStyleColorVec4(ImGuiCol_FrameBg);
    const float strength = opacity * ImGui::GetStyle().Alpha;
    const auto get_color_at = [&](float share)
    {
        const float kelvin = min_kelvin * std::pow(max_kelvin / min_kelvin, share);
        ImVec4 color = ImLerp(frame, get_temperature_display_color(kelvin), strength);
        color.w = 1.0f;
        return ImGui::ColorConvertFloat4ToU32(color);
    };
    auto* draw_list = ImGui::GetWindowDrawList();
    const float rounding = ImGui::GetStyle().FrameRounding;
    // The rounded ends, each of one color, reach one pixel under the bands between them.
    const float cap = std::ceil(rounding) + 1.0f;
    draw_list->AddRectFilled(bar_min,
                             ImVec2(bar_min.x + cap + 1.0f, bar_max.y),
                             get_color_at(0.0f),
                             rounding,
                             ImDrawFlags_RoundCornersLeft);
    draw_list->AddRectFilled(ImVec2(bar_max.x - cap - 1.0f, bar_min.y),
                             bar_max,
                             get_color_at(1.0f),
                             rounding,
                             ImDrawFlags_RoundCornersRight);
    const float width = bar_max.x - bar_min.x;
    const float band_width = (width - 2.0f * cap) / float(TEMPERATURE_BAR_SEGMENTS);
    if(band_width <= 0.0f)
    {
        return;
    }
    float left = bar_min.x + cap;
    ImU32 left_color = get_color_at(cap / width);
    for(int i = 1; i <= TEMPERATURE_BAR_SEGMENTS; ++i)
    {
        const float right = bar_min.x + cap + band_width * float(i);
        const ImU32 right_color = get_color_at((right - bar_min.x) / width);
        draw_list->AddRectFilledMultiColor(ImVec2(left, bar_min.y),
                                           ImVec2(right, bar_max.y),
                                           left_color,
                                           right_color,
                                           right_color,
                                           left_color);
        left = right;
        left_color = right_color;
    }
}

/// The slider over the bar, @p width wide. While its number is typed it is a plain field.
auto draw_temperature_slider(float& kelvin, float min_kelvin, float max_kelvin, const char* format, float width)
    -> inspect_result
{
    const bool is_typed = ImGui::TempInputIsActive(ImGui::GetID("##"));
    if(!is_typed)
    {
        const ImVec2 bar_min = ImGui::GetCursorScreenPos();
        draw_temperature_bar(bar_min,
                             ImVec2(bar_min.x + width, bar_min.y + ImGui::GetFrameHeight()),
                             min_kelvin,
                             max_kelvin);
        const ImVec4 clear(0.0f, 0.0f, 0.0f, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, clear);
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, clear);
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, clear);
        ImGui::PushStyleColor(ImGuiCol_SliderGrab, clear);
        ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, TEMPERATURE_BAR_INK);
        ImGui::PushStyleColor(ImGuiCol_Text, TEMPERATURE_BAR_INK);
    }
    inspect_result result{};
    ImGui::SetNextItemWidth(width);
    result.changed = ImGui::KnobSliderScalarT("##",
                                              &kelvin,
                                              min_kelvin,
                                              max_kelvin,
                                              format,
                                              ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_ClampOnInput);
    result.edit_finished = ImGui::IsItemDeactivatedAfterEdit();
    if(!is_typed)
    {
        ImGui::PopStyleColor(6);
    }
    ImGui::DrawItemActivityOutline();
    return result;
}

/// The dimmed bar and value of a temperature that is off, @p width wide. Returns whether a click turned it on.
auto draw_idle_temperature(float kelvin, float min_kelvin, float max_kelvin, const char* format, float width) -> bool
{
    const ImVec2 bar_min = ImGui::GetCursorScreenPos();
    const ImVec2 bar_max(bar_min.x + width, bar_min.y + ImGui::GetFrameHeight());
    ImGui::BeginDisabled(ImGui::IsReadonly());
    const bool is_clicked = ImGui::InvisibleButton("##turn_on", ImVec2(width, bar_max.y - bar_min.y));
    const bool is_hovered = ImGui::IsItemHovered();
    ImGui::EndDisabled();
    ImGui::SetItemTooltipEx("%s", "The Temperature is off. Click to turn it on.");

    const float opacity = is_hovered ? HOVERED_IDLE_OPACITY : ImGui::GetStyle().DisabledAlpha;
    draw_temperature_bar(bar_min, bar_max, min_kelvin, max_kelvin, opacity);
    char number[32];
    ImFormatString(number, sizeof(number), format, kelvin);
    const ImVec2 size = ImGui::CalcTextSize(number);
    ImGui::GetWindowDrawList()->AddText(ImVec2(0.5f * (bar_min.x + bar_max.x - size.x),
                                               0.5f * (bar_min.y + bar_max.y - size.y)),
                                        ImGui::GetColorU32(TEMPERATURE_BAR_INK),
                                        number);
    return is_clicked;
}

/// The rows of the menu of known light sources, each with its color and its temperature. Picking one gives @p kelvin
/// its value.
auto draw_temperature_presets(float& kelvin, const char* format) -> bool
{
    bool is_picked = false;
    const auto& style = ImGui::GetStyle();
    const float swatch = ImGui::GetTextLineHeight();
    float name_width = 0.0f;
    for(const auto& preset : TEMPERATURE_PRESETS)
    {
        name_width = std::max(name_width, ImGui::CalcTextSize(preset.name).x);
    }
    char number[32];
    ImFormatString(number, sizeof(number), format, TEMPERATURE_PRESETS.back().kelvin);
    const float number_width = ImGui::CalcTextSize(number).x;
    const float gap = style.ItemSpacing.x;
    const float row_width = swatch + gap + name_width + 3.0f * gap + number_width;
    auto* draw_list = ImGui::GetWindowDrawList();
    for(const auto& preset : TEMPERATURE_PRESETS)
    {
        ImGui::PushID(preset.name);
        const ImVec2 row = ImGui::GetCursorScreenPos();
        if(ImGui::Selectable("##preset", std::abs(kelvin - preset.kelvin) < 0.5f, 0, ImVec2(row_width, 0.0f)))
        {
            kelvin = preset.kelvin;
            is_picked = true;
        }
        const ImU32 color = ImGui::GetColorU32(get_temperature_display_color(preset.kelvin));
        draw_list->AddRectFilled(row, ImVec2(row.x + swatch, row.y + swatch), color, style.FrameRounding * 0.5f);
        draw_list->AddText(ImVec2(row.x + swatch + gap, row.y), ImGui::GetColorU32(ImGuiCol_Text), preset.name);
        ImFormatString(number, sizeof(number), format, preset.kelvin);
        draw_list->AddText(ImVec2(row.x + row_width - ImGui::CalcTextSize(number).x, row.y),
                           imgui_style::get_muted_text_color_u32(),
                           number);
        ImGui::PopID();
    }
    return is_picked;
}

/// The button of the menu of known light sources, a frame's height wide. Returns whether one was picked.
auto pick_temperature_preset(float& kelvin, const char* format) -> bool
{
    bool is_picked = false;
    ImGui::BeginDisabled(ImGui::IsReadonly());
    if(ImGui::BeginCombo("##presets",
                         nullptr,
                         ImGuiComboFlags_NoPreview | ImGuiComboFlags_PopupAlignLeft | ImGuiComboFlags_HeightLargest))
    {
        is_picked = draw_temperature_presets(kelvin, format);
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    ImGui::SetItemTooltipEx("%s", "Gives the light the temperature of a known light source.");
    return is_picked;
}

/**
 * @brief The rows of a light's color, one widget: the Color, the Temperature it tints and, beside both, the color the
 * light shines with.
 */
class light_color_rows
{
public:
    /// Draws @p prop of the light @p object when it is one of these rows, as a sub_object_drawer.
    auto draw(rtti::context& ctx,
              entt::meta_any& object,
              const meta_any_proxy& object_proxy,
              const entt::meta_data& prop,
              inspect_result& result) -> bool
    {
        const auto name = entt::get_name(prop);
        const bool is_last = name == "temperature";
        if(!is_last && name != "color")
        {
            return false;
        }
        // The labels of a narrow window lie between the values: there the swatch is beside the last row alone.
        const float side = ImGui::GetFrameHeight() * LIGHT_COLOR_SWATCH_WIDTH;
        const bool is_beside = is_last || !property_layout::is_window_stacked();
        const float reserve = is_beside ? side + ImGui::GetStyle().ItemInnerSpacing.x : 0.0f;
        property_layout::take_last_value_cell();
        {
            const inspected_context_scope<float> room(row_value_reserve, reserve);
            result |= inspect_property(ctx, object, object_proxy, prop);
        }
        // The filter may hide either row.
        const auto cell = property_layout::take_last_value_cell();
        if(cell && is_beside)
        {
            const float right = cell->pos.x + cell->width;
            swatch_.Add(ImRect(right - side, cell->pos.y, right, cell->pos.y + ImGui::GetFrameHeight()));
        }
        if(is_last && !swatch_.IsInverted())
        {
            draw_swatch(object.cast<const light&>());
        }
        return true;
    }

private:
    void draw_swatch(const light& shown) const
    {
        if(!ImGui::ItemAdd(swatch_, ImGui::GetID("##light_color")))
        {
            return;
        }
        auto* draw_list = ImGui::GetWindowDrawList();
        const float rounding = ImGui::GetStyle().FrameRounding;
        const ImU32 color = ImGui::GetColorU32(get_light_display_color(shown));
        draw_list->AddRectFilled(swatch_.Min, swatch_.Max, color, rounding);
        draw_list->AddRect(swatch_.Min, swatch_.Max, ImGui::GetColorU32(ImGuiCol_Border), rounding);
        ImGui::SetItemTooltipEx("%s",
                                shown.use_temperature
                                    ? "The color the light shines with: its Temperature tinted by its Color."
                                    : "The color the light shines with: its Color, as its Temperature is off.");
    }

    /// Around the values' right ends; inverted while no row is drawn.
    ImRect swatch_{FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX};
};

/// Whether a camera or a post-process volume of the scene whose entities @p registry holds turns global
/// illumination on.
auto has_enabled_gi_component(entt::registry& registry) -> bool
{
    for(auto [entity, gi] : registry.view<gi_component>().each())
    {
        if(gi.enabled)
        {
            return true;
        }
    }
    return false;
}

/// The color of cascade @p index in the light's coverage view: green, yellow, blue, red.
auto get_cascade_bar_color(std::uint32_t index) -> ImU32
{
    static constexpr ImVec4 colors[shadow::max_cascade_count] = {
        {0.30f, 0.55f, 0.30f, 1.0f},
        {0.62f, 0.56f, 0.24f, 1.0f},
        {0.30f, 0.42f, 0.68f, 1.0f},
        {0.66f, 0.32f, 0.32f, 1.0f},
    };
    return ImGui::GetColorU32(colors[std::min(index, shadow::max_cascade_count - 1)]);
}

/// The value of split @p index of @p params.
auto get_cascade_bar_split(const light::directional_shadowmap_params& params, std::uint32_t index) -> float
{
    const float splits[shadow::max_cascade_count - 1] = {params.split_1, params.split_2, params.split_3};
    return splits[index];
}

/// Where each cascade ends, in metres, as the placement reads the splits: in order, within [near_plane, far_plane].
/// The last ends at far_plane.
auto get_cascade_bar_ends(const light::directional_shadowmap_params& params,
                          std::uint32_t count,
                          float near_plane,
                          float far_plane) -> std::array<float, shadow::max_cascade_count>
{
    std::array<float, shadow::max_cascade_count> ends{};
    float start = std::clamp(near_plane, 0.0f, far_plane);
    for(std::uint32_t index = 0; index < count; ++index)
    {
        const float split = index + 1 < count ? get_cascade_bar_split(params, index) : far_plane;
        ends[index] = std::isfinite(split) ? std::clamp(split, start, far_plane) : start;
        start = ends[index];
    }
    return ends;
}

/// A value the bar writes, rounded to its step.
auto round_cascade_bar_value(float value) -> float
{
    return std::round(value / CASCADE_BAR_STEP) * CASCADE_BAR_STEP;
}

/// Writes @p value to the property @p property of the drawn parameters @p object as its row would: one undo step per
/// drag, the prefab override and the other selected lights. A value the property holds already writes nothing.
void write_cascade_bar_value(rtti::context& ctx,
                             entt::meta_any& object,
                             const meta_any_proxy& var_proxy,
                             const char* property,
                             float value,
                             inspect_result& result)
{
    const auto prop = object.type().data(entt::hashed_string::value(property));
    if(!prop)
    {
        return;
    }
    const auto old_value = prop.get(object);
    const auto* old_float = old_value.try_cast<float>();
    if(old_float == nullptr || *old_float == value || !prop.set(object, value))
    {
        return;
    }
    auto& override_ctx = ctx.get_cached<prefab_override_context>();
    override_ctx.push_segment(entt::get_name(prop), entt::get_pretty_name(prop));
    auto prop_proxy = make_property_proxy(var_proxy, prop);
    inspect_result edit{};
    edit.changed = true;
    add_property_action(ctx, override_ctx, edit, prop_proxy, old_value, entt::meta_any{value}, prop.custom());
    override_ctx.pop_segment();
    result |= edit;
}

/// One boundary the bar drags: a split, or the start of the last cascade's fade.
struct cascade_bar_handle
{
    /// The property it writes.
    const char* property{};
    /// Where it sits and how far it moves, in metres of view distance.
    float distance{};
    float min_distance{};
    float max_distance{};
    /// Whether it is the start of the fade, which writes the Fade Distance as what is left to the Shadow Distance.
    /// Its grip takes the lower half of the bar, so a split it reaches stays in reach above it.
    bool is_fade{};
    /// The tooltip while it is hovered.
    std::string tooltip;
};

/// The boundaries of @p count cascades from @p near_plane ending at @p ends over @p far_plane, the fade starting at
/// @p fade_distance. The fade comes last, so its grip is above the splits'.
auto make_cascade_bar_handles(const std::array<float, shadow::max_cascade_count>& ends,
                              std::uint32_t count,
                              float near_plane,
                              float far_plane,
                              float fade_distance) -> std::vector<cascade_bar_handle>
{
    std::vector<cascade_bar_handle> handles;
    for(std::uint32_t index = 0; index + 1 < count; ++index)
    {
        cascade_bar_handle handle;
        handle.property = CASCADE_BAR_SPLITS[index];
        handle.distance = ends[index];
        handle.min_distance = (index > 0 ? ends[index - 1] : near_plane) + CASCADE_BAR_STEP;
        handle.max_distance = std::max(handle.min_distance, ends[index + 1] - CASCADE_BAR_STEP);
        handle.tooltip = fmt::format("Split {}: {:.1f} m. Drag it to move where cascade {} ends and cascade {} begins.",
                                     index + 1,
                                     ends[index],
                                     index,
                                     index + 1);
        handles.emplace_back(std::move(handle));
    }
    cascade_bar_handle fade;
    fade.property = "last_border";
    fade.distance = fade_distance;
    fade.min_distance = count > 1 ? ends[count - 2] : near_plane;
    fade.max_distance = far_plane;
    fade.is_fade = true;
    fade.tooltip = fmt::format("Fade Distance: {:.1f} m. Drag it to change where the last cascade starts to fade out.",
                               far_plane - fade_distance);
    handles.emplace_back(std::move(fade));
    return handles;
}

/// The bar's cascades from @p near_plane and their fade, drawn into @p bar_min to @p bar_max; a cascade's tooltip
/// shows while it is hovered.
void draw_cascade_bar_segments(const std::array<float, shadow::max_cascade_count>& ends,
                               std::uint32_t count,
                               float near_plane,
                               float far_plane,
                               float fade_distance,
                               const ImVec2& bar_min,
                               const ImVec2& bar_max)
{
    auto* draw_list = ImGui::GetWindowDrawList();
    const float width = bar_max.x - bar_min.x;
    const auto to_x = [&](float distance)
    {
        return bar_min.x + width * std::clamp(distance / far_plane, 0.0f, 1.0f);
    };
    const ImU32 text_color = IM_COL32(255, 255, 255, 230);
    const ImU32 faded_color = ImGui::GetColorU32(ImGuiCol_FrameBg);
    draw_list->AddRectFilled(bar_min, bar_max, faded_color);
    float start = near_plane;
    for(std::uint32_t index = 0; index < count; ++index)
    {
        const float end = ends[index];
        const ImVec2 segment_min(to_x(start), bar_min.y);
        const ImVec2 segment_max(to_x(end), bar_max.y);
        const ImU32 color = get_cascade_bar_color(index);
        if(index + 1 == count && fade_distance < far_plane)
        {
            // The last cascade fades out to unshadowed over the Fade Distance.
            const float fade_x = std::max(to_x(fade_distance), segment_min.x);
            draw_list->AddRectFilled(segment_min, ImVec2(fade_x, segment_max.y), color);
            draw_list->AddRectFilledMultiColor(ImVec2(fade_x, segment_min.y),
                                               segment_max,
                                               color,
                                               faded_color,
                                               faded_color,
                                               color);
        }
        else
        {
            draw_list->AddRectFilled(segment_min, segment_max, color);
        }
        // The cascade's index, and its range where it fits.
        const std::string range = fmt::format("{}: {:.1f} - {:.1f} m", index, start, end);
        const std::string number = fmt::format("{}", index);
        const float room = segment_max.x - segment_min.x - ImGui::GetStyle().FramePadding.x * 2.0f;
        const std::string* label = ImGui::CalcTextSize(range.c_str()).x <= room    ? &range
                                   : ImGui::CalcTextSize(number.c_str()).x <= room ? &number
                                                                                   : nullptr;
        if(label != nullptr)
        {
            const ImVec2 size = ImGui::CalcTextSize(label->c_str());
            draw_list->AddText(ImVec2(0.5f * (segment_min.x + segment_max.x - size.x),
                                      0.5f * (segment_min.y + segment_max.y - size.y)),
                               text_color,
                               label->c_str());
        }
        if(ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
           ImGui::IsMouseHoveringRect(segment_min, segment_max) && !ImGui::IsAnyItemHovered() && !ImGui::IsAnyItemActive())
        {
            ImGui::SetTooltip("Cascade %u: %.1f m to %.1f m.", index, start, end);
        }
        start = end;
    }
    draw_list->AddRect(bar_min, bar_max, ImGui::GetColorU32(ImGuiCol_Border));
}

/// The bar of @p params from 0 to @p range's Shadow Distance in the current row's value cell. Dragging a boundary writes its
/// property.
auto draw_cascade_bar(rtti::context& ctx,
                      entt::meta_any& object,
                      const meta_any_proxy& var_proxy,
                      const inspected_light_shadow_range& range) -> inspect_result
{
    inspect_result result{};
    const float far_plane = range.far_plane;
    const float near_plane = std::clamp(range.near_plane, 0.0f, far_plane);
    const auto& params = object.cast<const light::directional_shadowmap_params&>();
    const std::uint32_t count = std::clamp(std::uint32_t(params.num_splits), std::uint32_t(1), shadow::max_cascade_count);
    const auto ends = get_cascade_bar_ends(params, count, near_plane, far_plane);
    const float fade_distance = far_plane * shadow::get_cascade_fade_start(far_plane, params.last_border);

    const ImVec2 bar_min = ImGui::GetCursorScreenPos();
    const ImVec2 bar_size(std::max(ImGui::GetContentRegionAvail().x, 1.0f), ImGui::GetFrameHeight() * 1.25f);
    const ImVec2 bar_max(bar_min.x + bar_size.x, bar_min.y + bar_size.y);
    draw_cascade_bar_segments(ends, count, near_plane, far_plane, fade_distance, bar_min, bar_max);

    // The boundaries, over the bar: a drag moves one between its neighbours.
    const float grip_width = std::max(ImGui::GetFontSize() * 0.5f, 4.0f);
    auto* draw_list = ImGui::GetWindowDrawList();
    ImGui::BeginDisabled(ImGui::IsReadonly());
    for(const auto& handle : make_cascade_bar_handles(ends, count, near_plane, far_plane, fade_distance))
    {
        const float x = bar_min.x + bar_size.x * std::clamp(handle.distance / far_plane, 0.0f, 1.0f);
        const float grip_top = handle.is_fade ? bar_min.y + bar_size.y * 0.5f : bar_min.y;
        ImGui::PushID(handle.property);
        ImGui::SetCursorScreenPos(ImVec2(x - grip_width * 0.5f, grip_top));
        ImGui::InvisibleButton("##boundary", ImVec2(grip_width, bar_max.y - grip_top));
        const bool is_engaged = ImGui::IsItemHovered() || ImGui::IsItemActive();
        if(is_engaged)
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        }
        draw_list->AddLine(ImVec2(x, grip_top),
                           ImVec2(x, bar_max.y),
                           ImGui::GetColorU32(is_engaged ? ImGuiCol_Text : ImGuiCol_Border),
                           is_engaged ? 2.0f : 1.0f);
        if(ImGui::IsItemActive())
        {
            const float mouse_distance = (ImGui::GetIO().MousePos.x - bar_min.x) / bar_size.x * far_plane;
            const float distance =
                std::clamp(round_cascade_bar_value(mouse_distance), handle.min_distance, handle.max_distance);
            const float value = handle.is_fade ? round_cascade_bar_value(far_plane - distance) : distance;
            write_cascade_bar_value(ctx, object, var_proxy, handle.property, value, result);
        }
        result.edit_finished |= ImGui::IsItemDeactivated();
        ImGui::SetItemTooltipEx("%s", handle.tooltip.c_str());
        ImGui::PopID();
    }
    ImGui::EndDisabled();
    ImGui::SetCursorScreenPos(bar_min);
    ImGui::Dummy(bar_size);
    return result;
}

/// Whether the inspector's filter lets the bar show: nothing filters, or the rows around it matched whole.
auto is_cascade_bar_shown(rtti::context& ctx) -> bool
{
    const auto& filter = ctx.get_cached<inspector_context>().filter;
    return !filter.is_active() || filter.matched_ancestors > 0 ||
           string_utils::to_lower(CASCADE_BAR_LABEL).find(filter.text) != std::string::npos;
}

} // namespace

auto inspect_color_temperature(float& kelvin, const entt::meta_custom& custom) -> inspect_result
{
    const float min_kelvin = entt::get_attribute_as<float>(custom, "min");
    const float max_kelvin = entt::get_attribute_as<float>(custom, "max");
    const auto format = entt::get_attribute_as<std::string>(custom, "format");
    const float side = ImGui::GetFrameHeight();
    const float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
    const float slider_width = std::max(ImGui::CalcItemWidth() - side - spacing, side);

    inspect_result result{};
    auto* toggle = get_row_toggle();
    ImGui::BeginGroup();
    if(toggle != nullptr && !toggle->is_on)
    {
        toggle->is_turned_on = draw_idle_temperature(kelvin, min_kelvin, max_kelvin, format.c_str(), slider_width);
    }
    else
    {
        result = draw_temperature_slider(kelvin, min_kelvin, max_kelvin, format.c_str(), slider_width);
    }

    ImGui::SameLine(0.0f, spacing);
    if(pick_temperature_preset(kelvin, format.c_str()))
    {
        result.changed = true;
        result.edit_finished = true;
    }
    ImGui::EndGroup();
    return result;
}

auto inspector_directional_shadowmap_params::holds_row_name(const entt::meta_any& value,
                                                            const std::string& lowercase_text) const -> bool
{
    if(string_utils::to_lower(CASCADE_BAR_LABEL).find(lowercase_text) != std::string::npos)
    {
        return true;
    }
    for(auto&& [id, prop] : value.type().data())
    {
        if(entt::is_property_visible(value, prop) &&
           string_utils::to_lower(entt::get_pretty_name(prop)).find(lowercase_text) != std::string::npos)
        {
            return true;
        }
    }
    return false;
}

void inspector_directional_shadowmap_params::before_inspect(const entt::meta_data& prop, const entt::meta_any& object)
{
    // A "header" attribute drew the title already, and a flattened sub-object has none.
    const bool has_title = entt::get_attribute_as<std::string>(prop, "header").empty() &&
                           !entt::is_property_flattable(object, prop);
    title_ = has_title ? entt::get_pretty_name(prop) : std::string{};
}

void inspector_directional_shadowmap_params::after_inspect(const entt::meta_data& prop, const entt::meta_any& object)
{
    title_.clear();
}

auto inspector_directional_shadowmap_params::inspect(rtti::context& ctx,
                                                     entt::meta_any& var,
                                                     const meta_any_proxy& var_proxy,
                                                     const var_info& info,
                                                     const entt::meta_custom& custom) -> inspect_result
{
    if(!title_.empty())
    {
        draw_property_header(title_, ImGui::GetCursorPosY() > ctx.get_cached<inspector_context>().rows_top_y);
    }
    const auto range = g_inspected_light_shadow_range;
    return inspect_var_properties(
        ctx,
        var,
        var_proxy,
        info,
        custom,
        [&](entt::meta_any& object, const entt::meta_data& prop, inspect_result& result)
        {
            if(entt::get_name(prop) != "splits")
            {
                return false;
            }
            // The count's row, then the bar of what it splits.
            result |= inspect_property(ctx, object, var_proxy, prop);
            if(range.is_set && range.far_plane > 0.0f && is_cascade_bar_shown(ctx))
            {
                property_layout bar_row(CASCADE_BAR_LABEL, CASCADE_BAR_TOOLTIP);
                result |= draw_cascade_bar(ctx, object, var_proxy, range);
            }
            return true;
        });
}

auto inspector_skylight_component::inspect(rtti::context& ctx,
                                           entt::meta_any& var,
                                           const meta_any_proxy& var_proxy,
                                           const var_info& info,
                                           const entt::meta_custom& custom) -> inspect_result
{
    row_notes notes(var.base().data());
    // The scene being edited: the prefab's in prefab mode.
    auto* scene = ctx.get_cached<editing_manager>().get_active_scene(ctx);
    if(scene != nullptr && find_scene_wind(*scene->registry).has_wind)
    {
        notes.add("cloud_wind_direction",
                  {false, "The scene's Wind sets the way the clouds drift. This direction is for scenes without one."});
    }
    return inspect_var_properties(ctx, var, var_proxy, info, custom);
}

auto inspector_light_component::inspect(rtti::context& ctx,
                                        entt::meta_any& var,
                                        const meta_any_proxy& var_proxy,
                                        const var_info& info,
                                        const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<light_component&>();
    inspect_result result{};
    row_notes notes(var.base().data());
    if(data.get_light().type != light_type::directional)
    {
        notes.add("light.shadow_params.far_plane",
                  {false, "Only directional lights use it. This light casts shadows over its Range."});
    }
    {
        // The cascade bar spans this light's Shadow Distance.
        const inspected_context_scope<inspected_light_shadow_range> range(
            g_inspected_light_shadow_range,
            {true, data.get_light().shadow_params.near_plane, data.get_light().shadow_params.far_plane});
        light_color_rows color_rows;
        const sub_object_drawer draw_light_row = [&](entt::meta_any& object,
                                                     const meta_any_proxy& object_proxy,
                                                     const entt::meta_data& prop,
                                                     inspect_result& row)
        {
            return color_rows.draw(ctx, object, object_proxy, prop, row);
        };
        result = inspect_var_properties(ctx,
                                        var,
                                        var_proxy,
                                        info,
                                        custom,
                                        [&](entt::meta_any& object, const entt::meta_data& prop, inspect_result& row)
                                        {
                                            row |= inspect_property(ctx, object, var_proxy, prop, draw_light_row);
                                            return true;
                                        });
    }
    const auto& light_val = data.get_light();
    

    if(light_val.draws_shadows())
    {
        ImGui::AlignTextToFramePadding();
        if(ImGui::TreeNode("Shadow Maps"))
        {
            ImGui::TreePush("Shadow Maps");

            auto& generator = data.get_shadowmap_generator();

            auto depth_type = generator.get_depth_type();

            ImGui::BeginGroup();
            auto program = generator.get_depth_render_program(depth_type);
            program->begin();
            // A light in the shadow atlas shows its tile, not the whole atlas.
            const auto uv_rect = generator.get_map_uv_rect();
            ImGui::Image(ImGui::ToTex(generator.get_rt_texture(0), 0, program->native_handle()).id,
                         ImVec2(256, 250),
                         ImVec2(uv_rect.x, uv_rect.y),
                         ImVec2(uv_rect.x + uv_rect.z, uv_rect.y + uv_rect.w));

            if(light_val.type == light_type::directional)
            {
                for(uint8_t ii = 1; ii < light_val.directional_shadow_params.num_splits; ++ii)
                {
                    ImGui::Image(ImGui::ToTex(generator.get_rt_texture(ii),
                                                0,
                                                program->native_handle())
                                        .id,
                                    ImVec2(256, 256));
                }
            }
            program->end();
            ImGui::EndGroup();

            ImGui::TreePop();
            ImGui::TreePop();
        }

    }


    return result;
}

auto inspector_fog_component::inspect(rtti::context& ctx,
                                      entt::meta_any& var,
                                      const meta_any_proxy& var_proxy,
                                      const var_info& info,
                                      const entt::meta_custom& custom) -> inspect_result
{
    const auto& data = var.cast<const fog_component&>();
    row_notes notes(var.base().data());
    // The scene being edited: the prefab's in prefab mode.
    auto* scene = ctx.get_cached<editing_manager>().get_active_scene(ctx);
    if(!data.settings.volumetric && scene != nullptr && has_enabled_gi_component(*scene->registry))
    {
        notes.add("settings.volumetric",
                  {false,
                   "Only volumetric fog keeps sky light and sunlight out of rooms and caves. Without it, the fog in "
                   "them glows as if they were open to the sky."});
    }
    return inspect_var_properties(ctx, var, var_proxy, info, custom);
}

} // namespace unravel
