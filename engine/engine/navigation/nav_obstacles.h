#pragma once
#include <engine/engine_export.h>

#include <engine/navigation/nav_volume_build.h>

#include <entt/entity/fwd.hpp>
#include <hpp/uuid.hpp>
#include <math/math.h>

#include <cstdint>
#include <vector>

namespace unravel
{

/**
 * @struct nav_obstacle_marks
 * @brief A Nav Obstacle's shapes as it stands, each a Not Walkable mark of the ground: what a tile rebuild cuts out of
 * the mesh, and what agents steer round while it moves.
 */
struct nav_obstacle_marks
{
    hpp::uuid id;
    /// One per shape: a convex footprint between two heights, or an upright cylinder.
    std::vector<nav_area_mark> marks;
    /// Where the marks reach, in world space; empty without marks.
    math::bbox bounds;
    /// A content hash of the marks: it changes when the obstacle moves.
    uint64_t hash = 0;
};

/**
 * @brief The collider shapes of @p entity and of its children, as navigation sources, leaving out a child with a Nav
 * Obstacle of its own and what is under it: what a From Collider obstacle marks, and what every bake leaves out.
 */
ENGINE_EXPORT void gather_nav_obstacle_colliders(entt::handle entity, std::vector<nav_source>& out);

/**
 * @brief The marks of @p entity's Nav Obstacle where the entity stands: a box or an upright cylinder of the component's
 * size about its centre, or the collider shapes of the entity and its children (From Collider). A collider turned off the
 * vertical marks the box round it; a mesh collider, the box of its bounds. @p entity has a Nav Obstacle and a
 * transform. Main thread: it reads the components.
 */
ENGINE_EXPORT auto get_nav_obstacle_marks(entt::handle entity) -> nav_obstacle_marks;

/**
 * @brief Whether @p lhs and @p rhs stand in the same place within @p tolerance metres: how an obstacle that settles is
 * told from one that moves. Marks of another count or kind differ.
 */
ENGINE_EXPORT auto are_nav_obstacle_marks_near(const nav_obstacle_marks& lhs, const nav_obstacle_marks& rhs, float tolerance)
    -> bool;

/// The outline of @p points across x and z with no point inside it, counter-clockwise: a convex footprint.
ENGINE_EXPORT auto get_nav_convex_outline(std::vector<math::vec2> points) -> std::vector<math::vec2>;

} // namespace unravel
