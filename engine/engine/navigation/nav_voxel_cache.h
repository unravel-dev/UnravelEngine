#pragma once
#include <engine/engine_export.h>

#include <cstdint>
#include <vector>

struct rcCompactHeightfield;

namespace unravel
{

/**
 * @brief A tile's compact heightfield as it stands before areas are marked and the agent's radius is eroded, compressed.
 *
 * Kept for volumes whose tiles rebuild in play: an obstacle or an area rebuilds its tiles from here and skips
 * gathering and rasterizing, which are most of a tile's build. Holds no pointers, so it reads back on every platform.
 */
ENGINE_EXPORT auto make_nav_voxel_cache(const rcCompactHeightfield& field) -> std::vector<uint8_t>;

/**
 * @brief Restores @p field, freshly made, from @p bytes that make_nav_voxel_cache wrote: the same cells, spans and
 * areas, with no distance field or regions yet.
 * @return False, leaving @p field empty, when the bytes are damaged or were written by another codec.
 */
ENGINE_EXPORT auto read_nav_voxel_cache(const std::vector<uint8_t>& bytes, rcCompactHeightfield& field) -> bool;

} // namespace unravel
