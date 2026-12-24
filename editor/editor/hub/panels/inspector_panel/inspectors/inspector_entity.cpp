#include "inspector_entity.h"
#include "entt/meta/meta.hpp"
#include "inspector.h"
#include "inspector_script.h"
#include "inspectors.h"
#include "reflection/reflection.h"

#include <editor/imgui/integration/imgui_context_menu_style.h>
#include <editor/imgui/integration/imgui_style.h>
#include <editor/audit/limited_components.h>
#include <editor/editing/component_clipboard.h>
#include <editor/editing/offered_components.h>
#include <editor/editing/script_commands.h>
#include <editor/editing/actions/composite_action.h>
#include "multi_edit.h"
#include <editor/editing/editing_manager.h>
#include <editor/hub/panels/entity_panel.h>
#include <editor/imgui/imgui_interface.h>
#include <editor/scripting/editor_script_system.h>
#include <editor/system/project_manager.h>
#include <engine/assets/asset_manager.h>
#include <engine/engine.h>
#include <engine/meta/ecs/components/all_components.h>
#include <engine/meta/ecs/components/component_disables.h>
#include <engine/profiler/profiler.h>
#include <engine/rendering/font.h>
#include <engine/scripting/ecs/systems/script_system.h>

#include <hpp/type_name.hpp>
#include <hpp/utility.hpp>
#include <hpp/finally.hpp>
#include <string_utils/utils.h>

#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>

#include <algorithm>
#include <map>
namespace unravel
{

namespace
{
// Meta attribute holding a component's menu category; nested levels use the separator, e.g. "Physics/Colliders".
constexpr const char* COMPONENT_MENU_CATEGORY_ATTRIBUTE = "category";
constexpr const char* COMPONENT_MENU_CATEGORY_SEPARATOR = "/";
// C# script components carry no meta attribute; they are listed under this category.
constexpr const char* SCRIPT_COMPONENT_MENU_CATEGORY = "Scripting";
// Menu metrics: sizes in font-size units scale with the UI font; paddings are pixels like the rest of the style.
constexpr float COMPONENT_MENU_WIDTH_EM = 20.0f;
constexpr float COMPONENT_MENU_LIST_HEIGHT_EM = 20.0f;
constexpr float COMPONENT_MENU_ROW_PADDING_EM = 0.35f;
constexpr float COMPONENT_MENU_ICON_COLUMN_EM = 1.7f;
constexpr float COMPONENT_MENU_ROW_GAP = 2.0f;
constexpr float COMPONENT_MENU_ROUNDING = 4.0f;
constexpr float COMPONENT_MENU_SEARCH_PADDING_X = 8.0f;
constexpr float COMPONENT_MENU_SEARCH_PADDING_Y = 6.0f;
// Secondary elements (folder icons, chevrons, category hints) use the text color at this alpha.
constexpr float COMPONENT_MENU_MUTED_ALPHA = 0.6f;
// Drop-target frame drawn around the component list and the "Add Component" button while a script file is dragged.
constexpr float SCRIPT_DROP_FRAME_THICKNESS = 2.0f;

// Note drawn on a component another component has taken over from (see component_disables.h).
constexpr ImU32 COMPONENT_NOTE_ICON_COLOR = IM_COL32(255, 190, 60, 255);
constexpr ImU32 COMPONENT_NOTE_BACKGROUND_COLOR = IM_COL32(255, 190, 60, 26);
constexpr float COMPONENT_NOTE_ROUNDING = 4.0f;
/// Between the note's icon and its text, in font sizes.
constexpr float COMPONENT_NOTE_ICON_GAP_EM = 0.4f;

constexpr float COMPONENT_HEADER_ROUNDING = 4.0f;
/// Between the icon and the name, in font sizes.
constexpr float COMPONENT_HEADER_ICON_GAP_EM = 0.4f;
constexpr float COMPONENT_HEADER_SETTINGS_ALPHA = 0.7f;
constexpr ImU32 COMPONENT_HEADER_SETTINGS_HOVERED_COLOR = IM_COL32(255, 255, 255, 28);
constexpr ImU32 COMPONENT_HEADER_SETTINGS_ACTIVE_COLOR = IM_COL32(255, 255, 255, 46);
constexpr ImVec4 DRAG_DROP_TARGET_COLOR{1.0f, 1.0f, 0.0f, 1.0f};

template<typename T>
auto get_component_icon() -> std::string
{
    // Core components
    if constexpr(std::is_same<T, id_component>::value)
    {
        return ICON_MDI_IDENTIFIER;
    }
    else if constexpr(std::is_same<T, tag_component>::value)
    {
        return ICON_MDI_TAG;
    }
    else if constexpr(std::is_same<T, layer_component>::value)
    {
        return ICON_MDI_LAYERS;
    }
    else if constexpr(std::is_same<T, prefab_component>::value)
    {
        return ICON_MDI_CUBE;
    }
    else if constexpr(std::is_same<T, prefab_id_component>::value)
    {
        return ICON_MDI_CUBE_OUTLINE;
    }
    // Transform
    else if constexpr(std::is_same<T, transform_component>::value)
    {
        return ICON_MDI_AXIS_ARROW;
    }
    // Test/Debug
    else if constexpr(std::is_same<T, test_component>::value)
    {
        return ICON_MDI_BUG;
    }
    // Rendering components
    else if constexpr(std::is_same<T, model_component>::value)
    {
        return ICON_MDI_SHAPE;
    }
    else if constexpr(std::is_same<T, submesh_component>::value)
    {
        return ICON_MDI_SHAPE_OUTLINE;
    }
    else if constexpr(std::is_same<T, camera_component>::value)
    {
        return ICON_MDI_CAMERA;
    }
    else if constexpr(std::is_same<T, text_component>::value)
    {
        return ICON_MDI_TEXT;
    }
    else if constexpr(std::is_same<T, line_component>::value)
    {
        return ICON_MDI_VECTOR_POLYLINE;
    }
    else if constexpr(std::is_same<T, trail_component>::value)
    {
        return ICON_MDI_CHART_BELL_CURVE;
    }
    else if constexpr(std::is_same<T, foliage_component>::value)
    {
        return ICON_MDI_PINE_TREE;
    }
    else if constexpr(std::is_same<T, wind_component>::value)
    {
        return ICON_MDI_WEATHER_WINDY;
    }
    // Navigation
    else if constexpr(std::is_same<T, nav_mesh_volume_component>::value)
    {
        return ICON_MDI_SIGN_DIRECTION;
    }
    else if constexpr(std::is_same<T, nav_area_component>::value)
    {
        return ICON_MDI_VECTOR_SQUARE;
    }
    else if constexpr(std::is_same<T, nav_obstacle_component>::value)
    {
        return ICON_MDI_TRAFFIC_CONE;
    }
    else if constexpr(std::is_same<T, nav_link_component>::value)
    {
        return ICON_MDI_TRANSIT_CONNECTION_VARIANT;
    }
    else if constexpr(std::is_same<T, nav_build_around_component>::value)
    {
        return ICON_MDI_RADAR;
    }
    // Terrain
    else if constexpr(std::is_same<T, terrain_component>::value)
    {
        return ICON_MDI_TERRAIN;
    }
    else if constexpr(std::is_same<T, terrain_heightmap_component>::value)
    {
        return ICON_MDI_IMAGE_FILTER_HDR;
    }
    else if constexpr(std::is_same<T, terrain_paint_component>::value)
    {
        return ICON_MDI_BRUSH;
    }
    else if constexpr(std::is_same<T, terrain_flatten_component>::value)
    {
        return ICON_MDI_ARROW_COLLAPSE_VERTICAL;
    }
    else if constexpr(std::is_same<T, terrain_noise_component>::value)
    {
        return ICON_MDI_WAVES;
    }
    else if constexpr(std::is_same<T, terrain_hole_component>::value)
    {
        return ICON_MDI_CIRCLE_OUTLINE;
    }
    // Animation
    else if constexpr(std::is_same<T, animation_component>::value)
    {
        return ICON_MDI_ANIMATION;
    }
    else if constexpr(std::is_same<T, bone_component>::value)
    {
        return ICON_MDI_BONE;
    }
    else if constexpr(std::is_same<T, two_bone_ik_component>::value)
    {
        return ICON_MDI_ARM_FLEX;
    }
    else if constexpr(std::is_same<T, chain_ik_component>::value)
    {
        return ICON_MDI_VECTOR_POLYLINE;
    }
    else if constexpr(std::is_same<T, look_at_ik_component>::value)
    {
        return ICON_MDI_EYE_OUTLINE;
    }
    else if constexpr(std::is_same<T, foot_ik_component>::value)
    {
        return ICON_MDI_FOOT_PRINT;
    }
    else if constexpr(std::is_same<T, spring_bone_component>::value)
    {
        return ICON_MDI_WAVES;
    }
    // Lighting
    else if constexpr(std::is_same<T, light_component>::value)
    {
        return ICON_MDI_LIGHTBULB;
    }
    else if constexpr(std::is_same<T, skylight_component>::value)
    {
        return ICON_MDI_WEATHER_SUNNY;
    }
    else if constexpr(std::is_same<T, reflection_probe_component>::value)
    {
        return ICON_MDI_REFLECT_HORIZONTAL;
    }
    // Physics
    else if constexpr(std::is_same<T, physics_component>::value)
    {
        return ICON_MDI_ATOM;
    }
    else if constexpr(std::is_same<T, joint_component>::value)
    {
        return ICON_MDI_LINK;
    }
    else if constexpr(std::is_same<T, ragdoll_component>::value)
    {
        return ICON_MDI_HUMAN;
    }
    // Audio
    else if constexpr(std::is_same<T, audio_source_component>::value)
    {
        return ICON_MDI_VOLUME_HIGH;
    }
    else if constexpr(std::is_same<T, audio_listener_component>::value)
    {
        return ICON_MDI_EAR_HEARING;
    }
    // Video
    else if constexpr(std::is_same<T, video_player_component>::value)
    {
        return ICON_MDI_FILMSTRIP;
    }
    // Scripting
    else if constexpr(std::is_same<T, script_component>::value)
    {
        return ICON_MDI_LANGUAGE_CSHARP;
    }
    // Post-processing effects (using similar icons for consistency)
    else if constexpr(std::is_same<T, auto_exposure_component>::value)
    {
        return ICON_MDI_BRIGHTNESS_AUTO;
    }
    else if constexpr(std::is_same<T, bloom_component>::value)
    {
        return ICON_MDI_WHITE_BALANCE_SUNNY;
    }
    else if constexpr(std::is_same<T, tonemapping_component>::value)
    {
        return ICON_MDI_BRIGHTNESS_5;
    }
    else if constexpr(std::is_same<T, fxaa_component>::value)
    {
        return ICON_MDI_FILTER;
    }
    else if constexpr(std::is_same<T, assao_component>::value)
    {
        return ICON_MDI_FILTER_OUTLINE;
    }
    else if constexpr(std::is_same<T, gtao_component>::value)
    {
        return ICON_MDI_CIRCLE_HALF_FULL;
    }
    else if constexpr(std::is_same<T, ssr_component>::value)
    {
        return ICON_MDI_MIRROR;
    }
    else if constexpr(std::is_same<T, fog_component>::value)
    {
        return ICON_MDI_WEATHER_FOG;
    }
    else if constexpr(std::is_same<T, decal_component>::value)
    {
        return ICON_MDI_STICKER_OUTLINE;
    }
    else if constexpr(std::is_same<T, fog_volume_component>::value)
    {
        return ICON_MDI_WEATHER_FOG;
    }
    else if constexpr(std::is_same<T, volume_component>::value)
    {
        return ICON_MDI_VIEW_AGENDA;
    }
    else
    {
        // Default fallback icon
        return ICON_MDI_CUBE_OUTLINE;
    }
}

struct inspect_callbacks
{
    std::function<inspect_result()> on_inspect;
    /// Puts the component back to its defaults where it is.
    std::function<void()> on_reset;
    std::function<void()> on_remove;
    std::function<bool()> can_remove;
    std::function<bool()> can_merge;
    /// Puts a copy of the component on the clipboard; empty for a component that is not copied.
    std::function<void()> on_copy;
    /// Puts a copy of every component of the entity on the clipboard.
    std::function<void()> on_copy_all;
    /// The copy of a component of this type the clipboard holds, when it holds one.
    std::function<hpp::optional<component_clipboard::copied_component>()> find_pasted;
    /// Loads a copied component's values into this one.
    std::function<void(const component_clipboard::copied_component&)> on_paste_values;
    /// Draws the component's own items of the settings popup, after the copy items: a script's commands.
    std::function<void()> on_draw_commands;

