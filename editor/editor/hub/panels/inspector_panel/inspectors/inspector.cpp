#include "inspector.h"
#include <editor/assets/asset_actions.h>
#include <editor/editing/component_clipboard.h>
#include "inspectors.h"
#include "multi_edit.h"
#include <editor/system/mcp/mcp_meta_properties.h>
#include <algorithm>
#include <editor/imgui/integration/fonts/icons/icons_material_design_icons.h>
#include <editor/imgui/integration/imgui_context_menu_style.h>
#include <editor/imgui/integration/imgui_style.h>
#include <imgui/imgui_internal.h>
#include <string_utils/utils.h>
#include <engine/ecs/components/id_component.h>
#include <engine/ecs/scene.h>
#include <engine/engine.h>
#include <engine/meta/ecs/entity.hpp>
#include <engine/rendering/render_texture.h>
#include "imgui/imgui.h"
#include "inspectors.h"

namespace ImGui
{
    auto GetTintedStyleColor(ImGuiCol idx, float multiplier = 1.0f) -> ImVec4
    {
        auto color = ImGui::GetStyleColorVec4(idx);
        color.x *= multiplier;
        color.y *= multiplier;
        color.z *= multiplier;
        return color;
    }
}

namespace unravel
{

namespace
{
std::vector<property_layout*> stack;
void push_layout_to_stack(property_layout* l)
{
    stack.push_back(l);
}

void pop_layout_from_stack(property_layout* l)
{
    stack.pop_back();
}

/// Share of a window's width the label column takes until its divider is dragged.
constexpr float LABEL_COLUMN_SHARE = 0.4f;
constexpr float LABEL_COLUMN_SHARE_MIN = 0.15f;
constexpr float LABEL_COLUMN_SHARE_MAX = 0.75f;
/// The narrowest label and value, in font heights: a deep row or a narrow panel stops there.
constexpr float LABEL_MIN_WIDTH_EM = 4.0f;
constexpr float VALUE_MIN_WIDTH_EM = 6.0f;
/// A row drawn inside another row's value splits that value on its own.
constexpr float NESTED_LABEL_SHARE = 0.325f;
/// Below this width, in font heights, a window's rows stack their label over their value.
constexpr float STACK_BELOW_EM = 20.0f;
/// Half the width of the strip on a row's column boundary that drags the divider.
constexpr float DIVIDER_GRAB_HALF_WIDTH = 3.0f;
constexpr float DIVIDER_LINE_THICKNESS = 1.0f;
constexpr const char* HELP_MARKER_TEXT = "(?)";
/// The mark of an overridden row, at the window's content edge, and how far it keeps from the row's top and bottom.
constexpr float OVERRIDE_BAR_WIDTH = 2.0f;
constexpr float OVERRIDE_BAR_INSET = 3.0f;
/// How much lighter the revert button gets under the mouse.
constexpr float REVERT_HOVER_BRIGHTEN = 0.25f;
constexpr const char* REVERT_TO_PREFAB_LABEL = "Revert to Prefab";
/// Kept per window in its ImGui state storage: the label column share, and whether a divider is held.
const ImGuiID LABEL_SHARE_KEY = ImHashStr("property_layout/label_share");
const ImGuiID DIVIDER_HELD_KEY = ImHashStr("property_layout/divider_held");

/// The label cell of a row, and the divider it can drag.
struct label_column
{
    float width{};
    /// Screen x of the boundary between the row's label and its value.
    float divider_x{};
    bool has_divider{};
};

auto get_label_share() -> float
{
    return ImGui::GetStateStorage()->GetFloat(LABEL_SHARE_KEY, LABEL_COLUMN_SHARE);
}

/// One divider for every row of a window, so values line up at every depth: indentation narrows only the label.
auto make_label_column(bool is_nested) -> label_column
{
    const ImGuiWindow* window = ImGui::GetCurrentWindowRead();
    const float row_x = window->DC.CursorPos.x;
    const float right = window->WorkRect.Max.x;
    label_column column{};
    if(is_nested)
    {
        column.width = ImMax(0.0f, (right - row_x) * NESTED_LABEL_SHARE);
        return column;
    }
    const float em = ImGui::GetFontSize();
    const float left = window->WorkRect.Min.x;
    const float divider_x = left + (right - left) * get_label_share();
    // A deep row keeps a readable label; a narrow window keeps a usable value.
    const float widest = ImMax(0.0f, right - row_x - VALUE_MIN_WIDTH_EM * em);
    column.width = ImMin(ImMax(divider_x - row_x, LABEL_MIN_WIDTH_EM * em), widest);
    // The table pads both cells: the boundary is the middle of the gap between them.
    column.divider_x = row_x + column.width + ImGui::GetStyle().CellPadding.x;
    column.has_divider = true;
    return column;
}

/// Dragging moves the divider of every row in the window; double-clicking puts it back. Submitted before the
/// row's items, so its strip takes the hover from them.
void update_divider(const std::string& row_name, float divider_x)
{
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const float top = window->DC.CursorPos.y;
    const ImRect bb(divider_x - DIVIDER_GRAB_HALF_WIDTH,
                    top,
                    divider_x + DIVIDER_GRAB_HALF_WIDTH,
                    top + ImGui::GetFrameHeight());
    const ImGuiID id = window->GetID(("##label_divider" + row_name).c_str());
    if(!ImGui::ItemAdd(bb, id, nullptr, ImGuiItemFlags_NoNav))
    {
        return;
    }
    bool hovered = false;
    bool held = false;
    ImGui::ButtonBehavior(bb, id, &hovered, &held);
    ImGuiStorage* storage = ImGui::GetStateStorage();
    // A click, the double-click that resets it included, leaves the divider where it is.
    if(held && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
    {
        const float left = window->WorkRect.Min.x;
        const float width = ImMax(1.0f, window->WorkRect.Max.x - left);
        const float share = (ImGui::GetIO().MousePos.x - left) / width;
        storage->SetFloat(LABEL_SHARE_KEY, ImClamp(share, LABEL_COLUMN_SHARE_MIN, LABEL_COLUMN_SHARE_MAX));
        storage->SetBool(DIVIDER_HELD_KEY, true);
    }
    else if(!ImGui::IsMouseDown(ImGuiMouseButton_Left))
    {
        storage->SetBool(DIVIDER_HELD_KEY, false);
    }
    if(hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
    {
        storage->SetFloat(LABEL_SHARE_KEY, LABEL_COLUMN_SHARE);
    }
    if(hovered || held)
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    }
    // While one divider is dragged every row shows its own, which reads as one line down the window.
    if(hovered || held || storage->GetBool(DIVIDER_HELD_KEY))
    {
        const ImU32 color = ImGui::GetColorU32(hovered && !held ? ImGuiCol_SeparatorHovered : ImGuiCol_SeparatorActive);
        window->DrawList->AddLine(ImVec2(divider_x, bb.Min.y), ImVec2(divider_x, bb.Max.y), color, DIVIDER_LINE_THICKNESS);
    }
}

/// A label ending in an ellipsis when it is wider than max_width. One item, as the text was, so the tooltip and
/// the context menu attach to it.
void draw_label_text(const std::string& text, float max_width)
{
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const ImVec2 text_size = ImGui::CalcTextSize(text.c_str());
    const ImVec2 pos(window->DC.CursorPos.x, window->DC.CursorPos.y + window->DC.CurrLineTextBaseOffset);
    const ImVec2 size(ImMax(0.0f, ImMin(text_size.x, max_width)), text_size.y);
    const ImRect bb(pos, ImVec2(pos.x + size.x, pos.y + size.y));
    ImGui::ItemSize(size, 0.0f);
    if(!ImGui::ItemAdd(bb, 0))
    {
        return;
    }
    ImGui::RenderTextEllipsis(window->DrawList, bb.Min, bb.Max, bb.Max.x, text.c_str(), nullptr, &text_size);
}

auto get_help_marker_width() -> float
{
    return ImGui::CalcTextSize(HELP_MARKER_TEXT).x + ImGui::GetStyle().ItemSpacing.x;
}
} // namespace


property_layout_group::property_layout_group(const std::string& name)
{
    // ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetTintedStyleColor(ImGuiCol_ChildBg, 0.8f));
    // ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    // ImGui::BeginChild(name.c_str(), {-1.0f, 0.0f}, ImGuiChildFlags_AlwaysAutoResize | ImGuiChildFlags_AutoResizeY);
    
}

property_layout_group::~property_layout_group()
{
    // ImGui::EndChild();
    // ImGui::PopStyleVar();
    // ImGui::PopStyleColor();
    // ImGui::SetItemFocusFrame(ImGui::GetColorU32(ImGuiCol_Separator), 2.0f);

}

namespace
{
/// The row_notes alive, the innermost last; the rows being drawn, the innermost last; and the row a summary's link
/// asked to scroll to, with the frames left to do it in (the link is drawn above the row, the frame it is clicked).
std::vector<const row_notes*> row_notes_stack;

struct drawn_row
{
    const void* object{};
    std::string property;
    const void* value{};
};
std::vector<drawn_row> drawn_row_stack;

/// A row a summary's link asked to scroll to, and the frame it was asked in.
struct row_reveal_request
{
    const void* object{};
    std::string property;
    int frame{};
};
row_reveal_request pending_row_reveal;

/// Where a revealed row comes to rest in the inspector, as a share of its height from the top.
constexpr float ROW_REVEAL_Y = 0.3f;
/// Frames a reveal lasts: the link is drawn above its row, the filter goes the frame after the click, and the scroll
/// settles over the one after that. A row not drawn by then is not scrolled to later.
constexpr int ROW_REVEAL_FRAMES = 3;

/// The drawn row whose value is @p value; null when the innermost row draws another value.
auto find_drawn_row(const void* value) -> const drawn_row*
{
    return !drawn_row_stack.empty() && drawn_row_stack.back().value == value ? &drawn_row_stack.back() : nullptr;
}

/**
 * Calls @p visit with each name the row of @p property of @p object goes by, until it returns true: the row's own,
 * then, while the object is the value a row of another object draws (a sub-object, drawn from a copy of it), that
 * owner's row by its path ("settings.volumetric"). Returns whether a call returned true.
 */
template<typename Visit>
auto visit_row_names(const void* object, std::string property, Visit&& visit) -> bool
{
    std::size_t below = drawn_row_stack.size();
    while(!visit(object, property))
    {
        // The nearest row below the last one taken whose value is the object.
        while(below > 0 && (drawn_row_stack[below - 1].value != object || drawn_row_stack[below - 1].object == object))
        {
            --below;
        }
        if(below == 0)
        {
            return false;
        }
        const drawn_row& owner = drawn_row_stack[--below];
        property = owner.property + "." + property;
        object = owner.object;
    }
    return true;
}

/// A warned row as the summary names it: its group first where its own name does not hold it. A sub-object's row,
/// named by its path, takes the last property's name, and a row in a list the list's name and the element's index.
auto make_summary_row_name(const entt::meta_type& type, const std::string& property) -> std::string
{
    // Rows drawn by name (a script's members) are named as their rows name them.
    if(!type)
    {
        return string_utils::capitalize(property);
    }
    entt::meta_data prop;
    entt::meta_type owner = type;
    std::string element;
    for(const auto& name : string_utils::tokenize(property, "."))
    {
        if(prop && name.front() == '[')
        {
            element = " " + name.substr(1, name.size() - 2);
            break;
        }
        prop = owner ? owner.data(entt::hashed_string{name.c_str()}.value()) : entt::meta_data{};
        if(!prop)
        {
            return property;
        }
        owner = prop.type();
    }
    if(!prop)
    {
        return property;
    }
    const std::string name = entt::get_pretty_name(prop) + element;
    const auto group = entt::get_attribute_as<std::string>(prop, "group");
    return group.empty() || name.find(group) != std::string::npos ? name : group + " > " + name;
}
/// Scrolls to the row of @p property of @p object when a summary's link asked for it in the last frames.
void reveal_row_if_asked(const void* object, const std::string& property)
{
    const auto& reveal = pending_row_reveal;
    const bool is_asked = !reveal.property.empty() &&
                          visit_row_names(object,
                                          property,
                                          [&](const void* row_object, const std::string& row_property)
                                          {
                                              return reveal.object == row_object && reveal.property == row_property;
                                          });
    if(is_asked && ImGui::GetFrameCount() - reveal.frame <= ROW_REVEAL_FRAMES)
    {
        ImGui::SetScrollHereY(ROW_REVEAL_Y);
    }
}

/// Draws the notes of the row of @p property of @p object under its value.
void draw_row_notes(const void* object, const std::string& property);
} // namespace

auto get_list_element_row(std::size_t index) -> std::string
{
    return "[" + std::to_string(index) + "]";
}

row_notes::row_notes(const void* object)
    : object_(object)
{
    row_notes_stack.push_back(this);
}

row_notes::~row_notes()
{
    row_notes_stack.erase(std::remove(row_notes_stack.begin(), row_notes_stack.end(), this), row_notes_stack.end());
}

auto row_notes::get_row(std::string property) -> row&
{
    const auto found = std::find_if(rows_.begin(),
                                    rows_.end(),
                                    [&](const row& entry)
                                    {
                                        return entry.property == property;
                                    });
    if(found != rows_.end())
    {
        return *found;
    }
    rows_.push_back({std::move(property), {}, {}});
    return rows_.back();
}

void row_notes::add(std::string property, row_note note)
{
    get_row(std::move(property)).notes.push_back(std::move(note));
}

void row_notes::set_fit_rule(std::string property, asset_fit_rule rule)
{
    get_row(std::move(property)).fit_rule = std::move(rule);
}

void add_render_texture_row_notes(row_notes& notes,
                                  const std::string& property,
                                  const std::string& value_key,
                                  const render_texture_row_text& text)
{
    notes.set_fit_rule(property,
                       {"Render Texture",
                        [fits = text.fits, unfit = text.unfit](const std::string& key) -> asset_fit
                        {
                            if(is_render_texture_key(key))
                            {
                                return {asset_fit::state::fits, fits};
                            }
                            return {asset_fit::state::unfit, unfit};
                        }});
    if(value_key.empty() || is_render_texture_key(value_key))
    {
        return;
    }
    row_note note;
    note.text = text.image_warning;
    notes.add(property, std::move(note));
}

void add_color_space_note(rtti::context& ctx,
                          row_notes& notes,
                          const std::string& property,
                          const asset_handle<gfx::texture>& texture)
{
    row_note note;
    note.text = "This texture is shown as a color, and its Color Space is Automatic, so it looks pale.";
    note.fix_label = "Set to sRGB";
    note.fix_tooltip = "Sets Color Space to sRGB in the texture's import settings. Choose Linear there when the texture "
                       "holds linear values.";
    note.fix = [&ctx, texture]()
    {
        asset_actions::use_srgb_color_space(ctx, texture);
    };
    notes.add(property, std::move(note));
}

auto row_notes::find_row(const void* object, const std::string& property) -> const row*
{
    if(row_notes_stack.empty())
    {
        return nullptr;
    }
    const row* found = nullptr;
    visit_row_names(object,
                    property,
                    [&](const void* row_object, const std::string& row_property)
                    {
                        for(auto notes = row_notes_stack.rbegin(); notes != row_notes_stack.rend() && !found; ++notes)
                        {
                            if((*notes)->object_ != row_object)
                            {
                                continue;
                            }
                            for(const auto& entry : (*notes)->rows_)
                            {
                                if(entry.property == row_property)
                                {
                                    found = &entry;
                                    break;
                                }
                            }
                        }
                        return found != nullptr;
                    });
    return found;
}

auto row_notes::find_notes(const void* object, const std::string& property) -> const std::vector<row_note>*
{
    const row* found = find_row(object, property);
    return found != nullptr && !found->notes.empty() ? &found->notes : nullptr;
}

auto row_notes::find_fit_rule(const void* object, const std::string& property) -> const asset_fit_rule*
{
    const row* found = find_row(object, property);
    return found != nullptr && found->fit_rule ? &*found->fit_rule : nullptr;
}

auto row_notes::has_warning(const void* object, const std::string& property) -> bool
{
    const auto* notes = find_notes(object, property);
    return notes != nullptr && std::any_of(notes->begin(),
                                           notes->end(),
                                           [](const row_note& note)
                                           {
                                               return note.is_warning;
                                           });
}

void row_notes::draw_summary(const entt::meta_type& type) const
{
    std::vector<const row*> warned;
    for(const auto& entry : rows_)
    {
        if(has_warning(object_, entry.property))
        {
            warned.push_back(&entry);
        }
    }
    if(warned.empty())
    {
        return;
    }
    // "See Material, Collision > Mode and Ambient Light below.", on as many lines as the names need.
    const float gap = ImGui::GetStyle().ItemInnerSpacing.x;
    ImGui::PushStyleColor(ImGuiCol_Text, imgui_style::get_warning_color());
    ImGui::TextUnformatted(ICON_MDI_ALERT " See");
    ImGui::PopStyleColor();
    for(std::size_t index = 0; index < warned.size(); ++index)
    {
        const std::string name = make_summary_row_name(type, warned[index]->property);
        const bool is_last = index + 1 == warned.size();
        const char* after = is_last ? " below." : index + 2 == warned.size() ? " and" : ",";
        // The name stays on the line while it fits with what follows it.
        ImGui::SameLine(0.0f, gap);
        if(ImGui::GetContentRegionAvail().x < ImGui::CalcTextSize(name.c_str()).x + ImGui::CalcTextSize(after).x)
        {
            ImGui::NewLine();
        }
        ImGui::PushID(static_cast<int>(index));
        if(ImGui::TextLink(name.c_str()))
        {
            pending_row_reveal = {object_, warned[index]->property, ImGui::GetFrameCount()};
            auto& filter_owner = engine::context().get_cached<inspector_context>();
            filter_owner.is_filter_reset_requested = filter_owner.filter.is_active();
        }
        ImGui::PopID();
        ImGui::SetItemTooltipEx("%s", "Scrolls to the row, which says what is wrong with it.");
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, imgui_style::get_warning_color());
        ImGui::TextUnformatted(after);
        ImGui::PopStyleColor();
    }
}

current_row_scope::current_row_scope(const void* object, std::string property, const void* value)
{
    reveal_row_if_asked(object, property);
    drawn_row_stack.push_back({object, std::move(property), value});
}

current_row_scope::~current_row_scope()
{
    drawn_row_stack.pop_back();
}

auto current_row_scope::has_warning(const void* value) -> bool
{
    const drawn_row* row = find_drawn_row(value);
    return row != nullptr && row_notes::has_warning(row->object, row->property);
}

auto current_row_scope::get_fit_rule(const void* value) -> const asset_fit_rule*
{
    const drawn_row* row = find_drawn_row(value);
    return row != nullptr ? row_notes::find_fit_rule(row->object, row->property) : nullptr;
}

namespace
{
constexpr float INSPECTOR_BANNER_ROUNDING = 4.0f;
constexpr float INSPECTOR_BANNER_ICON_GAP_EM = 0.4f;
/// The banner is tinted with its color at this alpha, as the rows' notes are.
constexpr float INSPECTOR_BANNER_BACKGROUND_ALPHA = 0.12f;

/// The icon in the banner's color at the cursor; the cursor moves past it, to where the text starts.
void draw_inspector_banner_icon(const char* icon, ImU32 color)
{
    const float icon_width = ImGui::GetFontSize();
    const ImVec2 min = ImGui::GetCursorScreenPos();
    ImGui::RenderIconCentered(ImGui::GetWindowDrawList(),
                              ImVec2(min.x + icon_width * 0.5f, min.y + ImGui::GetTextLineHeight() * 0.5f),
                              icon,
                              color);
    ImGui::SetCursorScreenPos(ImVec2(min.x + icon_width * (1.0f + INSPECTOR_BANNER_ICON_GAP_EM), min.y));
}
} // namespace

void draw_inspector_banner(const char* id,
                           const char* icon,
                           ImU32 color,
                           const std::string& title,
                           const std::string& message,
                           const std::function<void()>& draw_actions)
{
    ImVec4 background = ImGui::ColorConvertU32ToFloat4(color);
    background.w = INSPECTOR_BANNER_BACKGROUND_ALPHA;
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, INSPECTOR_BANNER_ROUNDING);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImGui::GetStyle().FramePadding);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, background);
    if(ImGui::BeginChild(id, ImVec2(0.0f, 0.0f), ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_AutoResizeY))
    {
        draw_inspector_banner_icon(icon, color);
        ImGui::BeginGroup();
        ImGui::PushFont(ImGui::Font::Bold);
        ImGui::TextUnformatted(title.c_str());
        ImGui::PopFont();
        ImGui::PushStyleColor(ImGuiCol_Text, imgui_style::get_muted_text_color_u32());
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(message.c_str());
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
        if(draw_actions)
        {
            draw_actions();
        }
        ImGui::EndGroup();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
}

