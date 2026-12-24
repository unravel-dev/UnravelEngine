#pragma once

#include <hpp/string_view.hpp>
#include <imgui/imgui.h>

namespace imgui_style
{

//-----------------------------------------------------------------------------
/// <summary>
/// The accent of the active theme: the one color that marks what is on, selected or focused.
/// Widgets that draw themselves (panel_toolbar, log rows, component icons) take it from here
/// rather than from whichever ImGuiCol happens to carry it in one theme.
/// </summary>
//-----------------------------------------------------------------------------
auto get_accent_color() -> ImVec4;

//-----------------------------------------------------------------------------
/// <summary>
/// The text color at the alpha the panels mute their secondary text with: labels beside a value,
/// paths, hints. One definition, so every panel mutes by the same amount.
/// </summary>
//-----------------------------------------------------------------------------
auto get_muted_text_color() -> ImVec4;
auto get_muted_text_color_u32() -> ImU32;

//-----------------------------------------------------------------------------
/// <summary>
/// The color of a toolbar control whose setting is off its default, so that a left-on setting
/// stands out and never reads as a bug. One definition, so every toolbar says it the same way.
/// </summary>
//-----------------------------------------------------------------------------
auto get_changed_value_color_u32() -> ImU32;

//-----------------------------------------------------------------------------
/// <summary>
/// The color of an inspector row whose value differs between the selected objects: apart from
/// the accent (selection) and the marks of prefab and material instance overrides.
/// </summary>
//-----------------------------------------------------------------------------
auto get_mixed_value_color() -> ImVec4;

//-----------------------------------------------------------------------------
/// <summary>
/// The color of what is wrong and still works: an inspector row whose value does less than it
/// asks for, the asset of a field that cannot use it. Amber, apart from the red-orange of a
/// mixed value.
/// </summary>
//-----------------------------------------------------------------------------
auto get_warning_color() -> ImVec4;
auto get_warning_color_u32() -> ImU32;

//-----------------------------------------------------------------------------
/// <summary>
/// The color of what does not work: an error a script's help box reports, a failed call. Red,
/// apart from the amber of a warning.
/// </summary>
//-----------------------------------------------------------------------------
auto get_error_color() -> ImVec4;
auto get_error_color_u32() -> ImU32;

//-----------------------------------------------------------------------------
/// <summary>
/// The colors that mark an asset an import writes, such as a model's default material: one
/// while imports still rewrite it, one once it is edited and imports keep it. The inspector
/// and the content browser mark it the same way.
/// </summary>
//-----------------------------------------------------------------------------
auto get_imported_asset_color_u32() -> ImU32;
auto get_edited_import_color_u32() -> ImU32;

//-----------------------------------------------------------------------------
/// <summary>
/// The themes of the editor, in the order the Style window lists them: the neutral ones, the
/// cool ones, the warm ones.
/// </summary>
//-----------------------------------------------------------------------------
enum class theme
{
    unravel_dark,
    graphite,
    charcoal,
    slate,
    midnight,
    amethyst,
    sage,
    amber,
    crimson,
    count
};

//-----------------------------------------------------------------------------
/// <summary>
/// The name the Style window shows for a theme.
/// </summary>
//-----------------------------------------------------------------------------
auto get_theme_name(theme value) -> const char*;

//-----------------------------------------------------------------------------
/// <summary>
/// The theme with the name get_theme_name() gives it; the default one for any other name.
/// </summary>
//-----------------------------------------------------------------------------
auto find_theme(hpp::string_view name) -> theme;

//-----------------------------------------------------------------------------
/// <summary>
/// Replaces every ImGui color and size a theme defines, and takes the accent from it. The
/// result does not depend on the theme that was set before.
/// </summary>
//-----------------------------------------------------------------------------
void set_theme(theme value);

} // namespace imgui_style