    std::string icon;
    /// What other components on the entity have taken over from this one, shown above its
    /// properties. Collected from the meta before anything is drawn (@ref collect_disable_notes).
    std::vector<std::string> disable_notes;
};

struct component_header_state
{
    bool is_open{true};
    /// The settings button or a right click on the header asked for the settings popup.
    bool wants_settings{};
};

/// Icon in the accent and the name in semi bold, drawn over the header right of its fold arrow.
void draw_component_header_title(const ImRect& header_rect, const std::string& name, const std::string& icon)
{
    const ImGuiStyle& style = ImGui::GetStyle();
    const float font_size = ImGui::GetFontSize();
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    // Where a framed header starts its label: past the fold arrow, a font size plus paddings.
    const float icon_x = header_rect.Min.x + style.FramePadding.x * 3.0f + font_size;
    const float text_y = header_rect.Min.y + style.FramePadding.y;
    draw_list->AddText(ImVec2(icon_x, text_y), ImGui::GetColorU32(imgui_style::get_accent_color()), icon.c_str());
    const float name_x = icon_x + ImGui::CalcTextSize(icon.c_str()).x + font_size * COMPONENT_HEADER_ICON_GAP_EM;
    draw_list->AddText(ImGui::GetFont(ImGui::Font::SemiBold),
                       font_size,
                       ImVec2(name_x, text_y),
                       ImGui::GetColorU32(ImGuiCol_Text),
                       name.c_str());
}

/// A flat button on the right end of the header's line. Being the last item of that line, it
/// leaves the layout where the header left it.
auto draw_component_header_settings_button(const ImRect& header_rect) -> bool
{
    const float button_size = header_rect.GetHeight();
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::GetCurrentWindow()->DC.CursorPos.x = header_rect.Max.x - button_size;
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, COMPONENT_HEADER_SETTINGS_HOVERED_COLOR);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, COMPONENT_HEADER_SETTINGS_ACTIVE_COLOR);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetColorU32(ImGuiCol_Text, COMPONENT_HEADER_SETTINGS_ALPHA));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, COMPONENT_HEADER_ROUNDING);
    const bool is_pressed = ImGui::Button(ICON_MDI_COG, ImVec2(button_size, button_size));
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(4);
    ImGui::SetItemTooltipEx("%s", "Component settings");
    return is_pressed;
}

/// The bar on top of a component: fold arrow, icon, name, and the settings button. Takes the
/// open state the inspector toolbar requests, and counts itself for the toolbar.
auto draw_component_header(inspector_context& inspector_ctx, const std::string& name, const std::string& icon)
    -> component_header_state
{
    component_header_state header{};
    const hpp::optional<bool>& open_request = inspector_ctx.component_headers_open_request;
    if(open_request)
    {
        ImGui::SetNextItemOpen(*open_request, ImGuiCond_Always);
    }
    else
    {
        ImGui::SetNextItemOpen(true, ImGuiCond_FirstUseEver);
    }
    open_next_node_while_filtering();
    // The header takes the look of a frame: a collapsing header in the selection color would
    // make every component read as selected.
    ImGui::PushStyleColor(ImGuiCol_Header, ImGui::GetColorU32(ImGuiCol_FrameBg));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImGui::GetColorU32(ImGuiCol_FrameBgHovered));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImGui::GetColorU32(ImGuiCol_FrameBgActive));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, COMPONENT_HEADER_ROUNDING);
    header.is_open = ImGui::CollapsingHeader("##component_header", nullptr, ImGuiTreeNodeFlags_AllowOverlap);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(3);
    inspector_ctx.component_headers.count(header.is_open);
    header.wants_settings = ImGui::IsItemClicked(ImGuiMouseButton_Right);
    const ImRect header_rect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    draw_component_header_title(header_rect, name, icon);
    header.wants_settings |= draw_component_header_settings_button(header_rect);
    return header;
}

/// One note: a warning icon and the wrapped message on a tinted panel. Continuation lines align
/// under the text, not under the icon.
void draw_component_disable_note(const std::string& message)
{
    const ImGuiStyle& style = ImGui::GetStyle();
    const float icon_width = ImGui::GetFontSize();
    const float icon_gap = icon_width * COMPONENT_NOTE_ICON_GAP_EM;
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, COMPONENT_NOTE_ROUNDING);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, style.FramePadding);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, COMPONENT_NOTE_BACKGROUND_COLOR);
    if(ImGui::BeginChild("##component_note",
                         ImVec2(0.0f, 0.0f),
                         ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_AutoResizeY))
    {
        const ImVec2 min = ImGui::GetCursorScreenPos();
        ImGui::RenderIconCentered(ImGui::GetWindowDrawList(),
                                  ImVec2(min.x + icon_width * 0.5f, min.y + ImGui::GetTextLineHeight() * 0.5f),
                                  ICON_MDI_INFORMATION_OUTLINE,
                                  COMPONENT_NOTE_ICON_COLOR);
        ImGui::SetCursorScreenPos(ImVec2(min.x + icon_width + icon_gap, min.y));
        ImGui::PushStyleColor(ImGuiCol_Text, imgui_style::get_muted_text_color_u32());
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(message.c_str());
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
}

/// A script's [ContextMenu] commands in its settings popup, after a separator. A command runs on @p targets that carry
/// the script.
void draw_script_command_items(rtti::context& ctx,
                               const std::vector<const script_commands::command*>& commands,
                               const std::vector<entt::handle>& targets)
{
    if(commands.empty())
    {
        return;
    }
    const auto refusal = script_commands::get_refusal(ctx);
    ImGui::Separator();
    for(const auto* cmd : commands)
    {
        ImGui::PushID(cmd->id.c_str());
        if(ImGui::MenuItemIcon(ICON_MDI_PLAY, cmd->label.c_str(), nullptr, refusal.empty()))
        {
            script_commands::queue_run(ctx, cmd->id, targets);
        }
        ImGui::SetItemTooltipEx("%s", script_commands::get_tooltip(*cmd, refusal).c_str());
        ImGui::PopID();
    }
}