void draw_inspector_help_box(const char* id, const char* icon, ImU32 color, const std::string& text)
{
    ImVec4 background = ImGui::ColorConvertU32ToFloat4(color);
    background.w = INSPECTOR_BANNER_BACKGROUND_ALPHA;
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, INSPECTOR_BANNER_ROUNDING);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImGui::GetStyle().FramePadding);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, background);
    const bool is_visible =
        ImGui::BeginChild(id, ImVec2(0.0f, 0.0f), ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_AutoResizeY);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    if(is_visible)
    {
        if(icon != nullptr)
        {
            draw_inspector_banner_icon(icon, color);
        }
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::EndChild();
}

void current_row_scope::draw_notes()
{
    if(!drawn_row_stack.empty())
    {
        draw_row_notes(drawn_row_stack.back().object, drawn_row_stack.back().property);
    }
}

void current_row_scope::draw_notes_of(const void* value)
{
    if(find_drawn_row(value) != nullptr)
    {
        draw_notes();
    }
}

namespace
{
void draw_row_notes(const void* object, const std::string& property)
{
    const auto* notes = row_notes::find_notes(object, property);
    if(notes == nullptr)
    {
        return;
    }
    // A note reads as text under the value, not in the bold of an overridden one.
    const property_override_plain_scope plain(engine::context().get_cached<property_override_view>());
    for(std::size_t index = 0; index < notes->size(); ++index)
    {
        const row_note& note = (*notes)[index];
        const std::string text = std::string(note.is_warning ? ICON_MDI_ALERT : ICON_MDI_INFORMATION_OUTLINE) + " " + note.text;
        ImGui::PushStyleColor(ImGuiCol_Text, note.is_warning ? imgui_style::get_warning_color() : imgui_style::get_muted_text_color());
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
        if(note.fix_label.empty() || !note.fix)
        {
            continue;
        }
        // A row that cannot be edited is not fixed either.
        ImGui::PushID(static_cast<int>(index));
        ImGui::BeginDisabled(ImGui::IsReadonly());
        if(ImGui::Button(note.fix_label.c_str()))
        {
            note.fix();
        }
        ImGui::EndDisabled();
        ImGui::PopID();
        if(!note.fix_tooltip.empty())
        {
            ImGui::SetItemTooltipEx("%s", note.fix_tooltip.c_str());
        }
    }
}
} // namespace

