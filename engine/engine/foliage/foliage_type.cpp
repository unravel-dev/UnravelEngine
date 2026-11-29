#include "foliage_type.h"

#include <algorithm>
#include <cmath>

namespace unravel
{

namespace
{
/// The models' default screen sizes (model.cpp): level 0, level 1, and what each further level takes of the one before.
constexpr float FOLIAGE_LOD0_SCREEN_SIZE = 1.0f;
constexpr float FOLIAGE_LOD1_SCREEN_SIZE = 0.3f;
constexpr float FOLIAGE_LOD_SCREEN_SIZE_FALLOFF = 0.5f;
/// The least share of its pixels a fading plant keeps: a dither of 0 would draw it whole (lod_params.x of 0).
constexpr float FOLIAGE_MIN_FADE = 1.0f / 256.0f;

/// The coarsest level whose screen size still holds @p screen_size, as the models choose (no hysteresis): level 0 for a
/// size above every limit.
auto foliage_find_base_lod(const std::vector<float>& sizes, float screen_size) -> int
{
    for(int lod = int(sizes.size()) - 1; lod >= 0; --lod)
    {
        if(sizes[size_t(lod)] >= screen_size)
        {
            return lod;
        }
    }
    return 0;
}
} // namespace

auto get_default_foliage_lod_screen_sizes(uint32_t lod_count) -> std::vector<float>
{
    std::vector<float> sizes(lod_count);
    for(uint32_t i = 0; i < lod_count; ++i)
    {
        sizes[i] = i == 0 ? FOLIAGE_LOD0_SCREEN_SIZE
                 : i == 1 ? FOLIAGE_LOD1_SCREEN_SIZE
                          : sizes[i - 1] * FOLIAGE_LOD_SCREEN_SIZE_FALLOFF;
    }
    return sizes;
}

void foliage_lod_table::prepare(const foliage_type& type, uint32_t lod_count)
{
    lod_count = std::max(lod_count, 1u);
    screen_sizes = get_default_foliage_lod_screen_sizes(lod_count);
    // The type's own sizes replace the defaults level by level; a size larger than the one before it is held at that.
    for(uint32_t i = 0; i < lod_count && i < type.lod_screen_sizes.size(); ++i)
    {
        const float size = type.lod_screen_sizes[i];
        screen_sizes[i] = std::isfinite(size) ? std::max(size, 0.0f) : screen_sizes[i];
        if(i > 0)
        {
            screen_sizes[i] = std::min(screen_sizes[i], screen_sizes[i - 1]);
        }
    }
    cull_screen_size = std::isfinite(type.cull_screen_size) ? std::clamp(type.cull_screen_size, 0.0f, 1.0f) : 0.01f;
    fade_width = std::isfinite(type.fade_width) ? std::clamp(type.fade_width, 0.0f, 1.0f) : 0.0f;
    this->lod_count = uint8_t(std::min<uint32_t>(lod_count, 255u));
}

auto foliage_lod_table::choose(float screen_size) const -> foliage_lod_choice
{
    foliage_lod_choice choice;
    if(!(screen_size >= cull_screen_size) || screen_sizes.empty())
    {
        return choice;
    }
    // Dithered out over fade_width above the cull size: 1 at its top, 0 at the cull size.
    const float cull_band = cull_screen_size * fade_width;
    const float fade = cull_band > 0.0f ? std::min((screen_size - cull_screen_size) / cull_band, 1.0f) : 1.0f;
    const int base = foliage_find_base_lod(screen_sizes, screen_size);
    if(fade < 1.0f)
    {
        choice.draws[0] = {uint8_t(base), std::max(fade, FOLIAGE_MIN_FADE)};
        choice.count = 1;
        return choice;
    }
    // The boundary between levels j - 1 and j lies at screen_sizes[j]; within half the fade width either side of it the
    // finer level dithers into the coarser one.
    const float half_width = fade_width * 0.5f;
    for(int j = std::max(base, 1); j <= std::min(base + 1, int(screen_sizes.size()) - 1); ++j)
    {
        const float boundary = screen_sizes[size_t(j)];
        const float low = boundary * (1.0f - half_width);
        const float high = boundary * (1.0f + half_width);
        if(high > low && screen_size > low && screen_size < high)
        {
            const float finer = (screen_size - low) / (high - low);
            choice.draws[0] = {uint8_t(j - 1), std::max(finer, FOLIAGE_MIN_FADE)};
            choice.draws[1] = {uint8_t(j), -std::max(1.0f - finer, FOLIAGE_MIN_FADE)};
            choice.count = 2;
            return choice;
        }
    }
    choice.draws[0] = {uint8_t(base), 0.0f};
    choice.count = 1;
    return choice;
}

auto foliage_lod_table::choose_single(float screen_size) const -> int
{
    if(!(screen_size >= cull_screen_size * (1.0f + fade_width * 0.5f)) || screen_sizes.empty())
    {
        return -1;
    }
    return foliage_find_base_lod(screen_sizes, screen_size);
}

} // namespace unravel