/// The commands a script shows as buttons (ContextMenu's ShowAsButton), one a row at the end of its block.
void draw_script_command_buttons(rtti::context& ctx,
                                 const std::vector<const script_commands::command*>& commands,
                                 const std::vector<entt::handle>& targets)
{
    const auto shown = std::count_if(commands.begin(),
                                     commands.end(),
                                     [](const script_commands::command* cmd)
                                     {
                                         return cmd->show_as_button;
                                     });
    if(shown == 0)
    {
        return;
    }
    const auto refusal = script_commands::get_refusal(ctx);
    ImGui::Spacing();
    ImGui::BeginDisabled(ImGui::IsReadonly() || !refusal.empty());
    for(const auto* cmd : commands)
    {
        if(!cmd->show_as_button)
        {
            continue;
        }
        ImGui::PushID(cmd->id.c_str());
        if(ImGui::Button(cmd->label.c_str(), ImVec2(-1.0f, 0.0f)))
        {
            script_commands::queue_run(ctx, cmd->id, targets);
        }
        ImGui::SetItemTooltipEx("%s", script_commands::get_tooltip(*cmd, refusal).c_str());
        ImGui::PopID();
    }
    ImGui::EndDisabled();
}

/// Runs OnValidate of the script at @p index of the entity @p entity_proxy reads, after its values were written.
void validate_edited_script(const meta_any_proxy& entity_proxy, size_t index)
{
    entt::meta_any var;
    if(!entity_proxy.impl->getter(var) || !var)
    {
        return;
    }
    const auto entity = var.cast<entt::handle>();
    const auto* scripts = entity ? entity.try_get<script_component>() : nullptr;
    if(scripts == nullptr || index >= scripts->get_script_components().size())
    {
        return;
    }
    engine::context().get_cached<script_system>().validate_script(entity, scripts->get_script_components()[index]);
}

/// Puts the warnings of @p script's last OnValidate run on the rows of the members they name.
void add_script_field_notes(row_notes& notes, const script_component::script_object& script)
{
    if(!script.state)
    {
        return;
    }
    for(const auto& note : script.state->field_notes)
    {
        if(note.is_member)
        {
            notes.add(note.field, {true, note.message});
        }
    }
}

/// Draws the warnings of @p script's last OnValidate run that name no member of the script, which have no row.
void draw_script_memberless_notes(const script_component::script_object& script)
{
    if(!script.state)
    {
        return;
    }
    for(const auto& note : script.state->field_notes)
    {
        if(note.is_member)
        {
            continue;
        }
        const std::string text = std::string(ICON_MDI_ALERT) + " " + note.message;
        ImGui::PushStyleColor(ImGuiCol_Text, imgui_style::get_warning_color());
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
        ImGui::SetItemTooltipEx("OnValidate gave this warning to %s, which is not a public field or property of the "
                                "script.",
                                note.field.c_str());
    }
}

void draw_component_disable_notes(const std::vector<std::string>& notes)
{
    for(size_t index = 0; index < notes.size(); ++index)
    {
        ImGui::PushID(int(index));
        draw_component_disable_note(notes[index]);
        ImGui::PopID();
    }
    if(!notes.empty())
    {
        ImGui::Spacing();
    }
}

auto inspect_component(inspector_context& inspector_ctx, const std::string& name, const inspect_callbacks& callbacks)
    -> inspect_result
{
    inspect_result result{};

    bool opened = true;

    ImGui::PushID(name.c_str());

    auto popup_str = "COMPONENT_SETTING";

    bool open_popup = false;
    bool open = true;
    if(!callbacks.can_merge())
    {
        const component_header_state header = draw_component_header(inspector_ctx, name, callbacks.icon);
        open = header.is_open;
        open_popup = header.wants_settings;
    }

    if(open)
    {
        ImGui::PushStyleVar(ImGuiStyleVar_IndentSpacing, 8.0f);
        ImGui::TreePush(name.c_str());

        draw_component_disable_notes(callbacks.disable_notes);
        result |= callbacks.on_inspect();

        ImGui::TreePop();
        ImGui::PopStyleVar();
    }
    if(open_popup)
    {
        ImGui::OpenPopup(popup_str);
    }

    bool is_popup_open = ImGui::IsPopupOpen(popup_str);
    if(is_popup_open && ImGui::BeginPopup(popup_str))
    {
        {
            ImGui::ContextMenuStyleScope style_scope;

            if(callbacks.on_copy)
            {
                if(ImGui::MenuItemIcon(ICON_MDI_CONTENT_COPY, "Copy Component"))
                {
                    callbacks.on_copy();
                }
                const auto pasted = callbacks.find_pasted ? callbacks.find_pasted() : hpp::nullopt;
                if(ImGui::MenuItemIcon(ICON_MDI_CONTENT_PASTE, "Paste Component Values", nullptr, pasted.has_value()))
                {
                    callbacks.on_paste_values(*pasted);
                    result.changed = true;
                    result.edit_finished = true;
                }
                ImGui::SetItemTooltipEx("Gives this component the values of the one copied, which must be of the same type.");
            }
            if(callbacks.on_copy_all && ImGui::MenuItemIcon(ICON_MDI_CONTENT_COPY, "Copy All Components"))
            {
                callbacks.on_copy_all();
            }
            ImGui::SetItemTooltipEx("Copies every component of the entity. Add Component pastes them onto another one.");
            if(callbacks.on_draw_commands)
            {
                callbacks.on_draw_commands();
            }
            ImGui::Separator();

            bool removal_allowed = callbacks.can_remove();
            if(ImGui::MenuItemIcon(ICON_MDI_RESTORE, "Reset", nullptr, removal_allowed))
            {
                callbacks.on_reset();

                result.changed = true;
                result.edit_finished = true;
            }

            ImGui::Separator();
            if(ImGui::MenuItemIcon(ICON_MDI_DELETE, "Remove Component", nullptr, removal_allowed))
            {
                callbacks.on_remove();
                result.changed = true;
                result.edit_finished = true;
            }
        }
        ImGui::EndPopup();
    }

    ImGui::PopID();
    if(!opened)
    {
        callbacks.on_remove();
        result.changed = true;
        result.edit_finished = true;
    }

    return result;
}

struct component_menu_entry
{
    std::string name;
    std::string icon;
    /// Category path as shown to the user, e.g. "Rendering / Post Processing".
    std::string category;
    std::function<void()> on_pick;
};

/// One level of the "Add Component" menu: its sub-categories and the components listed at this level.
struct component_menu_node
{
    std::map<std::string, component_menu_node> children;
    std::vector<component_menu_entry> entries;
};

auto add_component_menu_entry(component_menu_node& root, const std::string& category, component_menu_entry entry)
    -> void
{
    component_menu_node* node = &root;
    entry.category.clear();
    for(const auto& segment : string_utils::tokenize(category, COMPONENT_MENU_CATEGORY_SEPARATOR))
    {
        node = &node->children[segment];
        entry.category += entry.category.empty() ? segment : " / " + segment;
    }
    node->entries.emplace_back(std::move(entry));
}

auto find_component_menu_node(const component_menu_node& root, const std::vector<std::string>& path)
    -> const component_menu_node*
{
    const component_menu_node* node = &root;
    for(const auto& segment : path)
    {
        auto it = node->children.find(segment);
        if(it == node->children.end())
        {
            return nullptr;
        }
        node = &it->second;
    }
    return node;
}

auto sort_component_menu_entries(component_menu_node& node) -> void
{
    std::sort(node.entries.begin(),
              node.entries.end(),
              [](const component_menu_entry& lhs, const component_menu_entry& rhs)
              {
                  return lhs.name < rhs.name;
              });
    for(auto& [name, child] : node.children)
    {
        sort_component_menu_entries(child);
    }
}

/// The entities an edit made in the Inspector reaches: every selected one while several are.
auto get_edit_targets(entt::handle shown) -> std::vector<entt::handle>
{
    return multi_edit::get_targets(shown);
}

/// One action per target, made by @p make (null for a target it skips), as one undo step named @p name.
template<typename Make>
void do_for_targets(rtti::context& ctx, const std::string& name, const std::vector<entt::handle>& targets, Make&& make)
{
    auto edits = std::make_shared<composite_action_t>();
    for(const auto& target : targets)
    {
        if(auto action = make(target))
        {
            edits->add_sub_action(action);
        }
    }
    if(!edits->sub_actions.empty())
    {
        ctx.get_cached<editing_manager>().do_action(name, edits);
    }
}

/// Removes the script of @p identity from each of @p targets, as one undo step.
void remove_scripts(rtti::context& ctx, const std::vector<entt::handle>& targets, const script_identity& identity)
{
    do_for_targets(ctx,
                   "Remove " + identity.type_name,
                   targets,
                   [&](entt::handle target) -> std::shared_ptr<editing_action_t>
                   {
                       const auto script = find_script(target, identity);
                       if(!script.pinned)
                       {
                           return nullptr;
                       }
                       const auto index = find_script_index(target.get<script_component>(), script.slot);
                       return std::make_shared<entity_remove_script_component_action_t>(target,
                                                                                        identity.type_name,
                                                                                        static_cast<int>(index));
                   });
}

/// Puts the script of @p identity on each of @p targets back to its defaults, as one undo step.
void reset_scripts(rtti::context& ctx, const std::vector<entt::handle>& targets, const script_identity& identity)
{
    do_for_targets(ctx,
                   "Reset " + identity.type_name,
                   targets,
                   [&](entt::handle target) -> std::shared_ptr<editing_action_t>
                   {
                       const auto script = find_script(target, identity);
                       return script.pinned ? std::make_shared<entity_reset_script_component_action_t>(target, script.slot)
                                            : nullptr;
                   });
}

/// The note under the list of a selection of several entities: what it leaves out.
void draw_hidden_components_note(int hidden_components)
{
    if(hidden_components <= 0)
    {
        return;
    }
    draw_component_disable_note(hidden_components == 1
                                    ? std::string("1 component is not on every selected entity, so it is not shown.")
                                    : fmt::format("{} components are not on every selected entity, so they are not shown.",
                                                  hidden_components));
}

