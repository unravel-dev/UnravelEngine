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

auto get_default_lod_screen_size(uint32_t level) -> float
{
    return level == 0 ? LOD0_SCREEN_SIZE : std::ldexp(LOD1_SCREEN_SIZE, 1 - int(level));
}
} // namespace

auto get_lod_screen_size(const std::vector<float>& own_sizes, uint32_t level, float size_before) -> float
{
    const bool is_set = level < own_sizes.size() && std::isfinite(own_sizes[level]);
    const float size = is_set ? std::max(own_sizes[level], 0.0f) : get_default_lod_screen_size(level);
    return level == 0 ? size : std::min(size, size_before);
}

auto resolve_lod_screen_sizes(const std::vector<float>& own_sizes, uint32_t lod_count) -> std::vector<float>
{
    std::vector<float> sizes(lod_count);
    float size = 0.0f;
    for(uint32_t level = 0; level < lod_count; ++level)
    {
        size = get_lod_screen_size(own_sizes, level, size);
        sizes[level] = size;
    }
    return sizes;
}

} // namespace unravel