namespace
{
/// property_layout::take_last_value_cell's answer.
hpp::optional<property_layout::value_cell> last_value_cell;
} // namespace

auto property_layout::get_current() -> property_layout*
{
    if(stack.empty())
    {
        return nullptr;
    }
    return stack.back();
}

property_layout::property_layout()
{
    push_layout_to_stack(this);
}

property_layout::property_layout(const entt::meta_data& prop, const entt::meta_any& object, bool columns /*= true*/)
{
    push_layout_to_stack(this);

    set_data(prop, object, columns);

    push_layout();
}

property_layout::property_layout(const std::string& name, bool columns /*= true*/)
{
    push_layout_to_stack(this);

    set_data(name, "", "", columns);

    push_layout();
}

property_layout::property_layout(const std::string& name, const std::string& tooltip, bool columns /*= true*/)
{
    push_layout_to_stack(this);

    set_data(name, tooltip,  "", columns);

    push_layout();
}

property_layout::property_layout(const std::string& name, const char* tooltip, bool columns /*= true*/)
    : property_layout(name, std::string(tooltip != nullptr ? tooltip : ""), columns)
{
}

property_layout::property_layout(const std::string& name, const std::string& tooltip, const std::string& hint, bool columns /*= true*/)
{
    push_layout_to_stack(this);

    set_data(name, tooltip, hint, columns);

    push_layout();
}