/// "Paste Light as New" (or "Paste 3 Components as New") when the clipboard holds components.
auto draw_paste_as_new_item(rtti::context& ctx, const std::vector<entt::handle>& targets) -> inspect_result
{
    inspect_result result{};
    const auto items = component_clipboard::clipboard_components();
    if(items.empty())
    {
        return result;
    }
    const auto label = items.size() == 1 ? fmt::format("Paste {} as New", items.front().name)
                                         : fmt::format("Paste {} Components as New", items.size());
    if(ImGui::MenuItemIcon(ICON_MDI_CONTENT_PASTE, label.c_str()))
    {
        component_clipboard::paste_as_new(ctx, targets, items);
        result.changed = true;
        result.edit_finished = true;
        ImGui::CloseCurrentPopup();
    }
    ImGui::SetItemTooltipEx("Adds the copied components with their values. A component the entity has already is left "
                            "as it is.");
    ImGui::Separator();
    return result;
}

auto build_component_menu(rtti::context& ctx, entt::handle& data, inspect_result& result) -> component_menu_node
{
    component_menu_node root;
    const auto& scr = ctx.get_cached<script_system>();
    for(const auto& type : scr.get_all_scriptable_components())
    {
        component_menu_entry entry;
        entry.name = type.get_fullname();
        entry.icon = ICON_MDI_LANGUAGE_CSHARP;
        entry.on_pick = [&ctx, &data, &result, name = entry.name]()
        {
            do_for_targets(ctx,
                           "Add " + name,
                           get_edit_targets(data),
                           [&](entt::handle target) -> std::shared_ptr<editing_action_t>
                           {
                               return std::make_shared<entity_add_script_component_action_t>(target, name);
                           });
            result.changed |= true;
            result.edit_finished |= true;
        };
        add_component_menu_entry(root, SCRIPT_COMPONENT_MENU_CATEGORY, std::move(entry));
    }
    hpp::for_each_tuple_type<offered_components>(
        [&](auto index)
        {
            using ctype = std::tuple_element_t<decltype(index)::value, offered_components>;
            const auto type = entt::resolve<ctype>();
            component_menu_entry entry;
            entry.name = entt::get_pretty_name(type);
            entry.icon = get_component_icon<ctype>();
            entry.on_pick = [&ctx, &data, &result, type]()
            {
                const auto targets = get_edit_targets(data);
                auto& em = ctx.get_cached<editing_manager>();
                if(targets.size() > 1)
                {
                    // Added where it is missing; an entity that has it keeps it as it is.
                    do_for_targets(ctx,
                                   "Add " + entt::get_pretty_name(type),
                                   targets,
                                   [&](entt::handle target) -> std::shared_ptr<editing_action_t>
                                   {
                                       return target.all_of<ctype>() ? nullptr : std::make_shared<entity_add_component_action_t>(target, type);
                                   });
                }
                else
                {
                    if(data.all_of<ctype>())
                    {
                        em.do_action<entity_remove_component_action_t>({}, data, type);
                    }
                    em.do_action<entity_add_component_action_t>({}, data, type);
                }
                result.changed |= true;
                result.edit_finished |= true;
            };
            const auto category = entt::get_attribute_as<std::string>(type, COMPONENT_MENU_CATEGORY_ATTRIBUTE);
            add_component_menu_entry(root, category, std::move(entry));
        });
    sort_component_menu_entries(root);
    return root;
}

auto get_component_menu_muted_color() -> ImU32
{
    ImVec4 color = ImGui::GetStyleColorVec4(ImGuiCol_Text);
    color.w *= COMPONENT_MENU_MUTED_ALPHA;
    return ImGui::GetColorU32(color);
}

struct component_menu_row
{
    std::string id;
    std::string icon;
    ImU32 icon_color = 0;
    std::string label;
    /// Right-aligned muted text: a chevron for categories, the category path for search hits.
    std::string trailing;
    ImGui::Font::Enum font = ImGui::Font::Regular;
};

/// Draws one full-width row: a fixed icon column, the label, and optional trailing text, with a rounded hover highlight.
auto draw_component_menu_row(const component_menu_row& row) -> bool
{
    const auto& style = ImGui::GetStyle();
    const float font_size = ImGui::GetFontSize();
    const float row_height = font_size + COMPONENT_MENU_ROW_PADDING_EM * font_size * 2.0f;
    const float icon_column = COMPONENT_MENU_ICON_COLUMN_EM * font_size;
    // The selectable supplies the item, hover and click; its flat highlight is hidden in favor of a rounded one.
    ImGui::PushStyleColor(ImGuiCol_Header, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, IM_COL32(0, 0, 0, 0));
    const bool clicked = ImGui::Selectable(("##" + row.id).c_str(),
                                           false,
                                           ImGuiSelectableFlags_NoPadWithHalfSpacing,
                                           ImVec2(0.0f, row_height));
    ImGui::PopStyleColor(3);
    const ImVec2 row_min = ImGui::GetItemRectMin();
    const ImVec2 row_max = ImGui::GetItemRectMax();
    auto* draw_list = ImGui::GetWindowDrawList();
    if(ImGui::IsItemHovered() || ImGui::IsItemActive())
    {
        const ImGuiCol highlight = ImGui::IsItemActive() ? ImGuiCol_HeaderActive : ImGuiCol_HeaderHovered;
        draw_list->AddRectFilled(row_min, row_max, ImGui::GetColorU32(highlight), COMPONENT_MENU_ROUNDING);
    }
    const float text_y = row_min.y + (row_height - font_size) * 0.5f;
    const float content_min_x = row_min.x + style.FramePadding.x;
    const float content_max_x = row_max.x - style.FramePadding.x;
    if(!row.icon.empty())
    {
        const float icon_width = ImGui::CalcTextSize(row.icon.c_str()).x;
        const ImVec2 icon_pos(content_min_x + (icon_column - icon_width) * 0.5f, text_y);
        draw_list->AddText(icon_pos, row.icon_color, row.icon.c_str());
    }
    ImGui::PushFont(row.font);
    draw_list->AddText(ImVec2(content_min_x + icon_column, text_y), ImGui::GetColorU32(ImGuiCol_Text), row.label.c_str());
    ImGui::PopFont();
    if(!row.trailing.empty())
    {
        const float trailing_width = ImGui::CalcTextSize(row.trailing.c_str()).x;
        const ImVec2 trailing_pos(content_max_x - trailing_width, text_y);
        draw_list->AddText(trailing_pos, get_component_menu_muted_color(), row.trailing.c_str());
    }
    return clicked;
}

auto draw_component_menu_separator() -> void
{
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
}

auto draw_component_menu_empty(const char* message) -> void
{
    const float avail_x = ImGui::GetContentRegionAvail().x;
    const float text_width = ImGui::CalcTextSize(message).x;
    ImGui::Spacing();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail_x - text_width) * 0.5f);
    ImGui::TextDisabled("%s", message);
}

auto draw_component_menu_search_field(ImGuiTextFilter& filter) -> void
{
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, COMPONENT_MENU_ROUNDING);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        ImVec2(COMPONENT_MENU_SEARCH_PADDING_X, COMPONENT_MENU_SEARCH_PADDING_Y));
    ImGui::DrawFilterWithHint(filter, ICON_MDI_MAGNIFY " Search components...", ImGui::GetContentRegionAvail().x);
    ImGui::DrawItemActivityOutline();
    ImGui::PopStyleVar(2);
}

auto draw_component_menu_entry(const component_menu_entry& entry, bool show_category) -> inspect_result
{
    inspect_result result{};
    component_menu_row row;
    row.id = entry.category + "/" + entry.name;
    row.icon = entry.icon;
    row.icon_color = ImGui::GetColorU32(ImGuiCol_Text);
    row.label = entry.name;
    if(show_category)
    {
        row.trailing = entry.category;
    }
    if(draw_component_menu_row(row))
    {
        entry.on_pick();
        result.changed = true;
        result.edit_finished = true;
        ImGui::CloseCurrentPopup();
    }
    return result;
}

auto draw_component_menu_category(const std::string& name) -> bool
{
    component_menu_row row;
    row.id = "category/" + name;
    row.icon = ICON_MDI_FOLDER_OUTLINE;
    row.icon_color = get_component_menu_muted_color();
    row.label = name;
    row.trailing = ICON_MDI_CHEVRON_RIGHT;
    return draw_component_menu_row(row);
}

auto draw_component_menu_back(const std::string& name) -> bool
{
    component_menu_row row;
    row.id = "back";
    row.icon = ICON_MDI_CHEVRON_LEFT;
    row.icon_color = get_component_menu_muted_color();
    row.label = name;
    row.font = ImGui::Font::SemiBold;
    return draw_component_menu_row(row);
}

/// Draws one menu level: a back row when inside a category, then sub-categories, then components.
auto draw_component_menu_level(const component_menu_node& node, std::vector<std::string>& path) -> inspect_result
{
    inspect_result result{};
    if(!path.empty())
    {
        if(draw_component_menu_back(path.back()))
        {
            path.pop_back();
        }
        draw_component_menu_separator();
    }
    for(const auto& [name, child] : node.children)
    {
        if(draw_component_menu_category(name))
        {
            path.push_back(name);
        }
    }
    if(!node.children.empty() && !node.entries.empty())
    {
        draw_component_menu_separator();
    }
    for(const auto& entry : node.entries)
    {
        result |= draw_component_menu_entry(entry, false);
    }
    return result;
}

