#pragma once
#include <engine/engine_export.h>

#include <math/math.h>

namespace unravel
{
class physics_component;
class transform_component;
struct body_pose;

/// Whether something that moved this far in that many seconds of game time was put there, rather than moved.
auto is_teleport(const math::vec3& moved, float seconds) -> bool;

/// Where a transform is in the world.
auto read_pose(const transform_component& transform) -> body_pose;

/// How far something that went from one pose to another takes the place at @p point; exactly nothing when it stood.
auto get_carried_move(const body_pose& from, const body_pose& to, const math::vec3& point) -> math::vec3;

/// Where a pose gets to that goes along with something from one pose to another.
auto get_carried_pose(const body_pose& from, const body_pose& to, const body_pose& pose) -> body_pose;

/// The kinematic body that something goes along with, or nothing: the nearest body above it in the scene that moves.
auto find_kinematic_parent(const transform_component& transform) -> physics_component*;

/// Where the running step has something that does not move by itself: along with the kinematic body it stands below in
/// the scene, which may still be on its way to its transform, or at its own transform without such a body.
auto get_pose_with_kinematic_parent(const transform_component& transform) -> body_pose;

/// Has the next step place a kinematic body and the static bodies below it, which go along with it.
void request_kinematic_sync(transform_component& transform);

/**
 * @brief Looks, once a frame and before its fixed steps, how the transform of a kinematic body moved since.
 *
 * A move spreads over the game time not stepped yet (take_kinematic_step). A teleport does not: the next step puts the
 * body there.
 * @param seconds The frame's game time.
 */
void follow_kinematic_transform(const transform_component& transform, physics_component& body, float seconds);

/**
 * @brief Decides where a fixed step takes a kinematic body (physics_component::get_stepped_pose). Runs after the fixed
 *        update of the step.
 *
 * @param share How much of what is left of a move made between the fixed updates the step pays for, 0..1.
 * @return False for a body that is new or that the fixed update moved, which start_kinematic_step takes on.
 */
auto take_kinematic_step(transform_component& transform, physics_component& body, float share) -> bool;

/**
 * @brief Takes a body that take_kinematic_step left all the way to its transform: its move belongs to this step alone.
 *
 * Below another kinematic body it goes where that one's step has it, so all others take theirs first.
 */
void start_kinematic_step(const transform_component& transform, physics_component& body);

} // namespace unravel