property_layout::property_layout(const std::string& name,
                                 const std::function<void()>& callback,
                                 std::string mixed_path /*= {}*/)
{
    push_layout_to_stack(this);

    callback_ = callback;
    mixed_path_ = std::move(mixed_path);
    set_data(name, "", "", true);

    push_layout();
}


property_layout::~property_layout()
{  
    pop_layout();

    pop_layout_from_stack(this);
}

void property_layout::set_data(const entt::meta_data& prop, const entt::meta_any& object, bool columns)
{
    prop_ = prop;
    object_ = object.as_ref();
    auto name = entt::get_pretty_name(prop);

    auto hint = entt::get_property_hint(object, prop);

    auto tooltip = entt::get_attribute_as<std::string>(prop, "tooltip");

    set_data(name, tooltip, hint, columns);

}

void property_layout::set_data(const std::string& name, const std::string& tooltip, const std::string& hint, bool columns)
{
    name_ = string_utils::capitalize(name);
    tooltip_ = tooltip;
    hint_ = hint;
    columns_ = columns;
}

auto property_layout::is_window_stacked() -> bool
{
    const ImGuiWindow* window = ImGui::GetCurrentWindowRead();
    return window->WorkRect.Max.x - window->WorkRect.Min.x < STACK_BELOW_EM * ImGui::GetFontSize();
}