auto count_component_menu_matches(const ImGuiTextFilter& filter, const component_menu_node& node) -> size_t
{
    size_t count = std::count_if(node.entries.begin(),
                                 node.entries.end(),
                                 [&filter](const component_menu_entry& entry)
                                 {
                                     return filter.PassFilter(entry.name.c_str());
                                 });
    for(const auto& [name, child] : node.children)
    {
        count += count_component_menu_matches(filter, child);
    }
    return count;
}

/// Flat list of every component whose name passes the filter, regardless of the opened category.
auto draw_component_menu_search(const ImGuiTextFilter& filter, const component_menu_node& node) -> inspect_result
{
    inspect_result result{};
    for(const auto& entry : node.entries)
    {
        if(filter.PassFilter(entry.name.c_str()))
        {
            result |= draw_component_menu_entry(entry, true);
        }
    }
    for(const auto& [name, child] : node.children)
    {
        result |= draw_component_menu_search(filter, child);
    }
    return result;
}

auto get_entity_pretty_name(entt::handle entity) -> const std::string&
{
    if(!entity)
    {
        static const std::string empty = "None (Entity)";
        return empty;
    }
    auto& tag = entity.get_or_emplace<tag_component>();
    return tag.name;
}

auto process_drag_drop_target(rtti::context& ctx, entt::handle& obj) -> bool
{
    if(ImGui::IsDragDropPossibleTargetForType("entity"))
    {
        ImGui::SetItemFocusFrame(ImGui::GetColorU32(ImVec4(1.0f, 1.0f, 0.0f, 1.0f)));
    }

    bool result = false;

    if(ImGui::BeginDragDropTarget())
    {
        if(ImGui::IsDragDropPayloadBeingAccepted())
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        else
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_NotAllowed);
        }

        {
            auto payload = ImGui::AcceptDragDropPayload("entity");
            if(payload != nullptr)
            {
                entt::handle dropped{};
                std::memcpy(&dropped, payload->Data, size_t(payload->DataSize));
                if(dropped)
                {
                    obj = dropped;
                    result = true;
                }
            }
        }

        ImGui::EndDragDropTarget();
    }

    return result;
}

/// Scriptable component types defined in a script source file: those script_system places in the
/// file, else those named after the file stem (the new-script template convention).
auto find_script_component_types(const script_system& scr, const fs::path& source_path) -> std::vector<dotnet::type>
{
    std::vector<dotnet::type> by_source;
    std::vector<dotnet::type> by_name;
    const std::string stem = source_path.stem().string();
    for(const auto& type : scr.get_all_scriptable_components())
    {
        const fs::path type_source = scr.get_script_source_file(type);
        fs::error_code ec;
        if(!type_source.empty() && fs::equivalent(type_source, source_path, ec))
        {
            by_source.push_back(type);
        }
        else if(type.get_name() == stem)
        {
            by_name.push_back(type);
        }
    }
    return by_source.empty() ? by_name : by_source;
}

/// Attaches every script component type defined in the dropped source file, as the "Add Component" menu would.
auto add_script_components_from_source(rtti::context& ctx,
                                       entt::handle& data,
                                       const fs::path& source_path,
                                       inspect_result& result) -> void
{
    const auto& scr = ctx.get_cached<script_system>();
    const auto types = find_script_component_types(scr, source_path);
    if(types.empty())
    {
        APPLOG_WARNING("No compiled script component was found for '{}'. Check that it derives from "
                       "ScriptComponent and that the scripts compiled without errors.",
                       source_path.generic_string());
        return;
    }
    auto& em = ctx.get_cached<editing_manager>();
    for(const auto& type : types)
    {
        em.do_action<entity_add_script_component_action_t>({}, data, type.get_fullname());
    }
    result.changed |= true;
    result.edit_finished |= true;
}

auto is_script_drag_active() -> bool
{
    const auto& formats = ex::get_suported_formats<script>();
    return std::any_of(formats.begin(),
                       formats.end(),
                       [](const std::string& format)
                       {
                           return ImGui::IsDragDropPossibleTargetForType(format.c_str());
                       });
}

