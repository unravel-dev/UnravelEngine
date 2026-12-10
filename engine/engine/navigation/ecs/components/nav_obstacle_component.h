#pragma once
#include <engine/engine_export.h>

#include <engine/ecs/components/basic_component.h>

#include <math/math.h>

#include <cstdint>

namespace unravel
{

/// The shape a Nav Obstacle blocks.
enum class nav_obstacle_shape : uint8_t
{
    /// The collider shapes of the entity and its children; a box of the obstacle's size without any.
    from_collider,
    /// A box turned with the entity.
    box,
    /// An upright cylinder standing on its base.
    cylinder,
};

/**
 * @brief Marks something that moves in play and blocks agents: a door, a barricade, a cart.
 *
 * While it moves, agents steer around it. Once it has stood still for Still Time, with Carve When Still, the tiles under
 * it are built again from their voxel cache with its shape left out of the mesh, so paths go around it; when it moves
 * again, they are built back. The volume under it needs Runtime Updates set to Obstacles or Geometry for that; with
 * Runtime Updates Off it is only steered around. Its entity's geometry and its children's are never baked into the
 * mesh: the obstacle stands in for them.
 */
class ENGINE_EXPORT nav_obstacle_component : public component_crtp<nav_obstacle_component, owned_component>
{
public:
    nav_obstacle_shape shape{nav_obstacle_shape::from_collider};
    /// Box and cylinder: the shape's middle, in the entity's space.
    math::vec3 center{0.0f, 0.0f, 0.0f};
    /// Box and cylinder: the size in metres before the entity's scale (a cylinder's diameter is its size across x, its
    /// height its size along y).
    math::vec3 size{1.0f, 1.0f, 1.0f};
    /// Whether it is cut out of the mesh once it stands still.
    bool carve_when_still{true};
    /// How long it stands still before it is cut out, in seconds.
    float still_time{0.5f};
};

} // namespace unravel