auto property_layout::take_last_value_cell() -> hpp::optional<value_cell>
{
    return std::exchange(last_value_cell, hpp::nullopt);
}

auto property_layout::find_toggle() const -> entt::meta_data
{
    return prop_ && object_ ? find_toggle_property(object_.type(), prop_) : entt::meta_data{};
}

auto property_layout::is_prefab_overridden() const -> bool
{
    auto& prefab = engine::context().get_cached<prefab_override_context>();
    if(!prefab.is_active)
    {
        return false;
    }
    if(prefab.is_path_overridden())
    {
        return true;
    }
    const auto toggle = find_toggle();
    if(!toggle)
    {
        return false;
    }
    const sibling_row_path_scope path(prefab, toggle);
    return prefab.is_path_overridden();
}

void property_layout::revert_to_prefab() const
{
    auto& prefab = engine::context().get_cached<prefab_override_context>();
    const auto toggle = find_toggle();
    if(toggle)
    {
        const sibling_row_path_scope path(prefab, toggle);
        if(prefab.is_path_overridden())
        {
            prefab.reset_override();
        }
    }
    if(prefab.is_path_overridden())
    {
        prefab.reset_override();
    }
}

auto property_layout::is_inside_value_cell(const property_layout* self) -> bool
{
    return std::any_of(stack.begin(),
                       stack.end(),
                       [self](const property_layout* layout)
                       {
                           return layout != self && layout->pushed_ && layout->columns_open_;
                       });
}

void property_layout::begin_columns()
{
    if(!columns_)
    {
        return;
    }
    const bool is_nested = is_inside_value_cell(this);
    // Too narrow for two columns: the label takes the first line, the value the next, both the full width. The
    // group is the row, for its override mark.
    if(!is_nested && is_window_stacked())
    {
        stacked_ = true;
        has_gutter_ = true;
        ImGui::BeginGroup();
        return;
    }
    const label_column column = make_label_column(is_nested);
    if(column.has_divider)
    {
        update_divider(name_, column.divider_x);
    }
    // A row of the window keeps a gutter right of its value, where an overridden row has its revert button. The
    // table pads both cells, which comes out of the value too.
    has_gutter_ = column.has_divider;
    const float gutter = has_gutter_ ? ImGui::GetFrameHeight() + ImGui::GetStyle().CellPadding.x * 2.0f : 0.0f;
    const float avail = ImGui::GetContentRegionAvail().x;
    columns_open_ = ImGui::BeginTable(("properties##" + name_).c_str(), 2);
    if(columns_open_)
    {
        ImGui::TableSetupColumn("##prop_column1", ImGuiTableColumnFlags_WidthFixed, column.width);
        ImGui::TableSetupColumn("##prop_column2",
                                ImGuiTableColumnFlags_WidthFixed,
                                ImMax(1.0f, avail - column.width - gutter));
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
    }
}