/// Makes the last item a drop target for script files dragged from the content browser.
/// The highlight sits just outside the item: a frame on its edge would be hidden beneath an opaque child window.
auto process_script_drop_target(rtti::context& ctx, entt::handle& data, inspect_result& result) -> void
{
    const bool is_script_drag = is_script_drag_active();
    if(is_script_drag)
    {
        ImRect frame(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
        frame.Expand(SCRIPT_DROP_FRAME_THICKNESS * 0.5f);
        ImGui::GetWindowDrawList()->AddRect(frame.Min,
                                            frame.Max,
                                            ImGui::GetColorU32(DRAG_DROP_TARGET_COLOR),
                                            ImGui::GetStyle().FrameRounding,
                                            0,
                                            SCRIPT_DROP_FRAME_THICKNESS);
    }
    if(!ImGui::BeginDragDropTarget())
    {
        return;
    }
    if(is_script_drag)
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    for(const auto& format : ex::get_suported_formats<script>())
    {
        const auto* payload = ImGui::AcceptDragDropPayload(format.c_str());
        if(payload == nullptr)
        {
            continue;
        }
        const std::string absolute_path(reinterpret_cast<const char*>(payload->Data), std::size_t(payload->DataSize));
        add_script_components_from_source(ctx, data, fs::path(absolute_path), result);
    }
    ImGui::EndDragDropTarget();
}

auto render_entity_header(rtti::context& ctx, entt::handle data, prefab_override_context& override_ctx) -> inspect_result
{
    inspect_result result{};
    
    if(!data)
    {
        return result;
    }

    auto tag_comp = data.try_get<tag_component>();
    auto trans_comp = data.try_get<transform_component>();
    
    if(!tag_comp)
    {
        return result;
    }

    // Create a table for proper alignment
    if(ImGui::BeginTable("EntityHeader", 3, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoClip))
    {
        ImGui::TableSetupColumn("Active", ImGuiTableColumnFlags_WidthFixed, 20.0f);
        ImGui::TableSetupColumn("Icon", ImGuiTableColumnFlags_WidthFixed, 22.0f);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
        
        ImGui::TableNextRow();
        
        // Active checkbox column
        ImGui::TableSetColumnIndex(0);
        if(trans_comp)
        {
            bool is_active = trans_comp->is_active();
            
            // Track component type for prefab override context
            auto type = entt::resolve<transform_component>();
            auto name = entt::get_name(type);
            auto pretty_name = entt::get_pretty_name(type);
            auto prop = type.data("active"_hs);
            auto prop_name = entt::get_name(prop);
            auto prop_pretty_name = entt::get_pretty_name(prop);

            override_ctx.set_component_type(name, pretty_name);
            override_ctx.push_segment(prop_name, prop_pretty_name);

            bool old_active = is_active;
            if(ImGui::Checkbox("##active", &is_active))
            {
                result.changed = true;
                result.edit_finished = true;

                do_for_targets(ctx,
                               is_active ? "Activate" : "Deactivate",
                               get_edit_targets(data),
                               [&](entt::handle target) -> std::shared_ptr<editing_action_t>
                               {
                                   const auto* transform = target.try_get<transform_component>();
                                   if(transform == nullptr)
                                   {
                                       return nullptr;
                                   }
                                   const bool was_active = target == data ? old_active : transform->is_active();
                                   return std::make_shared<entity_set_active_action_t>(target, was_active, is_active);
                               });
            }
            
            override_ctx.pop_segment();
        }
        
        auto col = entity_panel::get_entity_display_color(data);
        ImGui::PushStyleColor(ImGuiCol_Text, col);
        // Icon column
        ImGui::TableSetColumnIndex(1);
        ImGui::AlignTextToFramePadding();
        {
            auto icon = entity_panel::get_entity_icon(data);

            ImGui::Text("%s", icon.c_str());
        }
        // Name field column
        ImGui::TableSetColumnIndex(2);
        {
            auto type = entt::resolve<tag_component>();
            auto type_name = entt::get_name(type);
            auto pretty_name = entt::get_pretty_name(type);
            auto prop = type.data("name"_hs);
            auto prop_name = entt::get_name(prop);
            auto prop_pretty_name = entt::get_pretty_name(prop);
            
            override_ctx.set_component_type(type_name, pretty_name);
            override_ctx.push_segment(prop_name, prop_pretty_name);
                        
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
            ImGui::SetNextItemWidth(-1.0f);
            
            auto old_name = tag_comp->name;
            if(ImGui::InputTextString("##name", tag_comp->name))
            {
                result.changed = true;
                result.edit_finished = true;

                do_for_targets(ctx,
                               "Rename",
                               get_edit_targets(data),
                               [&](entt::handle target) -> std::shared_ptr<editing_action_t>
                               {
                                   const auto* tag = target.try_get<tag_component>();
                                   if(tag == nullptr)
                                   {
                                       return nullptr;
                                   }
                                   const auto& was = target == data ? old_name : tag->name;
                                   return std::make_shared<entity_set_name_action_t>(target, was, tag_comp->name);
                               });
            }
            
            ImGui::PopStyleVar();
            override_ctx.pop_segment();
        }
        ImGui::PopStyleColor();

        ImGui::EndTable();
    }
    
    // Tag field using traditional property_layout approach
    {
        auto type = entt::resolve<tag_component>();
        auto type_name = entt::get_name(type);
        auto pretty_name = entt::get_pretty_name(type);

        auto prop = type.data("tag"_hs);
        auto prop_name = entt::get_name(prop);
        auto prop_pretty_name = entt::get_pretty_name(prop);
        
        override_ctx.set_component_type(type_name, pretty_name);
        override_ctx.push_segment(prop_name, prop_pretty_name);

        property_layout layout(prop, tag_comp, true);

        var_info info;
        info.is_property = true;
        info.read_only = false;

        auto old_tag = tag_comp->tag;

        auto v_var = entt::forward_as_meta(tag_comp->tag);
        auto var_result = ::unravel::inspect_var(ctx, v_var, make_proxy(v_var), info);

        if(var_result.changed)
        {
            do_for_targets(ctx,
                           "Set Tag",
                           get_edit_targets(data),
                           [&](entt::handle target) -> std::shared_ptr<editing_action_t>
                           {
                               const auto* tag = target.try_get<tag_component>();
                               if(tag == nullptr)
                               {
                                   return nullptr;
                               }
                               const auto& was = target == data ? old_tag : tag->tag;
                               return std::make_shared<entity_set_tag_action_t>(target, was, tag_comp->tag);
                           });

        }

        result |= var_result;

        override_ctx.pop_segment();
    }
    
    return result;
}

/// The messages the components on an entity put on one another, keyed by the entt type hash of the
/// component each message belongs to.
using component_disable_notes = std::map<entt::id_type, std::vector<std::string>>;

/// One component taking over from another on the inspected entity: both ends, and what to say on
/// the end that stops having an effect.
struct component_disable_edge
{
    entt::id_type source{};
    entt::id_type target{};
    std::string message;
};

/// Why a component does not get the feature it asks for, from the settings the editor runs with (a profile's while one
/// is previewed) or else from the Allowed Features of @p camera, the one it is an effect of (null for none); empty when
/// both let it work.
auto get_limit_note(rtti::context& ctx, const camera_component* camera, audit::limited_feature feature) -> std::string
{
    if(!audit::is_feature_allowed(ctx.get<settings>().graphics.limits, feature))
    {
        const auto effect = audit::get_feature_off_effect(feature, false);
        const auto& profile = ctx.get_cached<project_manager>().get_preview_profile();
        return profile.empty() ? fmt::format("This component {}.", effect)
                               : fmt::format("With the settings of the {} profile, this component {}.", profile, effect);
    }
    if(camera != nullptr && camera->get_limits_features() &&
       !audit::is_feature_allowed(camera->get_feature_limits(), feature))
    {
        return fmt::format("This component {}.", audit::get_feature_off_effect(feature, false, "Camera > Allowed Features"));
    }
    return {};
}

/// Why each component of @p data that asks for a rendering feature does not get it: the device does not run it, or the
/// settings or the camera do not allow it.
auto collect_feature_off_notes(rtti::context& ctx, entt::handle data) -> component_disable_notes
{
    component_disable_notes notes;
    hpp::for_each_tuple_type<all_inspectable_components>(
        [&](auto index)
        {
            using ctype = std::tuple_element_t<decltype(index)::value, all_inspectable_components>;
            if(data.all_of<ctype>())
            {
                auto note = get_component_device_note(entt::resolve<ctype>());
                if(!note.empty())
                {
                    notes[entt::type_id<ctype>().hash()].push_back(std::move(note));
                }
            }
        });
    const auto* camera = data.try_get<camera_component>();
    for_each_limited_component(
        [&]<typename Component>(const limited_component<Component>& limited)
        {
            const auto* component = data.try_get<Component>();
            if(component != nullptr && limited.asks_for_feature(*component))
            {
                auto note = get_limit_note(ctx, limited.is_camera_effect ? camera : nullptr, limited.feature);
                if(!note.empty())
                {
                    notes[entt::type_id<Component>().hash()].push_back(std::move(note));
                }
            }
        });
    return notes;
}

/// Every rule that holds on the entity right now, read from the meta of the components it carries. A component that
/// does not get its feature (@p feature_off_notes) takes nothing over.
auto collect_disable_edges(entt::handle data, const component_disable_notes& feature_off_notes)
    -> std::vector<component_disable_edge>
{
    std::vector<component_disable_edge> edges;
    hpp::for_each_tuple_type<all_inspectable_components>(
        [&](auto index)
        {
            using ctype = std::tuple_element_t<decltype(index)::value, all_inspectable_components>;
            auto* component = data.try_get<ctype>();
            if(component == nullptr)
            {
                return;
            }
            const auto& rules = get_component_disable_rules(entt::resolve<ctype>());
            const auto source_type = entt::type_id<ctype>().hash();
            if(feature_off_notes.count(source_type) != 0)
            {
                return;
            }
            const auto source = entt::forward_as_meta(*component);
            for(const auto& rule : rules)
            {
                if(is_component_disable_rule_active(rule, source))
                {
                    edges.push_back({source_type, rule.disabled_type, rule.message});
                }
            }
        });
    return edges;
}

/**
 * @brief Answers which components a set of rules leaves without an effect.
 *
 * Only a component that runs takes anything over, so a chain - C takes over from B, B from A -
 * leaves A with C's message alone: B is not running to take anything over. Memoized over the whole
 * set; a declaration cycle resolves as "runs" for the component the walk re-enters, so a bad pair
 * of declarations cannot hang the inspector.
 */
class component_disable_resolver
{
public:
    explicit component_disable_resolver(const std::vector<component_disable_edge>& edges) : edges_(edges)
    {
    }

    auto is_disabled(entt::id_type type) -> bool
    {
        const auto [it, is_new] = states_.emplace(type, state::walking);
        if(!is_new)
        {
            return it->second == state::disabled;
        }
        bool disabled = false;
        for(const auto& edge : edges_)
        {
            if(edge.target == type && !is_disabled(edge.source))
            {
                disabled = true;
                break;
            }
        }
        states_[type] = disabled ? state::disabled : state::runs;
        return disabled;
    }

private:
    /// walking marks a component the walk is still resolving, and reads back as "runs".
    enum class state
    {
        walking,
        runs,
        disabled
    };

    const std::vector<component_disable_edge>& edges_;
    std::map<entt::id_type, state> states_;
};

/// Reads every component on the entity for the components it takes over from, so the component
/// drawn first already knows what a component further down the list does to it. A component that
/// does not get its feature says so first.
auto collect_disable_notes(rtti::context& ctx, entt::handle data) -> component_disable_notes
{
    auto notes = collect_feature_off_notes(ctx, data);
    const auto edges = collect_disable_edges(data, notes);
    component_disable_resolver resolver(edges);
    for(const auto& edge : edges)
    {
        if(!resolver.is_disabled(edge.source))
        {
            notes[edge.target].push_back(edge.message);
        }
    }
    return notes;
}

/// The notes collected for one component type, or nothing when it has none.
auto find_disable_notes(const component_disable_notes& notes, entt::id_type type_hash) -> std::vector<std::string>
{
    const auto it = notes.find(type_hash);
    return it != notes.end() ? it->second : std::vector<std::string>{};
}

/// Says why the component list is empty when the inspector's filter left every component out.
void draw_filter_empty_note(const inspector_filter& filter)
{
    const char* note = "No property matches the search.";
    if(filter.only_overridden)
    {
        note = filter.text.empty() ? "Nothing on this entity is overridden." : "No overridden property matches the search.";
    }
    ImGui::TextDisabled("%s", note);
}

} // namespace

auto get_component_icon(const entt::meta_type& type) -> std::string
{
    std::string icon;
    hpp::for_each_tuple_type<all_inspectable_components>(
        [&](auto index)
        {
            using ctype = std::tuple_element_t<decltype(index)::value, all_inspectable_components>;
            if(icon.empty() && entt::resolve<ctype>() == type)
            {
                icon = get_component_icon<ctype>();
            }
        });
    return icon;
}

auto inspector_entity::inspect_as_property(rtti::context& ctx, entt::handle& data) -> inspect_result
{
    auto name = get_entity_pretty_name(data);

    inspect_result result;

    if(ImGui::Button(ICON_MDI_DELETE, ImVec2(0.0f, ImGui::GetFrameHeight())))
    {
        if(data)
        {
            data = {};
            result.changed = true;
            result.edit_finished = true;
        }
    }

    ImGui::SameLine();
    auto id = fmt::format("{} {}", ICON_MDI_CUBE, name);
    if(ImGui::Button(id.c_str(), ImVec2(ImGui::GetContentRegionAvail().x, ImGui::GetFrameHeight())))
    {
        auto& em = ctx.get_cached<editing_manager>();

        em.focus(data);
    }

    ImGui::SetItemTooltipEx("%s", id.c_str());

    bool drag_dropped = process_drag_drop_target(ctx, data);
    result.changed |= drag_dropped;
    result.edit_finished |= drag_dropped;

    return result;
}

