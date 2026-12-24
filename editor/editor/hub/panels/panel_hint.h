#pragma once

#include <hpp/string_view.hpp>

/// What a panel says in place of its content while it has none.
namespace unravel::panel_hint
{

/// Draws @p title and, muted under it, @p detail, which says how the panel gets content. Both are centered in what is
/// left of the window and wrap at its width.
void draw_centered(hpp::string_view title, hpp::string_view detail);

} // namespace unravel::panel_hint
