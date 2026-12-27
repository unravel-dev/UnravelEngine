#pragma once

#include <imgui/imgui_internal.h>

#include <initializer_list>

/// What the bars split into colored stretches share (a light's cascades, the levels of detail): their height, the text
/// in a stretch and the grip that drags the boundary between two.
namespace unravel::split_bar
{

/// The height of a bar.
auto get_height() -> float;

/// The width of a boundary's grip.
auto get_grip_width() -> float;

/**
 * @brief Writes the first of @p labels that fits in the middle of @p stretch; nothing where none does.
 * @param color The color of the text, 0 for the light one that a colored stretch takes.
 */
void draw_label(const ImRect& stretch, std::initializer_list<const char*> labels, ImU32 color = 0);

/// What the mouse does with a boundary's grip in this frame.
struct grip_state
{
    /// It is over the grip or holds it.
    bool is_engaged{};
    /// It moves the boundary. A click alone moves nothing, wherever on the grip it lands.
    bool is_dragged{};
    /// It let go of a boundary it moved.
    bool is_drag_finished{};
};

/// The item "##boundary" over @p grip and the boundary's line at @p x, brighter while the mouse is on it. The item
/// stays the last one drawn.
auto draw_grip(const ImRect& grip, float x) -> grip_state;

} // namespace unravel::split_bar
