#pragma once

#include "terrain_bake.h"

#include <entt/entity/fwd.hpp>

#include <cstdint>

namespace unravel
{

/**
 * @brief Everything one bake of a terrain needs, taken from its scene on the main thread: the terrain's layout and its
 * modifiers as unprepared work, in the order they apply. Holds copies, nothing that points into the scene, so a bake
 * can run it on another thread while the scene changes.
 */
struct terrain_bake_request
{
    terrain_bake_input input;
    /// A hash of the settings the request was made from, without the contents of the files its modifiers read: two
    /// requests that differ here bake differently; equal ones bake the same while the files stay the same.
    uint64_t signature = 0;
};

/**
 * @brief The bake request of terrain @p terrain of @p registry: the enabled modifiers that shape it
 * (find_modifier_terrain), in the order of their Order value, then of their entity's id. Its input cooks Box3D height fields; a caller whose
 * physics is another sets input.cook_box3d to false. With @p images, its signature follows the images pinned there.
 */
auto make_terrain_bake_request(entt::registry& registry, entt::entity terrain, const terrain_image_cache* images = nullptr)
    -> terrain_bake_request;

/// The terrain of @p registry a modifier at world position @p position shapes: the smallest one whose extent holds it
/// across X and Z; null when none does.
auto find_terrain_under(entt::registry& registry, const math::vec3& position) -> entt::entity;

/**
 * @brief The terrain the modifier of entity @p modifier shapes: the nearest terrain above it in the hierarchy, else the
 * terrain under it (find_terrain_under). A modifier placed under a terrain shapes that one wherever terrains overlap, as
 * a coarse range around a detailed valley does.
 */
auto find_modifier_terrain(entt::registry& registry, entt::entity modifier) -> entt::entity;

} // namespace unravel