auto inspector_entity::inspect(rtti::context& ctx,
                               entt::meta_any& var,
                               const meta_any_proxy& var_proxy,
                               const var_info& info,
                               const entt::meta_custom& custom) -> inspect_result
{
    inspect_result result{};
    auto data = var.cast<entt::handle>();

    // An Entity field inside the inspected entity's components comes through here as well: it
    // puts back the registry it found, so the fields after it still resolve their entities.
    auto& registry_ctx = ctx.get_cached<inspector_context>();
    entt::registry* previous_registry = registry_ctx.inspected_registry;
    if(data)
    {
        registry_ctx.inspected_registry = data.registry();
    }

    auto cleanup = hpp::finally([&]()
    {
        registry_ctx.inspected_registry = previous_registry;
    });

    if(info.is_property)
    {
        result = inspect_as_property(ctx, data);
    }
    else
    {
        if(!data)
        {
            return result;
        }

        auto& override_ctx = ctx.get_cached<prefab_override_context>();
        auto& inspector_ctx = ctx.get_cached<inspector_context>();

        // Render the entity header (active checkbox, icon, name, tag)
        result |= render_entity_header(ctx, data, override_ctx);
        
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();


        // Keep "Add Component" pinned below the scrollable component list.
        const ImGuiStyle& style = ImGui::GetStyle();
        const float add_component_footer_height =
            style.ItemSpacing.y * 4.0f + style.WindowPadding.y + ImGui::GetFrameHeightWithSpacing();
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, style.WindowRounding);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, style.WindowPadding);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyleColorVec4(ImGuiCol_WindowBg));
        ImGui::BeginChild("ENTITY_COMPONENTS",
                          ImVec2(0.0f, -add_component_footer_height),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor();

        if(is_debug_view())
        {
            ImGui::PushStyleVar(ImGuiStyleVar_IndentSpacing, 8.0f);
            ImGui::TreePush("Entity");
            {
                property_layout layout("Entity");
                const auto ent = data.entity();
                const auto idx = entt::to_entity(ent);
                const auto ver = entt::to_version(ent);
                const auto id = entt::to_integral(ent);
    
                //ImGui::SetItemTooltipEx("Id: %d\nIndex: %d\nVersion: %d", id, idx, ver);
                ImGui::Text("Id: %u, Index: %u, Version: %u", id, idx, ver);
            }
            
            ImGui::TreePop();
            ImGui::PopStyleVar();
        }

        const auto disable_notes = collect_disable_notes(ctx, data);
        int shown_components = 0;
        int hidden_components = 0;

        hpp::for_each_tuple_type<all_inspectable_components>(
            [&](auto index)
            {
                using ctype = std::tuple_element_t<decltype(index)::value, all_inspectable_components>;
                auto component = data.try_get<ctype>();

                if(!component)
                {
                    return;
                }
                
                // Skip tag_component as it's handled in the entity header
                if constexpr(std::is_same_v<ctype, tag_component>)
                {
                    return;
                }

                auto type = entt::resolve<ctype>();
                auto name = entt::get_name(type);
                auto pretty_name = entt::get_pretty_name(type);
                if(!multi_edit::all_have(type))
                {
                    ++hidden_components;
                    return;
                }

                // Track component type for prefab override context
                override_ctx.set_component_type(std::string(name), pretty_name);


                inspect_callbacks callbacks;

                callbacks.on_inspect = [&]() -> inspect_result
                {
                    
                    if constexpr(std::is_base_of<owned_component, ctype>::value)
                    {
                        if(is_debug_view())
                        {
                            property_layout layout("Owner");
                            ImGui::Text("%u", uint32_t(component->get_owner().entity()));
                        }
                    }

                    meta_any_proxy comp_var_proxy;
                    comp_var_proxy.impl->parent = var_proxy.impl;
                    comp_var_proxy.impl->type_name = entt::get_pretty_name(type);
                    comp_var_proxy.impl->name = [&]()
                    {
                        const auto& name = var_proxy.impl->name;
                        if(name.empty())
                        {
                            return pretty_name;
                        }
                        return fmt::format("{}/{}", name, pretty_name);
                    }();
                    comp_var_proxy.impl->getter = [parent_proxy = var_proxy](entt::meta_any& result)
                    {
                        entt::meta_any var;
                        if(parent_proxy.impl->getter(var) && var)
                        {
                            auto data = var.cast<entt::handle>();
                            if(data)
                            {
                                auto component = data.try_get<ctype>();
                                if(component)
                                {
                                    result = entt::forward_as_meta(*component);
                                    return true;
                                }
                            }
                        }
                        return false;
                    };
                    comp_var_proxy.impl->setter = [parent_proxy = var_proxy](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
                    {
                        return parent_proxy.impl->setter(parent_proxy, value, execution_count);
                    };
                    // entt::meta_any comp_var;
                    // call_var_getter(comp_var, comp_var_getter);
                    auto comp_var = entt::forward_as_meta(*component);

                    var_info comp_info;
                    comp_info.is_copyable = false;
                    // Edits of its rows reach every selected entity. An id is each entity's own and differs between
                    // any two: its rows are neither edited nor marked.
                    const multi_edit::edit_scope edited_component(
                        std::is_same_v<ctype, id_component> ? entt::meta_type{} : type);
                    return ::unravel::inspect_var(ctx, comp_var, comp_var_proxy, comp_info);
                    
                };

                callbacks.on_reset = [&]()
                {
                    do_for_targets(ctx,
                                   "Reset " + pretty_name,
                                   get_edit_targets(data),
                                   [&](entt::handle target) -> std::shared_ptr<editing_action_t>
                                   {
                                       return target.all_of<ctype>() ? std::make_shared<entity_reset_component_action_t>(target, type)
                                                                     : nullptr;
                                   });
                };

                callbacks.on_remove = [&]()
                {
                    do_for_targets(ctx,
                                   "Remove " + pretty_name,
                                   get_edit_targets(data),
                                   [&](entt::handle target) -> std::shared_ptr<editing_action_t>
                                   {
                                       return target.all_of<ctype>() ? std::make_shared<entity_remove_component_action_t>(target, type)
                                                                     : nullptr;
                                   });
                    
                };

                if(component_clipboard::is_copyable(type))
                {
                    callbacks.on_copy = [&]()
                    {
                        component_clipboard::set_clipboard(component_clipboard::copy_component(data, type));
                    };
                    callbacks.find_pasted = [&]()
                    {
                        return component_clipboard::find_clipboard_component(type);
                    };
                    callbacks.on_paste_values = [&](const component_clipboard::copied_component& item)
                    {
                        component_clipboard::paste_values(ctx, get_edit_targets(data), item);
                    };
                }
                callbacks.on_copy_all = [&]()
                {
                    component_clipboard::set_clipboard(component_clipboard::copy_all_components(data));
                };

                callbacks.can_remove = []()
                {
                    // prefab_component is deliberately not removable here: removing it is the
                    // unpack - the on_destroy hook strips prefab ids down the subtree - and the
                    // remove-component undo restores only the component, not those ids, so the
                    // next sync rebuilds the whole instance. Unlinking goes through the
                    // hierarchy's "Unlink from Prefab", which is what it is for.
                    return !std::is_same<ctype, id_component>::value && !std::is_same<ctype, tag_component>::value &&
                           !std::is_same<ctype, transform_component>::value && !std::is_same<ctype, prefab_id_component>::value &&
                           !std::is_same<ctype, prefab_component>::value &&
                           !std::is_same<ctype, layer_component>::value && !std::is_same<ctype, bone_component>::value &&
                           !std::is_same<ctype, submesh_component>::value;
                };

                callbacks.can_merge = []()
                {
                    return std::is_same<ctype, id_component>::value || std::is_same<ctype, tag_component>::value;
                };

                
                callbacks.icon = get_component_icon<ctype>();
                callbacks.disable_notes = find_disable_notes(disable_notes, entt::type_id<ctype>().hash());

                // The inspector's filter: a component without a match is left out; one whose name matched shows
                // whole.
                const filter_match match =
                    match_component_filter(ctx, entt::forward_as_meta(*component), pretty_name, std::string(name));
                if(!match.is_shown)
                {
                    return;
                }
                ++shown_components;
                const inspector_filter_whole_scope whole_match(ctx, match.is_whole);
                result |= inspect_component(inspector_ctx, pretty_name, callbacks);
            });

        auto script_comp = data.try_get<script_component>();
        if(script_comp)
        {
            const auto& comps = script_comp->get_script_components();

            // The script whose menu asked for its removal or reset, done once every script is drawn.
            hpp::uuid slot_to_remove{};
            hpp::uuid slot_to_reset{};
            for(size_t i = 0; i < comps.size(); ++i)
            {
                const auto& script = comps[i];
                // A selection of several entities shows the scripts they all have.
                if(!multi_edit::all_have_script(script.slot))
                {
                    ++hidden_components;
                    continue;
                }
                const auto& mono_obj = script.pinned->get_object();
                if(!mono_obj.valid())
                {
                    APPLOG_ERROR("Script object is invalid for domain version: {}", script.pinned->get_domain_version());
                    continue;
                }
                const auto& type = mono_obj.get_type();
                if(!type.valid())
                {
                    APPLOG_ERROR("Script object type is invalid for domain version: {}", script.pinned->get_domain_version());
                    continue;
                }
                ImGui::PushID(i);
                fs::path source_loc = ctx.get_cached<script_system>().get_script_source_file(type);

                auto name = type.get_fullname();
                const auto& pretty_name = name;
                // The script's [ContextMenu] commands, run on the selected entities that carry the script.
                const auto commands = script_commands::find_context_menus(ctx, type);

                inspect_callbacks callbacks;
                callbacks.on_inspect = [&]() -> inspect_result
                {
                    inspect_result inspect_res{};
                    // What the script's OnValidate said about its members, at their rows, which a line above them
                    // names. The rows find the notes by the script object they draw.
                    row_notes notes(script.pinned.get());
                    add_script_field_notes(notes, script);

                    if(!source_loc.empty())
                    {
                        var_info field_info;
                        field_info.is_property = true;
                        field_info.read_only = true;
                        ImGui::PushReadonly(field_info.read_only);

                        std::string var = ICON_MDI_LANGUAGE_CSHARP " " + source_loc.stem().string();
                        {
                            property_layout layout("Script");

                            if(ImGui::Button(var.c_str(), ImVec2(-1.0f, ImGui::GetFrameHeight())))
                            {
                                auto& em = ctx.get_cached<editing_manager>();

                                em.focus(source_loc);
                                em.focus_path(source_loc);
                            }

                            if(ImGui::IsItemDoubleClicked(ImGuiMouseButton_Left))
                            {
                                editor_actions::open_workspace_on_file(source_loc);
                            }
                        }
                        ImGui::PopReadonly();
                    }
                    notes.draw_summary({});
                    draw_script_memberless_notes(script);

                    meta_any_proxy obj_proxy;
                    obj_proxy.impl->parent = var_proxy.impl;
                    obj_proxy.impl->name = [&]()
                    {
                        const auto& name = var_proxy.impl->name;
                        if(name.empty())
                        {
                            return pretty_name;
                        }
                        return fmt::format("{}/{}", name, pretty_name);
                    }();
                    obj_proxy.impl->getter = [parent_proxy = var_proxy, i](entt::meta_any& result)
                    {
                        entt::meta_any var;
                        if(parent_proxy.impl->getter(var) && var)
                        {
                            auto data = var.cast<entt::handle>();
                            if(data)
                            {
                                auto script_comp = data.try_get<script_component>();
                                if(script_comp)
                                {
                                    const auto& comps = script_comp->get_script_components();
                                    if(i < comps.size())
                                    {
                                        auto& script = comps[i];
                                        result = script.pinned;//entt::forward_as_meta(script.pinned);
                                        return true;
                                    }
                                }
                            }
                        }
                        return false;
                    };
                    obj_proxy.impl->setter = [parent_proxy = var_proxy, i](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
                    {
                        const bool is_set = parent_proxy.impl->setter(parent_proxy, value, execution_count);
                        // Every write of the script's values goes through here, an edit's undo and redo included.
                        validate_edited_script(parent_proxy, i);
                        return is_set;
                    };
                    // entt::meta_any obj_var;
                    // call_var_getter(obj_var, obj_getter);
                    entt::meta_any obj_var = script.pinned;//entt::forward_as_meta(*script.pinned);
                    obj_proxy.impl->type_name = entt::get_pretty_name(obj_var.type());

                    var_info obj_info;
                    obj_info.is_copyable = false;

                    custom_editor_request request;
                    request.owner = data;
                    request.script = &script;
                    set_edited_targets(request, get_edit_targets(data));
                    request.object = &obj_var;
                    request.object_proxy = obj_proxy;
                    request.object_info = obj_info;
                    request.path_depth = override_ctx.row_segments.size();
                    const inspected_context_scope<std::vector<entt::handle>> command_targets(
                        get_script_command_targets(),
                        request.targets);
                    // The drawers of the script's values write to this block.
                    const custom_editor_block_scope block(request);
                    // Edits of its rows reach every selected entity.
                    const multi_edit::edit_scope edited_script(script.slot);
                    APP_SCOPE_PERF("Inspector/Script Block");
                    auto& custom_editors = ctx.get_cached<editor_script_system>().get_custom_editors();
                    if(custom_editors.has_editor(type))
                    {
                        // The editor draws the rows and the buttons it wants, the commands' among them.
                        inspect_res |= custom_editors.draw(ctx, request);
                        return inspect_res;
                    }
                    inspect_res |= ::unravel::inspect_var(ctx, obj_var, obj_proxy, obj_info);
                    draw_script_command_buttons(ctx, commands, get_edit_targets(data));
                    return inspect_res;
                };

                const auto script_slot = script.slot;
                callbacks.on_reset = [&, script_slot]()
                {
                    slot_to_reset = script_slot;
                };

                callbacks.on_remove = [&, script_slot]()
                {
                    slot_to_remove = script_slot;
                };

                const auto script_full_name = mono_obj.get_type().get_fullname();
                callbacks.on_copy = [&, script_slot]()
                {
                    component_clipboard::set_clipboard(component_clipboard::copy_script(data, script_slot));
                };
                callbacks.find_pasted = [script_full_name]()
                {
                    return component_clipboard::find_clipboard_component({}, script_full_name);
                };
                callbacks.on_paste_values = [&, script_slot](const component_clipboard::copied_component& item)
                {
                    component_clipboard::paste_values(ctx, get_edit_targets(data), item, script_slot);
                };
                callbacks.on_copy_all = [&]()
                {
                    component_clipboard::set_clipboard(component_clipboard::copy_all_components(data));
                };
                callbacks.on_draw_commands = [&]()
                {
                    draw_script_command_items(ctx, commands, get_edit_targets(data));
                };

                callbacks.can_remove = []()
                {
                    return true;
                };

                callbacks.can_merge = []()
                {
                    return false;
                };

                callbacks.icon = ICON_MDI_LANGUAGE_CSHARP;

                auto script_type = entt::resolve<script_component>();
                auto script_type_name = entt::get_name(script_type);
                auto script_type_pretty_name = entt::get_pretty_name(script_type);
                // Track component type for prefab override context
                override_ctx.set_component_type(std::string(script_type_name), script_type_pretty_name);

                const std::string segment = get_script_path(script.slot, name);
                const std::string pretty_segment = get_pretty_script_path(i, pretty_name);
                override_ctx.push_segment(segment, pretty_segment);

                // The inspector's filter, by the script's name: its fields are not reflected.
                const filter_match match =
                    match_component_filter(ctx, {}, pretty_name, std::string(script_type_name) + "/" + segment);
                if(match.is_shown)
                {
                    ++shown_components;
                    const inspector_filter_whole_scope whole_match(ctx, match.is_whole);
                    result |= inspect_component(inspector_ctx, pretty_name, callbacks);
                }

                override_ctx.pop_segment();

                ImGui::PopID();
            }

            if(!slot_to_remove.is_nil())
            {
                remove_scripts(ctx, get_edit_targets(data), identify_script(data, slot_to_remove));
                result.changed |= true;
                result.edit_finished |= true;
            }
            else if(!slot_to_reset.is_nil())
            {
                reset_scripts(ctx, get_edit_targets(data), identify_script(data, slot_to_reset));
                result.changed |= true;
                result.edit_finished |= true;
            }
        }

        if(shown_components == 0 && inspector_ctx.filter.is_active())
        {
            draw_filter_empty_note(inspector_ctx.filter);
        }
        draw_hidden_components_note(hidden_components);

        ImGui::EndChild();
        process_script_drop_target(ctx, data, result);

        ImGui::Spacing();
        ImGui::Spacing();
        static const auto label = ICON_MDI_PLUS " Add Component";
        auto avail = ImGui::GetContentRegionAvail();
        ImVec2 size = ImGui::CalcItemSize(label);
        size.x *= 2.0f;
        ImVec2 button_pos{};
        ImGui::AlignedItem(0.5f,
                           avail.x,
                           size.x,
                           [&]()
                           {
                               button_pos = ImGui::GetCursorScreenPos();
                               if(ImGui::Button(label, size))
                               {
                                   ImGui::OpenPopup("COMPONENT_MENU");
                               }
                               process_script_drop_target(ctx, data, result);
                           });

        // The menu opens over the button like a dropdown, centered on it and pinned there while open.
        const float menu_width = COMPONENT_MENU_WIDTH_EM * ImGui::GetFontSize();
        ImGui::SetNextWindowPos(ImVec2(button_pos.x + (size.x - menu_width) * 0.5f, button_pos.y));
        ImGui::SetNextWindowSize(ImVec2(menu_width, 0.0f));
        {
            ImGui::ContextMenuStyleScope menu_style;
            if(ImGui::BeginPopup("COMPONENT_MENU"))
            {
                if(ImGui::IsWindowAppearing())
                {
                    ImGui::SetKeyboardFocusHere();
                    component_menu_path_.clear();
                }

                result |= draw_paste_as_new_item(ctx, get_edit_targets(data));
                draw_component_menu_search_field(filter_);
                ImGui::Spacing();

                const float list_height = COMPONENT_MENU_LIST_HEIGHT_EM * ImGui::GetFontSize();
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                                    ImVec2(ImGui::GetStyle().ItemSpacing.x, COMPONENT_MENU_ROW_GAP));
                ImGui::BeginChild("COMPONENT_MENU_CONTEXT", ImVec2(0.0f, list_height));

                const auto menu = build_component_menu(ctx, data, result);
                inspect_result menu_result{};
                if(filter_.IsActive())
                {
                    if(count_component_menu_matches(filter_, menu) == 0)
                    {
                        draw_component_menu_empty("No matching components");
                    }
                    else
                    {
                        menu_result = draw_component_menu_search(filter_, menu);
                    }
                }
                else
                {
                    const auto* level = find_component_menu_node(menu, component_menu_path_);
                    if(level == nullptr)
                    {
                        // The opened category no longer exists (e.g. scripts were reloaded); fall back to the root.
                        component_menu_path_.clear();
                        level = &menu;
                    }
                    menu_result = draw_component_menu_level(*level, component_menu_path_);
                }
                if(menu_result.changed)
                {
                    component_menu_path_.clear();
                }
                result |= menu_result;

                ImGui::EndChild();
                ImGui::PopStyleVar();
                ImGui::EndPopup();
            }
        }
    }

    if(result.changed)
    {
        if(data)
        {
            if(auto prefab = data.try_get<prefab_component>())
            {
                prefab->changed = true;
            }

            // Component data was edited in place - wake the indexed transform-dirty
            // consumers so derived render data is re-consumed (e.g. the model pose
            // refresh picks up submesh_component entry edits on armature nodes).
            if(auto transform_comp = data.try_get<transform_component>())
            {
                transform_comp->mark_consumers_dirty();
            }
        }
        
        var = data;
    }

    return result;
}
} // namespace unravel
