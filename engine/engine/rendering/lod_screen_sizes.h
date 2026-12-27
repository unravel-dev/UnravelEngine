#pragma once

#include <cstdint>
#include <vector>

namespace unravel
{

/**
 * @brief The screen size at which level of detail @p level takes over from the one before, @p size_before being the
 * size of that one (level 0 reads none). A screen size is the share of a view's height the bounding sphere covers, as a
 * diameter; a level draws from its own size down to the size of the level after it.
 *
 * It is the size @p own_sizes holds for the level. Where the list ends before it or holds no number it is the default
 * one: 1.0, 0.3, then half as much for every level after. A size above the one before is held at that, so the levels
 * always take over in order.
 */
auto get_lod_screen_size(const std::vector<float>& own_sizes, uint32_t level, float size_before) -> float;

/// The screen sizes at which @p lod_count levels take over, level 0 first (get_lod_screen_size).
auto resolve_lod_screen_sizes(const std::vector<float>& own_sizes, uint32_t lod_count) -> std::vector<float>;

} // namespace unravel
