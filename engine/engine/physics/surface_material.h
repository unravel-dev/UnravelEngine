#pragma once

#include <engine/engine_export.h>

#include <engine/assets/asset_handle.h>
#include <engine/physics/physics_material.h>

#include <entt/entity/handle.hpp>
#include <math/math.h>

namespace unravel
{

/**
 * @brief The physics material of an entity's surface at a world point: what a footstep there steps on.
 *
 * A body and a destructible have one material all over. A terrain has that of the layer painted most under the point,
 * or its own where the layer has none.
 *
 * @return An empty handle when none is set, or when the entity's colliders take no material (plants, characters).
 */
ENGINE_EXPORT auto get_surface_material(entt::handle entity, const math::vec3& point) -> asset_handle<physics_material>;

} // namespace unravel