void property_layout::push_layout(bool auto_proceed_to_next_column, float label_reserve)
{
    pushed_ = true;

    begin_columns();

    const bool is_mixed =
        push_mixed_mark(prop_ && multi_edit::covers_edit()
                            ? engine::context().get_cached<prefab_override_context>().get_row_path()
                            : mixed_path_);

    // A row its object's inspector warns about says so in its label, with the warning in its tooltip; the row's notes
    // are under its value. A reflected row is found by its property, a row drawn by name by set_notes_row.
    const void* row_object = prop_ && object_ ? object_.base().data() : notes_object_;
    const bool may_carry_notes = row_object != nullptr && !row_notes_stack.empty();
    std::string row_property;
    if(may_carry_notes)
    {
        row_property = prop_ ? std::string(entt::get_name(prop_)) : notes_property_;
    }
    if(may_carry_notes && !prop_)
    {
        reveal_row_if_asked(row_object, row_property);
    }
    const bool is_warned = may_carry_notes && row_notes::has_warning(row_object, row_property);
    if(is_warned)
    {
        for(const auto& note : *row_notes::find_notes(row_object, row_property))
        {
            if(note.is_warning)
            {
                tooltip_ += (tooltip_.empty() ? "" : "\n\n") + note.text;
            }
        }
    }
    const std::string label = is_warned ? std::string(ICON_MDI_ALERT " ") + name_ : name_;

    ImGui::AlignTextToFramePadding();
    // The divider's grab strip and the caller's buttons share the cell with the label; a stacked row's label line
    // ends where its revert button is.
    const float label_room = ImGui::GetContentRegionAvail().x - label_reserve -
                             (columns_open_ ? DIVIDER_GRAB_HALF_WIDTH : 0.0f) -
                             (stacked_ ? ImGui::GetFrameHeight() : 0.0f);
    const float text_width = ImGui::CalcTextSize(label.c_str()).x;
    const bool show_help_marker = !tooltip_.empty() && text_width + get_help_marker_width() <= label_room;
    if(callback_)
    {
        callback_();
    }
    else
    {
        if(is_warned)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, imgui_style::get_warning_color());
        }
        draw_label_text(label, label_room);
        if(is_warned)
        {
            ImGui::PopStyleColor();
        }
    }
    if(is_mixed)
    {
        ImGui::PopStyleColor();
    }

    draw_label_menu_and_tooltip(show_help_marker, !callback_ && text_width > label_room);

    if(auto_proceed_to_next_column)
    {
        prepare_for_item();
    }
}

namespace
{

/// The pending paste of a row's label menu, for the row's inspect_property to take.
struct property_paste_request
{
    const void* object{};
    entt::meta_data property{};
    std::string value_json;
    /// Taken in the frame it was asked in, or the next: a row no longer drawn drops it.
    int frame{};
};

property_paste_request pending_property_paste;

/// How a value's type is named in a copy of it.
auto get_value_type_name(const entt::meta_type& type) -> std::string
{
    return std::string(type.info().name());
}

} // namespace

void request_property_paste(const void* object, const entt::meta_data& property, std::string value_json)
{
    pending_property_paste = {object, property, std::move(value_json), ImGui::GetFrameCount()};
}

auto take_property_paste(const void* object, const entt::meta_data& property) -> hpp::optional<std::string>
{
    auto& request = pending_property_paste;
    const bool is_fresh = ImGui::GetFrameCount() - request.frame <= 1;
    if(request.value_json.empty() || request.object != object || !(request.property == property) || !is_fresh)
    {
        return hpp::nullopt;
    }
    auto value_json = std::move(request.value_json);
    request = {};
    return value_json;
}

void property_layout::set_mixed_path(std::string path)
{
    mixed_path_ = std::move(path);
}

void property_layout::set_mixed(bool is_mixed)
{
    is_forced_mixed_ = is_mixed;
}

void property_layout::set_notes_row(const void* object, std::string property)
{
    notes_object_ = object;
    notes_property_ = std::move(property);
}

void property_layout::set_menu_items(std::function<void()> draw_items)
{
    menu_items_ = std::move(draw_items);
}

auto property_layout::draw_value_clipboard_items() -> bool
{
    if(!prop_ || !object_)
    {
        return false;
    }
    auto& ctx = engine::context();
    auto value = prop_.get(object_);
    const auto value_json = value ? mcp::meta_value_to_json(ctx, value) : hpp::nullopt;
    if(!value_json)
    {
        return false;
    }
    const auto type_name = get_value_type_name(prop_.type());
    if(ImGui::MenuItem("Copy"))
    {
        component_clipboard::set_clipboard(component_clipboard::make_value_document(*value_json, type_name, name_));
    }
    const auto pasted = component_clipboard::clipboard_value_json(type_name);
    if(ImGui::MenuItem("Paste", nullptr, false, pasted.has_value() && !ImGui::IsReadonly()))
    {
        request_property_paste(object_.base().data(), prop_, *pasted);
    }
    ImGui::SetItemTooltipEx("Gives the property the value copied from a property of the same type, or the text on the "
                            "clipboard when it reads as one.");
    return true;
}

