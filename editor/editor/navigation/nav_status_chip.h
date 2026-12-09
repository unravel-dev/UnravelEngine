#pragma once

#include <context/context.hpp>
#include <editor/imgui/integration/imgui.h>

namespace unravel
{

/// What the navigation chip of the Scene view says, or nothing while every volume is ready.
struct nav_chip_text
{
    bool is_shown = false;
    bool is_warning = false;
    /// The share of the tiles built while a build runs, 0 to 1; negative without one.
    float progress = -1.0f;
    std::string text;
    std::string tooltip;
};

/// The chip's text from where the volumes of the scene stand.
auto get_nav_chip_text(rtti::context& ctx) -> nav_chip_text;

/**
 * @brief Draws the navigation chip at the bottom left of @p view while a volume builds, is out of date or has a
 * problem: "Navigation: building 12 of 48 tiles". Returns true when it was clicked: the Navigation window opens.
 */
auto draw_nav_status_chip(rtti::context& ctx, const ImRect& view) -> bool;

} // namespace unravel
