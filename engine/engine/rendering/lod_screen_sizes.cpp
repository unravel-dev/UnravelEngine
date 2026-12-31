#include "lod_screen_sizes.h"

#include <algorithm>
#include <cmath>

namespace unravel
{
namespace
{
/// The default sizes of levels 0 and 1; every further level has half the size of the one before.
constexpr float LOD0_SCREEN_SIZE = 1.0f;
constexpr float LOD1_SCREEN_SIZE = 0.3f;
/// The share of a view's height an error may cover unseen: a pixel.
constexpr float UNSEEN_VIEW_SHARE = 1.0f / UNSEEN_ERROR_VIEW_HEIGHT;

auto get_default_lod_screen_size(const lod_unseen_sizes& unseen_sizes, uint32_t level) -> float
{
    const float size = level == 0 ? LOD0_SCREEN_SIZE : std::ldexp(LOD1_SCREEN_SIZE, 1 - int(level));
    return level < unseen_sizes.size() ? std::max(size, unseen_sizes[level]) : size;
}
} // namespace

auto get_unseen_error_screen_size(float error) -> float
{
    if(!std::isfinite(error))
    {
        return 0.0f;
    }
    // At a distance d a sphere of radius r has the size r / d in a view of 90 degrees, and its closest side is d - r
    // away. An error of 2 * r * error there covers r * error / (d - r) of the view's height.
    return UNSEEN_VIEW_SHARE / (UNSEEN_VIEW_SHARE + std::max(error, 0.0f));
}

auto get_lod_screen_size(const std::vector<float>& own_sizes,
                         const lod_unseen_sizes& unseen_sizes,
                         uint32_t level,
                         float size_before) -> float
{
    const bool is_set = level < own_sizes.size() && std::isfinite(own_sizes[level]);
    const float size = is_set ? std::max(own_sizes[level], 0.0f) : get_default_lod_screen_size(unseen_sizes, level);
    return level == 0 ? size : std::min(size, size_before);
}

auto resolve_lod_screen_sizes(const std::vector<float>& own_sizes, const lod_unseen_sizes& unseen_sizes, uint32_t lod_count)
    -> std::vector<float>
{
    std::vector<float> sizes(lod_count);
    float size = 0.0f;
    for(uint32_t level = 0; level < lod_count; ++level)
    {
        size = get_lod_screen_size(own_sizes, unseen_sizes, level, size);
        sizes[level] = size;
    }
    return sizes;
}

} // namespace unravel