void property_layout::draw_label_menu_and_tooltip(bool show_help_marker, bool is_label_shortened)
{
    if(ImGui::BeginPopupContextItem(("Property Context Menu##" + name_).c_str()))
    {
        {
            ImGui::ContextMenuStyleScope style_scope;
            const property_override_plain_scope plain(engine::context().get_cached<property_override_view>());

            auto& ctx = engine::context();

            bool has_items = false;
            if(is_prefab_overridden())
            {
                has_items = true;
                if(ImGui::MenuItem(fmt::format("Reset {} to default", name_).c_str()))
                {
                    revert_to_prefab();
                }
            }
            const auto& profile_overrides = ctx.get_cached<property_override_view>();
            if(const auto& label = profile_overrides.get_revert_label(); !label.empty())
            {
                has_items = true;
                if(ImGui::MenuItem(label.c_str()))
                {
                    profile_overrides.revert_current();
                }
            }
            has_items |= draw_value_clipboard_items();
            if(menu_items_)
            {
                if(has_items)
                {
                    ImGui::Separator();
                }
                menu_items_();
            }
        }
        ImGui::EndPopup();
    }

    // A settings profile's overrides add a line, so a property without a description gets a tooltip too, and a
    // shortened label gets one that names it in full.
    const auto& override_note = engine::context().get_cached<property_override_view>().get_tooltip_note();
    if(!tooltip_.empty() || !override_note.empty() || is_label_shortened)
    {
        auto tooltip_callback = [&]()
        {
            const property_override_plain_scope plain(engine::context().get_cached<property_override_view>());
            ImGui::PushStyleColor(ImGuiCol_Separator, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::PushFont(ImGui::Font::Bold);
            ImGui::PushWindowFontScale(1.2f);
            ImGui::Text("%s", name_.c_str());
            ImGui::PopWindowFontScale();
            ImGui::PopFont();
            if(!tooltip_.empty() || !override_note.empty())
            {
                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();
            }
            if(!tooltip_.empty())
            {
                ImGui::Text("%s", tooltip_.c_str());
            }
            if(!override_note.empty())
            {
                ImGui::Spacing();
                ImGui::TextUnformatted(override_note.c_str());
            }
            ImGui::PopStyleColor();
        };
        ImGui::ItemTooltipEx(tooltip_callback);

        if(show_help_marker)
        {
            ImGui::SameLine();
            ImGui::HelpMarker(HELP_MARKER_TEXT, true, tooltip_callback);
        }
    }
}

void property_layout::prepare_for_item()
{
    if(columns_open_)
    {
        ImGui::TableNextColumn();
    }

    ImGui::PushID(name_.c_str());
    const float room = ImGui::GetContentRegionAvail().x;
    last_value_cell = value_cell{ImGui::GetCursorScreenPos(), room};
    ImGui::PushItemWidth(ImMax(room - row_value_reserve, 1.0f));
}

auto property_layout::push_mixed_mark(const std::string& path) -> bool
{
    const auto is_toggle_mixed = [&]() -> bool
    {
        const auto toggle = multi_edit::covers_edit() ? find_toggle() : entt::meta_data{};
        if(!toggle)
        {
            return false;
        }
        auto& prefab = engine::context().get_cached<prefab_override_context>();
        const sibling_row_path_scope sibling(prefab, toggle);
        return multi_edit::is_row_mixed(prefab.get_row_path());
    };
    if(!is_forced_mixed_ && !multi_edit::is_row_mixed(path) && !is_toggle_mixed())
    {
        return false;
    }
    tooltip_ += (tooltip_.empty() ? "" : "\n\n") +
                std::string("Differs between the selected entities. The value shown is the active entity's, and "
                            "an edit gives it to all of them.");
    ImGui::PushStyleColor(ImGuiCol_Text, imgui_style::get_mixed_value_color());
    return true;
}

auto property_layout::push_tree_layout(ImGuiTreeNodeFlags flags, bool default_open) -> bool
{
    pushed_ = true;

    begin_columns();

    const bool is_mixed = push_mixed_mark(mixed_path_);
    ImGui::SetNextItemOpen(default_open, ImGuiCond_Appearing);
    open_next_node_while_filtering();
    ImGui::AlignTextToFramePadding();
    const float label_room = ImGui::GetContentRegionAvail().x - (columns_open_ ? DIVIDER_GRAB_HALF_WIDTH : 0.0f) -
                             (stacked_ ? ImGui::GetFrameHeight() : 0.0f);
    const float arrow_width = ImGui::GetTreeNodeToLabelSpacing();
    const float text_width = ImGui::CalcTextSize(name_.c_str()).x;
    const bool is_label_shortened = arrow_width + text_width > label_room;
    const bool show_help_marker = !tooltip_.empty() && arrow_width + text_width + get_help_marker_width() <= label_room;
    if(!is_label_shortened)
    {
        open_ = ImGui::TreeNodeEx(name_.c_str(), flags | ImGuiTreeNodeFlags_AllowOverlap);
    }
    else
    {
        // The node keeps its id and its open state, spans the cell, and leaves its text to an ellipsis drawn in
        // its place.
        open_ = ImGui::TreeNodeEx(name_.c_str(),
                                  flags | ImGuiTreeNodeFlags_AllowOverlap | ImGuiTreeNodeFlags_SpanAvailWidth,
                                  "%s",
                                  "");
        const ImVec2 min = ImGui::GetItemRectMin();
        const ImVec2 text_min(min.x + arrow_width, min.y + ImGui::GetStyle().FramePadding.y);
        const float text_max_x = min.x + label_room;
        ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(),
                                  text_min,
                                  ImVec2(text_max_x, text_min.y + ImGui::GetFontSize()),
                                  text_max_x,
                                  name_.c_str(),
                                  nullptr,
                                  nullptr);
    }
    if(is_mixed)
    {
        ImGui::PopStyleColor();
    }

    draw_label_menu_and_tooltip(show_help_marker, is_label_shortened);

    prepare_for_item();

    return open_;
}

void property_layout::pop_layout()
{
    if(!pushed_)
    {
        return;
    }
    // A row drawn by name shows its notes under its value, as inspect_property shows a reflected row's.
    if(notes_object_ != nullptr && !prop_)
    {
        draw_row_notes(notes_object_, notes_property_);
    }

    ImGui::PopID();
    ImGui::PopItemWidth();

    if(open_)
    {
        open_ = false;
        ImGui::TreePop();
    }

    if(columns_)
    {
        columns_ = false;
        if(columns_open_ && ImGui::TableGetColumnCount() > 1)
        {
            ImGui::EndTable();
            if(has_gutter_)
            {
                draw_override_gutter();
            }
        }
        if(stacked_)
        {
            ImGui::EndGroup();
            draw_override_gutter();
        }
        columns_open_ = false;
        has_gutter_ = false;
        stacked_ = false;
    }

    

    
    if(!hint_.empty())
    {
        ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + ImGui::GetContentRegionAvail().x);
        ImGui::TextColored(ImVec4(1.0f, 0.62f, 0.0f, 1.0f), "%s",hint_.c_str());
        ImGui::PopTextWrapPos();
    }
    // group_.reset();

    pushed_ = false;
}

