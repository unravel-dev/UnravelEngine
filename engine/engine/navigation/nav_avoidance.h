#pragma once
#include <engine/engine_export.h>

#include <hpp/optional.hpp>
#include <math/math.h>

#include <cstddef>
#include <vector>

namespace unravel
{

/**
 * @struct nav_velocity_line
 * @brief A half-plane of velocities across x and z: the velocities on the left of the line through @c point along
 * @c direction (a unit vector) are allowed. Optimal reciprocal collision avoidance (ORCA) gives each agent one per
 * neighbour and per wall, and the agent takes the allowed velocity nearest the one it wants.
 */
struct nav_velocity_line
{
    math::vec2 point{0.0f};
    math::vec2 direction{1.0f, 0.0f};
};

/**
 * @brief The velocities that keep an agent clear of a neighbour for @p time_horizon seconds, when each takes its share
 * of the change.
 *
 * @param relative_position The neighbour's position less the agent's, across x and z.
 * @param relative_velocity The agent's velocity less the neighbour's.
 * @param combined_radius The two radii added.
 * @param time_horizon How far ahead a collision counts, in seconds.
 * @param step_time The frame's time: agents that already overlap part within it.
 * @param velocity The agent's velocity.
 * @param share The part of the change the agent takes, from 0 (the neighbour gives way alone) to 1 (the agent does);
 * one half each makes the avoidance reciprocal.
 */
ENGINE_EXPORT auto make_nav_neighbour_line(const math::vec2& relative_position,
                                           const math::vec2& relative_velocity,
                                           float combined_radius,
                                           float time_horizon,
                                           float step_time,
                                           const math::vec2& velocity,
                                           float share) -> nav_velocity_line;

/**
 * @brief The velocities that keep an agent at @p position at least @p radius from the wall from @p a to @p b for
 * @p time_horizon seconds; none when the agent is on the wall's line, where it gives no direction.
 */
ENGINE_EXPORT auto make_nav_wall_line(const math::vec2& position,
                                      const math::vec2& a,
                                      const math::vec2& b,
                                      float radius,
                                      float time_horizon) -> hpp::optional<nav_velocity_line>;

/**
 * @brief The velocity nearest @p preferred, no faster than @p max_speed, that every line allows.
 *
 * The first @p hard_count lines (walls) always hold. When the others cannot all hold, the velocity that breaks the
 * worst of them least is taken: in a dense pack every agent gives way a little rather than stopping.
 */
ENGINE_EXPORT auto solve_nav_velocity(const std::vector<nav_velocity_line>& lines,
                                      size_t hard_count,
                                      float max_speed,
                                      const math::vec2& preferred) -> math::vec2;

} // namespace unravel
