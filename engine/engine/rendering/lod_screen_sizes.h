#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace unravel
{

/// The most levels of detail whose screen sizes are kept beside a mesh or a model.
constexpr uint32_t MAX_KEPT_LOD_SIZES = 8;

/// For each level of detail of a mesh, level 0 first, the screen size below which nobody sees that it is not full detail
/// (get_unseen_error_screen_size); 0 where that is not known.
using lod_unseen_sizes = std::array<float, MAX_KEPT_LOD_SIZES>;

/// The height of a view, in pixels, in which an error of a pixel or more shows. A higher view allows the same share of its
/// height, so it draws no more triangles.
constexpr float UNSEEN_ERROR_VIEW_HEIGHT = 1080.0f;
/// How much the distance most of a simplified surface keeps from full detail weighs against its other errors. A surface that
/// moved leans too, and light shows that from a third of the distance on; a few points that moved farther show no lit patch.
constexpr float COMMON_SHAPE_ERROR_WEIGHT = 3.0f;
/// The error of a cluster, in pixels of a view UNSEEN_ERROR_VIEW_HEIGHT high, that nobody sees: what the levels of detail keep
/// most of their surface within, so a mesh looks the same drawn from either.
constexpr float UNSEEN_CLUSTER_PIXEL_ERROR = 1.0f / COMMON_SHAPE_ERROR_WEIGHT;

/**
 * @brief The screen size below which an error of @p error, a share of the diameter of the bounding sphere, covers less
 * than a pixel of a view UNSEEN_ERROR_VIEW_HEIGHT high. It holds for the side of the sphere closest to the camera, in views of up to
 * 90 degrees. 1 without an error, 0 for one that is no number.
 */
auto get_unseen_error_screen_size(float error) -> float;

/**
 * @brief The screen size at which level of detail @p level takes over from the one before, @p size_before being the
 * size of that one (level 0 reads none). A screen size is the share of a view's height the bounding sphere covers, as a
 * diameter; a level draws from its own size down to the size of the level after it.
 *
 * It is the size @p own_sizes holds for the level. Where the list ends before it or holds no number it is the default
 * one: 1.0, 0.3, then half as much for every level after, or the level's size of @p unseen_sizes where that is larger. A
 * size above the one before is held at that, so the levels always take over in order.
 */
auto get_lod_screen_size(const std::vector<float>& own_sizes,
                         const lod_unseen_sizes& unseen_sizes,
                         uint32_t level,
                         float size_before) -> float;

/// The screen sizes at which @p lod_count levels take over, level 0 first (get_lod_screen_size).
auto resolve_lod_screen_sizes(const std::vector<float>& own_sizes, const lod_unseen_sizes& unseen_sizes, uint32_t lod_count)
    -> std::vector<float>;

} // namespace unravel