void property_layout::draw_override_gutter()
{
    auto& ctx = engine::context();
    const auto& view = ctx.get_cached<property_override_view>();
    // A settings profile's or a material instance's override is the more specific one.
    const bool is_view_overridden = view.get_current_mark() == override_mark::overridden;
    const bool is_prefab_mark = !is_view_overridden && is_prefab_overridden();
    if(!is_view_overridden && !is_prefab_mark)
    {
        return;
    }
    ImVec4 color = view.get_marker_color();
    std::string revert_label = view.get_revert_label();
    if(is_prefab_mark)
    {
        color = imgui_style::get_accent_color();
        color.w = 1.0f;
        revert_label = REVERT_TO_PREFAB_LABEL;
    }

    // The table or group that just ended is the row; the bar goes beside it at the window's content edge, however
    // deep it is.
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const ImRect row(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    const float bar_x = window->WorkRect.Min.x;
    window->DrawList->AddRectFilled(ImVec2(bar_x, row.Min.y + OVERRIDE_BAR_INSET),
                                    ImVec2(bar_x + OVERRIDE_BAR_WIDTH, row.Max.y - OVERRIDE_BAR_INSET),
                                    ImGui::GetColorU32(color));
    if(revert_label.empty())
    {
        return;
    }

    const float size = ImGui::GetFrameHeight();
    const ImRect button(ImVec2(window->WorkRect.Max.x - size, row.Min.y), ImVec2(window->WorkRect.Max.x, row.Min.y + size));
    const ImGuiID id = window->GetID(("##revert_override" + name_).c_str());
    if(!ImGui::ItemAdd(button, id))
    {
        return;
    }
    bool hovered = false;
    bool held = false;
    const bool pressed = ImGui::ButtonBehavior(button, id, &hovered, &held);
    ImVec4 icon_color = color;
    if(hovered)
    {
        icon_color.x = ImMin(1.0f, icon_color.x + REVERT_HOVER_BRIGHTEN);
        icon_color.y = ImMin(1.0f, icon_color.y + REVERT_HOVER_BRIGHTEN);
        icon_color.z = ImMin(1.0f, icon_color.z + REVERT_HOVER_BRIGHTEN);
    }
    ImGui::RenderIconCentered(window->DrawList, button.GetCenter(), ICON_MDI_UNDO_VARIANT, ImGui::GetColorU32(icon_color));
    ImGui::SetItemTooltipEx("%s", revert_label.c_str());
    if(pressed)
    {
        if(is_view_overridden)
        {
            view.revert_current();
        }
        else
        {
            revert_to_prefab();
        }
    }
}

void inspector::before_inspect(const entt::meta_data& prop, const entt::meta_any& object)
{
    layout_ = std::make_unique<property_layout>(prop, object);
}

void inspector::after_inspect(const entt::meta_data& prop, const entt::meta_any& object)
{
    layout_.reset();
}


auto make_proxy(entt::meta_any& var, const std::string& name) -> meta_any_proxy
{
    meta_any_proxy proxy;
    proxy.impl->parent = nullptr;
    proxy.impl->type_name = entt::get_pretty_name(var.type());
    proxy.impl->name = name;
    proxy.impl->resolver = [var](entt::meta_any& result) mutable
    {
        result = var;
        return true;
    };
    proxy.impl->getter = [var = var.as_ref()](entt::meta_any& result) mutable
    {
        result = var.as_ref();
        return true;
    };
    proxy.impl->setter = [](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
    {
        entt::meta_any var;
        if(proxy.impl->getter(var) && var)
        {
            return var.assign(value);
        }
        return false;
    };
    return proxy;
}

auto make_entity_proxy(entt::meta_any& var, const std::string& name) -> meta_any_proxy
{
    if(var.type() != entt::resolve<entt::uhandle>())
    {
        return make_proxy(var, name);
    }
    auto handle = var.cast<entt::uhandle>();
    
    meta_any_proxy proxy;
    proxy.impl->parent = nullptr;
    proxy.impl->type_name = entt::get_pretty_name(var.type());
    proxy.impl->name = name;
    proxy.impl->resolver = [handle](entt::meta_any& result) mutable -> bool
    {
        result = handle;
        return !!result;
    };
    proxy.impl->getter = [handle](entt::meta_any& result) mutable -> bool
    {
        result = handle;
        return !!result;
    };
    proxy.impl->setter = [](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
    {
        entt::meta_any var_slot;
        if(proxy.impl->getter(var_slot) && var_slot)
        {
            return var_slot.assign(value);
        }
        return false;
    };
    return proxy;
}

auto make_property_proxy(const meta_any_proxy& var_proxy, const entt::meta_data& prop) -> meta_any_proxy
{
    meta_any_proxy prop_proxy;
    prop_proxy.impl->parent = var_proxy.impl;
    prop_proxy.impl->type_name = entt::get_pretty_name(prop.type());
    prop_proxy.impl->name = make_property_proxy_name(var_proxy.impl->name, prop);
    prop_proxy.impl->getter = [parent_proxy = var_proxy, prop](entt::meta_any& result)
    {
        entt::meta_any var;
        if(parent_proxy.impl->getter(var) && var)
        {
            result = prop.get(var);
            return true;
        }
        return false;
    };
    prop_proxy.impl->setter = [parent_proxy = var_proxy, prop](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
    {
        entt::meta_any var;
        if(parent_proxy.impl->getter(var) && var)
        {
            prop.set(var, value);
            return parent_proxy.impl->setter(parent_proxy, var, execution_count);
        }
        return false;
    };
    return prop_proxy;
}

void draw_property_header(const std::string& text, bool has_rows_above)
{
    // A marked property's font and colors are not its header's.
    const property_override_plain_scope plain(engine::context().get_cached<property_override_view>());
    ImGui::PushFont(ImGui::Font::Bold);
    if(has_rows_above)
    {
        ImGui::NewLine();
    }
    // Capitalized as the rows' labels are.
    ImGui::SeparatorText(string_utils::capitalize(text).c_str());
    ImGui::Spacing();
    ImGui::PopFont();
}

auto make_property_proxy_name(const std::string& parent_name, const entt::meta_data& prop) -> std::string
{
    return make_property_proxy_name(parent_name, entt::get_pretty_name(prop));
}

auto make_property_proxy_name(const std::string& parent_name, const std::string& label) -> std::string
{
    return parent_name.empty() ? label : fmt::format("{}/{}", parent_name, label);
}
} // namespace unravel
