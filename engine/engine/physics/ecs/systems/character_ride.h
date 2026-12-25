#pragma once
#include <engine/engine_export.h>

#include <engine/physics/ecs/components/character_controller_component.h>
#include <math/math.h>

namespace unravel
{
class physics_backend;
class transform_component;

/// How far, in metres, rounding through a parent's space may put a character off the place it was carried to.
constexpr float RIDE_TOLERANCE = 1e-3f;

/**
 * @brief Notes how fast the ground carries a character, from how far it moved since it was last looked at.
 *
 * A body the simulation moves is asked for its speed instead. One that moved faster than anything is carried, or that
 * a script placed although the simulation moves it, was teleported: the character stays behind. Nor does the ground
 * carry a character whose parent moves it over that ground.
 * @param seconds The game time the ground moved for: a frame's, or a fixed step's in a fixed update.
 */
void look_at_ground(const transform_component& transform,
                    character_controller_component& character,
                    const physics_backend& backend,
                    ride_moment moment,
                    float seconds);

/**
 * @brief Hands a fixed step how far the ground takes a character (character_ride::step_move).
 *
 * A child of its own ground went with it already: it is put back, so the step takes it along and what stands in the way
 * stops it. One that something else moved since its last step was teleported, which ends its ride.
 */
void hand_ride_to_step(transform_component& transform,
                       character_controller_component& character,
                       const physics_backend& backend,
                       float step_seconds);

/// Takes what a character stands on after a fixed step as its ground. The pose its last step began at moves along with
/// the ground that carried it, so the travel between its step poses is its own.
void end_ride_step(const transform_component& transform,
                   character_controller_component& character,
                   const physics_backend& backend);

/// Takes the ground and the character as they are now for where the last step left them: a parent moved the character
/// meanwhile, its step poses included.
void rebase_ride(character_controller_component& character);

/// Whether the character may have to be drawn elsewhere than its steps alone say. False for one on ground that stays.
auto has_ride_to_show(character_controller_component& character) -> bool;

/// How far the ground has taken a character from @p position, a place its last step left it at, since that step.
auto get_ride_lead(character_controller_component& character, const math::vec3& position) -> math::vec3;

/**
 * @brief Keeps a change of ground from showing, for a character shown between steps.
 *
 * A character on a moving body is shown on that body as it is now, and any other one between its last two steps, which
 * is up to a step and a frame behind. A jump, a landing or a wall changes from one to the other: the difference is kept
 * in the shown position, as it is in the air and fading once it stands.
 * @param step_fraction How far game time came through the next step.
 */
void smooth_ride_change(character_controller_component& character,
                        float step_fraction,
                        float step_seconds,
                        float frame_seconds);

} // namespace unravel
