#include "inspector_coretypes.h"
#include "inspector_light.h"
#include "multi_edit.h"
#include "editor/format/format_bytes.h"
#include "imgui/imgui.h"
// #include <engine/assets/asset_manager.h>
// #include <engine/engine.h>
// #include <engine/rendering/ecs/components/text_component.h>
#include <filedialog/filedialog.h>
#include <limits>
#include <string>
#include <string_utils/utils.h>
#include <filesystem/filesystem.h>
#include <imgui/imgui_internal.h>

namespace unravel
{

namespace
{

// auto get_wrap_marker() -> std::string
// {
//     return "\n\r";
// }

// auto wrap_text_two_passes(text_component& tc, const std::string& raw, float width_px, float height_px) -> std::string
// {
//     // common setup
//     float w_m = tc.px_to_meters(width_px);
//     float h_m = tc.px_to_meters(height_px);
//     tc.set_area({w_m, h_m});
//     tc.set_is_rich_text(false);

//     // 1) First pass: extract "logical" lines by disabling wrapping
//     tc.set_overflow_type(text_component::overflow_type::none);
//     tc.set_text(raw);
//     auto orig = tc.get_lines();

//     std::string out;

//     // 2) Now for each original line, re-wrap under word-wrap
//     tc.set_overflow_type(text_component::overflow_type::word);

//     for(size_t i = 0; i < orig.size(); ++i)
//     {
//         auto& para = orig[i];

//         // wrap *that* paragraph
//         tc.set_text(para.line);
//         auto wrapped = tc.get_lines();
//         for(size_t j = 0; j < wrapped.size(); ++j)
//         {
//             out += wrapped[j].line;
//             // insert your wrap-marker between soft-wrapped lines
//             if(j + 1 < wrapped.size())
//             {
//                 out += get_wrap_marker();
//             }
//         }

//         // preserve the *one* hard newline that was between paragraphs
//         if(i + 1 < orig.size())
//         {
//             out += '\n';
//         }
//     }

//     return out;
// }

// auto wrap_text(const std::string& input, float width, float height) -> std::string
// {
//     text_component tc;

//     auto& ctx = engine::context();
//     auto& am = ctx.get_cached<asset_manager>();
//     tc.set_font(font::default_regular());
//     tc.set_font_size(ImGui::GetFontSize());
//     tc.set_is_rich_text(false);

//     return wrap_text_two_passes(tc, input, width, height);
// }

// auto unwrap_text(const std::string& input) -> std::string
// {
//     return string_utils::replace(input, get_wrap_marker(), "");
// }

// // A wrapper around ImGui::InputTextMultiline that preserves user newlines
// // but only wraps on our custom "\n\r" markers.
// template<size_t BuffSize = 256>
// auto InputTextWidgetMultilineWrapped(const char* label, std::string& raw_buf, ImGuiInputTextFlags flags = 0, ImVec2 size = ImVec2(0, 0)) -> bool
// {
//     const ImGuiStyle& style = ImGui::GetStyle();
//     const ImVec2 label_size = ImGui::CalcTextSize(label, NULL, true);
//     float h = (true ? ImGui::GetFontSize() * 8.0f : label_size.y);
//     ImVec2 frame_size =
//         ImGui::CalcItemSize(ImVec2(0.0f, 0.0f),
//                             ImGui::CalcItemWidth(),
//                             h + style.FramePadding.y * 2.0f); // Arbitrary default of 8 lines high for multi-line
//     bool changed = false;

//     // 1) If we're not currently editing, regenerate display_buf from raw_buf:
//     auto display_buf = wrap_text(raw_buf, (frame_size.x - style.ScrollbarSize), frame_size.y);

//     // 2) Show InputTextMultiline on display_buf:
//     ImGui::SetNextItemWidth(frame_size.x);
//     if(ImGui::InputTextWidget<BuffSize>(label, display_buf, true, flags, size))
//     {
//         raw_buf = unwrap_text(display_buf);
//         changed = true;
//     }

//     return changed;
// }

enum class SizeUnit
{
    B,  // bytes
    KB, // kilobytes
    MB, // megabytes
    GB  // gigabytes
};
static SizeUnit parseUnit(const std::string& unitStr)
{
    // Convert to lowercase (optional) to handle upper/lower differences
    // or handle them explicitly if you prefer:
    std::string lower;
    lower.reserve(unitStr.size());
    for(char c : unitStr)
    {
        lower.push_back(static_cast<char>(std::tolower(c)));
    }

    if(lower == "b")
        return SizeUnit::B;
    if(lower == "kb")
        return SizeUnit::KB;
    if(lower == "mb")
        return SizeUnit::MB;
    if(lower == "gb")
        return SizeUnit::GB;

    return SizeUnit::B;
}

bool display_size_unit(const char* label,
                       float value,                 // The variable we store in the "input" unit
                       const std::string& inUnitStr // e.g. "b"
)
{
    const SizeUnit inUnit = parseUnit(inUnitStr);
    static const float factors[] = {
        1.0f,                     // B
        1024.0f,                  // KB
        1024.0f * 1024.0f,        // MB
        1024.0f * 1024.0f * 1024.0f // GB
    };

    const float bytes = value * factors[static_cast<int>(inUnit)];
    ImGui::LabelText(label, "%s", format_bytes(static_cast<std::uint64_t>(bytes)).c_str());

    return false; // so the caller knows if the value changed
}
} // namespace

template<typename T>
auto inspect_scalar(rtti::context& ctx,
                    entt::meta_any& var,
                    const var_info& info,
                    const entt::meta_custom& custom,
                    const char* format = nullptr) -> inspect_result
{
    inspect_result result{};

    auto& data = var.cast<T&>();
    {
        // lowest, not min: a float's min is its smallest positive value, which would stop a drag at zero.
        T min{std::numeric_limits<T>::lowest()};
        T max{std::numeric_limits<T>::max()};
        float step{0.5};
        bool has_min{};
        bool has_max{};

        auto min_var = entt::get_attribute(custom, "min");
        if(min_var && min_var.allow_cast<T>())
        {
            min = min_var.cast<T>();
            has_min = true;
        }

        auto max_var = entt::get_attribute(custom, "max");
        if(max_var && max_var.allow_cast<T>())
        {
            max = max_var.cast<T>();
            has_max = true;
        }

        auto step_var = entt::get_attribute(custom, "step");
        if(step_var && step_var.try_cast<float>())
        {
            step = step_var.cast<float>();
        }

        auto fmt = entt::get_attribute_as<std::string>(custom, "format");
        if(!fmt.empty())
        {
            if(fmt == "size")
            {
                auto storage_data = static_cast<float>(data);

                std::string data_format = entt::get_attribute_as<std::string>(custom, "data_format");
                if(data_format.empty())
                {
                    data_format = "B";
                }

                result.changed = display_size_unit("##", storage_data, data_format);
                ImGui::ActiveItemWrapMousePos();

                result.edit_finished = ImGui::IsItemDeactivatedAfterEdit();
                ImGui::DrawItemActivityOutline();
                return result;
            }
            if(format == nullptr)
            {
                format = fmt.c_str();
            }
        }

        bool is_range = has_min && has_max;

        if(is_range)
        {
            if(std::is_floating_point_v<T>)
            {
                if(format == nullptr)
                {
                    if(step < 0.001)
                    {
                        format = "%.4f";
                    }
                    if(step < 0.0001)
                    {
                        format = "%.5f";
                    }
                }
            }

            result.changed = ImGui::KnobSliderScalarT("##", &data, min, max, format);
            result.edit_finished = ImGui::IsItemDeactivatedAfterEdit();
            ImGui::DrawItemActivityOutline();
        }
        else
        {
            if(min_var)
            {
                max = std::numeric_limits<T>::max();
            }

            result.changed = ImGui::DragScalarT("##", &data, step, min, max, format);
            ImGui::ActiveItemWrapMousePos();
            if(result.changed)
            {
                multi_edit::note_drag_change(static_cast<double>(min), static_cast<double>(max));
            }

            result.edit_finished = ImGui::IsItemDeactivatedAfterEdit();
            ImGui::DrawItemActivityOutline();
        }
    }


    if(result.changed)
    {
        int a = 0;
        a++;
    }

    return result;
}


auto inspector_bool::inspect(rtti::context& ctx,
                                 entt::meta_any& var,
                                 const meta_any_proxy& var_proxy,
                                 const var_info& info,
                                 const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<bool&>();
    inspect_result result{};

    {
        ImGui::BeginDisabled(info.read_only);

        result.changed = ImGui::Checkbox("##", &data);
        result.edit_finished = result.changed;

        ImGui::EndDisabled();
        ImGui::DrawItemActivityOutline();
    }

    return result;
}   


auto inspector_float::inspect(rtti::context& ctx,
                                  entt::meta_any& var,
                                  const meta_any_proxy& var_proxy,
                                  const var_info& info,
                                  const entt::meta_custom& custom) -> inspect_result
{
    if(entt::get_attribute_as<std::string>(custom, "type") == "color_temperature")
    {
        return inspect_color_temperature(var.cast<float&>(), custom);
    }
    return inspect_scalar<float>(ctx, var, info, custom);
}


auto inspector_double::inspect(rtti::context& ctx,
                                   entt::meta_any& var,
                                   const meta_any_proxy& var_proxy,
                                   const var_info& info,
                                   const entt::meta_custom& custom) -> inspect_result
{
    return inspect_scalar<double>(ctx, var, info, custom);
}

auto inspector_int8::inspect(rtti::context& ctx,
                                 entt::meta_any& var,
                                 const meta_any_proxy& var_proxy,
                                 const var_info& info,
                                 const entt::meta_custom& custom) -> inspect_result
{
    return inspect_scalar<int8_t>(ctx, var, info, custom);
}


auto inspector_int16::inspect(rtti::context& ctx,
                                  entt::meta_any& var,
                                  const meta_any_proxy& var_proxy,
                                  const var_info& info,
                                  const entt::meta_custom& custom) -> inspect_result
{
    return inspect_scalar<int16_t>(ctx, var, info, custom);
}


auto inspector_int32::inspect(rtti::context& ctx,
                                  entt::meta_any& var,
                                  const meta_any_proxy& var_proxy,
                                  const var_info& info,
                                  const entt::meta_custom& custom) -> inspect_result
{
    return inspect_scalar<int32_t>(ctx, var, info, custom);
}


auto inspector_int64::inspect(rtti::context& ctx,
                                  entt::meta_any& var,
                                  const meta_any_proxy& var_proxy,
                                  const var_info& info,
                                  const entt::meta_custom& custom) -> inspect_result
{
    return inspect_scalar<int64_t>(ctx, var, info, custom);
}


auto inspector_uint8::inspect(rtti::context& ctx,
                                  entt::meta_any& var,
                                  const meta_any_proxy& var_proxy,
                                  const var_info& info,
                                  const entt::meta_custom& custom) -> inspect_result
{
    return inspect_scalar<uint8_t>(ctx, var, info, custom);
}


auto inspector_uint16::inspect(rtti::context& ctx,
                                  entt::meta_any& var,
                                  const meta_any_proxy& var_proxy,
                                  const var_info& info,
                                  const entt::meta_custom& custom) -> inspect_result
{
    return inspect_scalar<uint16_t>(ctx, var, info, custom);
}


auto inspector_uint32::inspect(rtti::context& ctx,
                                  entt::meta_any& var,
                                  const meta_any_proxy& var_proxy,
                                  const var_info& info,
                                  const entt::meta_custom& custom) -> inspect_result
{
    return inspect_scalar<uint32_t>(ctx, var, info, custom);
}


auto inspector_uint64::inspect(rtti::context& ctx,
                                  entt::meta_any& var,
                                  const meta_any_proxy& var_proxy,
                                  const var_info& info,
                                  const entt::meta_custom& custom) -> inspect_result
{
    return inspect_scalar<uint64_t>(ctx, var, info, custom);
}

namespace
{
/// The height of a text box that shows @p text, at least @p min_lines lines and at most @p max_lines: the lines it
/// holds, wrapped lines counted when @p wrap.
auto get_text_area_height(const std::string& text, bool wrap, int min_lines, int max_lines) -> float
{
    const ImGuiStyle& style = ImGui::GetStyle();
    const float line_height = ImGui::GetTextLineHeight();
    const float wrap_width = wrap ? ImGui::CalcItemWidth() - style.FramePadding.x * 2.0f : -1.0f;
    const float text_height = ImGui::CalcTextSize(text.c_str(), nullptr, false, wrap_width).y;
    const int text_lines = std::max(1, static_cast<int>(text_height / line_height + 0.5f));
    const int lines = std::clamp(text_lines, min_lines, std::max(min_lines, max_lines));
    return line_height * static_cast<float>(lines) + style.FramePadding.y * 2.0f;
}
} // namespace

auto inspector_string::inspect(rtti::context& ctx,
                               entt::meta_any& var,
                               const meta_any_proxy& var_proxy,
                               const var_info& info,
                               const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<std::string&>();

    ImGuiInputTextFlags flags = ImGuiInputTextFlags_AutoSelectAll;

    if(info.read_only)
    {
        flags |= ImGuiInputTextFlags_ReadOnly;
    }

    bool multiline = entt::get_attribute_as<bool>(custom, "multiline");

    bool wrap = entt::get_attribute_as<bool>(custom, "wrap");
    std::string text_type = entt::get_attribute_as<std::string>(custom, "type");

    inspect_result result{};

    if(multiline)
    {
        ImVec2 widget_size = ImVec2(0, 0);
        if(text_type == "code")
        {
            widget_size = ImVec2(ImGui::GetContentRegionAvail());
        }
        if(wrap)
        {
            flags |= ImGuiInputTextFlags_WordWrap;
        }
        // "min_lines" and "max_lines": the box shows at least the one and grows with its text to the other.
        const int min_lines = entt::get_attribute_as<int>(custom, "min_lines");
        if(min_lines > 0)
        {
            widget_size.y = get_text_area_height(data, wrap, min_lines, entt::get_attribute_as<int>(custom, "max_lines"));
        }
     
        result.changed |= ImGui::InputTextStringMultiline("##", data, widget_size, flags);
    }
    else
    {
        result.changed |= ImGui::InputTextString("##", data, flags);
    }
    result.edit_finished |= ImGui::IsItemDeactivatedAfterEdit();

    std::string example = entt::get_attribute_as<std::string>(custom, "example");

    if(!example.empty())
    {
        ImGui::BeginDisabled(info.read_only);
        if(ImGui::Button(ICON_MDI_NOTE_TEXT))
        {
            data = example;
            result.changed = true;
            result.edit_finished = true;
        }
        ImGui::EndDisabled();

        ImGui::SetItemTooltipEx("Example Text.");
    }

    ImGui::DrawItemActivityOutline();
    return result;
}


auto inspector_path::inspect(rtti::context& ctx,
                                 entt::meta_any& var,
                                 const meta_any_proxy& var_proxy,
                                 const var_info& info,
                                 const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<fs::path&>();

    ImGuiInputTextFlags flags = ImGuiInputTextFlags_AutoSelectAll;

    if(info.read_only)
    {
        flags |= ImGuiInputTextFlags_ReadOnly;
    }

    inspect_result result{};

    std::string picked = data.generic_string();
    // "relative_to" names the folder a relative path lies in (a protocol root such as app:/). The dialogs
    // start from the full path, and a picked path inside that folder is kept relative to it.
    const auto relative_to = entt::get_attribute_as<std::string>(custom, "relative_to");
    const fs::path base = relative_to.empty() ? fs::path{} : fs::resolve_protocol(relative_to);
    std::string dialog_path = fs::resolve_relative_to(data, base).generic_string();

    if(!info.read_only)
    {
        std::string type = "directory";
        auto type_var = entt::get_attribute_as<std::string>(custom, "type");
        if(!type_var.empty())
        {
            type = type_var;
        }

        if(type == "file")
        {
            if(ImGui::Button(ICON_MDI_FILE_SEARCH))
            {
                if(native::open_file_dialog(dialog_path, {}))
                {
                    data = fs::make_relative_if_inside(dialog_path, base);
                    picked = data.generic_string();
                    result.changed = true;
                    result.edit_finished |= true;
                }
            }
            ImGui::SetItemTooltipEx("Pick a file...");
        }
        else
        {
            if(ImGui::Button(ICON_MDI_FOLDER_SEARCH))
            {
                if(native::pick_folder_dialog(dialog_path))
                {
                    data = fs::make_relative_if_inside(dialog_path, base);
                    picked = data.generic_string();
                    result.changed = true;
                    result.edit_finished |= true;
                }
            }
            ImGui::SetItemTooltipEx("Pick a location...");

            if(!data.empty())
            {
                ImGui::SameLine();
                if(ImGui::Button(ICON_MDI_FOLDER_OPEN))
                {
                    fs::show_in_graphical_env(fs::resolve_relative_to(data, base));
                }
                ImGui::SetItemTooltipEx("Open in Explorer");
            }
        }
        ImGui::SameLine();
    }

    // The buttons share the row, so the field takes the width they leave. "hint" shows in the empty field.
    ImGui::SetNextItemWidth(ImMax(1.0f, ImGui::GetContentRegionAvail().x));
    const auto hint = entt::get_attribute_as<std::string>(custom, "hint");
    result.changed |= ImGui::InputTextString("##", picked, flags, hint.c_str());
    result.edit_finished |= ImGui::IsItemDeactivatedAfterEdit();
    if(result.edit_finished)
    {
        data = picked;
        data.make_preferred();
        result.changed = true;
    }

    ImGui::DrawItemActivityOutline();

    return result;
}


auto inspector_duration_sec_float::inspect(rtti::context& ctx,
                                           entt::meta_any& var,
                                           const meta_any_proxy& var_proxy,
                                           const var_info& info,
                                           const entt::meta_custom& custom) -> inspect_result
{
    auto data = var.cast<std::chrono::duration<float>>();
    auto count = data.count();
    entt::meta_any v = count;

    auto result = inspect_scalar<float>(ctx, v, info, custom, "%.3fs");
    if(result.changed)
    {
        count = v.cast<float>();
        var = std::chrono::duration<float>(count);
    }

    return result;
}


auto inspector_duration_sec_double::inspect(rtti::context& ctx,
                                            entt::meta_any& var,
                                            const meta_any_proxy& var_proxy,
                                            const var_info& info,
                                            const entt::meta_custom& custom) -> inspect_result
{
    auto data = var.cast<std::chrono::duration<double>>();
    auto count = data.count();
    entt::meta_any v = count;
    auto result = inspect_scalar<double>(ctx, v, info, custom, "%.3fs");
    if(result.changed)
    {
        count = v.cast<double>();
        var = std::chrono::duration<double>(count);
    }

    return result;
}

auto inspector_uuid::inspect(rtti::context& ctx,
                             entt::meta_any& var,
                             const meta_any_proxy& var_proxy,
                             const var_info& info,
                             const entt::meta_custom& custom) -> inspect_result
{
    auto& data = var.cast<hpp::uuid&>();

    ImGuiInputTextFlags flags = ImGuiInputTextFlags_AutoSelectAll;

    if(info.read_only)
    {
        flags |= ImGuiInputTextFlags_ReadOnly;
    }

    auto str = hpp::to_string(data);

    inspect_result result{};

    result.changed = ImGui::InputTextWidget<128>("##", str, false, flags);
    result.edit_finished = ImGui::IsItemDeactivatedAfterEdit();
    ImGui::DrawItemActivityOutline();

    if(result.edit_finished)
    {
        auto parse_result = hpp::uuid::from_string(str);
        if(parse_result)
        {
            data = parse_result.value();
            result.changed = true;
            return result;
        }
    }

    result = {};
    return result;
}
} // namespace unravel
