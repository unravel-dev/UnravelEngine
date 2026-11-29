#pragma once

#include <context/context.hpp>
#include <entt/entity/handle.hpp>
#include <math/math.h>

namespace unravel
{

class scene;

/**
 * @brief Makes a terrain ready to sculpt and paint at @p position (its centre) in @p scn: the starter material, whose
 * Terrain Layers node draws the terrain's layers, and four starter layers (Grass, Dirt, Rock, Snow). The first terrain
 * of a project copies the starter files from the editor into app:/data/Terrain/Starter; later ones share them, and a
 * project that never makes a terrain never holds them.
 */
auto create_starter_terrain(rtti::context& ctx, scene& scn, const math::vec3& position) -> entt::handle;

} // namespace unravel
