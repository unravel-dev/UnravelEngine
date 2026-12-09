#pragma once
#include <engine/engine_export.h>

#include <engine/ecs/components/basic_component.h>
#include <engine/navigation/nav_settings.h>

#include <math/math.h>

#include <cstdint>

namespace unravel
{

/// What a Nav Area does.
enum class nav_area_mode : uint8_t
{
    /// The ground made by this entity's geometry and its children's is of the area.
    mark_geometry,
    /// The ground inside its shape is of the area, whatever made it.
    mark_volume,
    /// This entity's geometry and its children's are left out of the mesh, as if they were not there.
    leave_out,
};

/// The shape of a Nav Area in Mark Volume mode.
enum class nav_area_shape : uint8_t
{
    box,
    /// Upright, standing on its base.
    cylinder,
};

/**
 * @brief Gives ground an area, a kind with a cost, or leaves geometry out of the navigation mesh.
 *
 * Mark Geometry sets the area of the ground this entity and its children make, Mark Volume the area of the ground
 * inside a box or an upright cylinder, and Leave Out drops this entity's geometry and its children's. The area is
 * marked before the mesh keeps its distance from walls, so a Not Walkable area is kept clear of by the agent's radius
 * like a wall.
 */
class ENGINE_EXPORT nav_area_component : public component_crtp<nav_area_component, owned_component>
{
public:
    nav_area_mode mode{nav_area_mode::mark_volume};
    /// The area it gives the ground.
    nav_area_ref area{};
    /// Mark Volume: the shape, its size in metres before the entity's scale (a cylinder's diameter is its size across
    /// x, its height its size along y).
    nav_area_shape shape{nav_area_shape::box};
    math::vec3 size{2.0f, 2.0f, 2.0f};
    /// The agent types it is for: the others' meshes do not see it.
    nav_agent_type_mask agent_types{};
};

} // namespace unravel
