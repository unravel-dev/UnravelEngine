#include "character_ride.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/physics/backend/physics_backend.h>
#include <engine/physics/ecs/components/physics_component.h>
#include <engine/physics/ecs/systems/kinematic_steps.h>

#include <cmath>

namespace unravel
{
namespace
{
/// How long, in seconds, a change of ground takes to fade to about a third.
constexpr float RIDE_CHANGE_FADE = 0.1f;

/// A step's move shorter than this, in metres, is the noise of a body at rest.
constexpr float SMALLEST_RIDE = 1e-5f;

auto is_ground(entt::handle entity) -> bool
{
    return entity.valid() && entity.all_of<transform_component, physics_component>();
}

/// Where the ground is seen. A step may not have taken it there yet (physics_component::get_stepped_pose).
auto read_ground_pose(entt::handle ground) -> body_pose
{
    return read_pose(ground.get<transform_component>());
}

/// Where what moves a character beside its ground is: nowhere, always, for one without a parent that does.
auto read_parent_pose(const transform_component& transform, const character_ride& ride) -> body_pose
{
    const entt::handle parent = transform.get_parent();
    return parent && !ride.is_simulated ? read_ground_pose(parent) : body_pose{};
}

/// Where the lowest point of a character at a position is.
auto get_feet(const character_controller_component& character, const math::vec3& position) -> math::vec3
{
    const float half_height = math::max(character.get_height() * 0.5f, character.get_radius());
    return position + character.get_center() - math::vec3{0.0f, half_height, 0.0f};
}

/// What is left of a move of the ground once the part something in the way stopped in the last step is taken out.
auto remove_stopped_part(const math::vec3& move, const math::vec3& stopped) -> math::vec3
{
    const float stopped_square = math::dot(stopped, stopped);
    if(stopped_square <= 0.0f)
    {
        return move;
    }
    return move - stopped * math::max(math::dot(move, stopped) / stopped_square, 0.0f);
}

/// How far a body the simulation moves takes a place in the step about to run. A body that falls away is left to the
/// character's own way down: the step may stop that body, and the character would be driven into it.
auto get_simulated_move(entt::handle ground, const physics_backend& backend, const math::vec3& point, float step_seconds)
    -> math::vec3
{
    const auto& body = ground.get<physics_component>();
    // The speed halfway along, which keeps the distance from the axis of a body that turns.
    const math::vec3 halfway = point + backend.get_point_velocity(body, point) * (step_seconds * 0.5f);
    const math::vec3 move = backend.get_point_velocity(body, halfway) * step_seconds;
    return {move.x, math::max(move.y, 0.0f), move.z};
}

/// Whether a ground that moves at one speed goes along with a parent that moves at another.
auto is_moved_along(const math::vec3& ground_velocity, const math::vec3& parent_velocity) -> bool
{
    return math::distance(ground_velocity, parent_velocity) < math::length(parent_velocity) * 0.5f;
}

/// Whether the kinematic body that moves a character moves a ground that has no way of its own.
auto is_moved_by_same_body(const transform_component& transform, entt::handle ground) -> bool
{
    auto* mover = find_kinematic_parent(transform);
    return mover != nullptr && mover->get_kinematic_motion().is_moving &&
           mover == find_kinematic_parent(ground.get<transform_component>());
}

/// Whether what moves the parent of a character moves the ground it came to stand on too.
auto is_ground_of_parent(character_controller_component& character, const physics_backend& backend) -> bool
{
    const auto& ride = character.get_ride();
    const entt::handle owner = character.get_owner();
    const entt::handle parent = owner.get<transform_component>().get_parent();
    const math::vec3 parent_velocity = character.get_parent_velocity();
    if(!parent || ride.is_simulated)
    {
        return false;
    }
    if(transform_component::is_parent_of(ride.ground, owner))
    {
        return true;
    }
    // Under a parent that stands still the ground may have a way of its own.
    if(parent_velocity == math::vec3{0.0f})
    {
        return false;
    }
    const auto& transform = owner.get<transform_component>();
    if(transform_component::is_parent_of(parent, ride.ground) || is_moved_by_same_body(transform, ride.ground))
    {
        return true;
    }
    const math::vec3 feet = get_feet(character, transform.get_position_global());
    const math::vec3 ground_velocity = backend.get_point_velocity(ride.ground.get<physics_component>(), feet);
    return is_moved_along(ground_velocity, parent_velocity);
}

/// How far a parent took the place at @p point on the ground since the last step, nowhere in the air. On ground that
/// goes with the parent that is all of the ground's way, with what the steps still have to take the ground's body.
auto get_parent_lead(character_controller_component& character, const math::vec3& point) -> math::vec3
{
    const auto& ride = character.get_ride();
    if(!ride.ground)
    {
        return math::vec3{0.0f};
    }
    if(ride.goes_with_parent)
    {
        return get_carried_move(ride.stepped_ground, ride.seen_ground, point);
    }
    return get_carried_move(ride.stepped_parent, ride.seen_parent, point);
}

/// How far the ground takes a character in the step about to run. One that a launch takes off it goes on with its parent
/// alone.
auto get_step_ride(character_controller_component& character, const physics_backend& backend, float step_seconds)
    -> math::vec3
{
    const auto& ride = character.get_ride();
    const math::vec3 feet = get_feet(character, ride.stepped_position);
    math::vec3 move =
        get_carried_move(ride.stepped_ground, ride.ground.get<physics_component>().get_stepped_pose(), feet);
    if(ride.is_launched)
    {
        move = get_parent_lead(character, feet);
    }
    else if(ride.is_simulated)
    {
        move = get_simulated_move(ride.ground, backend, feet, step_seconds);
    }
    return math::length(move) < SMALLEST_RIDE ? math::vec3{0.0f} : move;
}

/// Whether something placed the ground elsewhere since it was last seen, instead of moving it there.
auto is_teleported(const character_ride& ride, const math::vec3& moved, float seconds) -> bool
{
    if(ride.is_simulated)
    {
        return ride.ground.get<transform_component>().is_dirty(dirty_ids::physics);
    }
    return is_teleport(moved, seconds);
}

/// Whether a parent moves a character otherwise than its ground does.
auto is_moved_off(const math::vec3& ground_moved, const math::vec3& parent_moved) -> bool
{
    return math::length(parent_moved) > RIDE_TOLERANCE && math::distance(parent_moved, ground_moved) > RIDE_TOLERANCE;
}

/// Takes what a character came to stand on as its ground, or nothing in the air. How fast its parent moves it holds on.
void change_ground(character_ride& ride, entt::handle ground)
{
    const auto parent_velocities = ride.parent_velocities;
    ride = {};
    ride.ground = ground;
    ride.parent_velocities = parent_velocities;
}

/// Keeps up how fast a parent moves a character that has no ground, for the ground it lands on.
void look_at_parent(const transform_component& transform, character_ride& ride, ride_moment moment, float seconds)
{
    const body_pose before = ride.seen_parent;
    change_ground(ride, {});
    ride.seen_parent = read_parent_pose(transform, ride);
    const bool is_seen_first = before == body_pose{};
    const math::vec3 moved = get_carried_move(before, ride.seen_parent, transform.get_position_global());
    const bool is_moved = !is_seen_first && seconds > 0.0f && !is_teleport(moved, seconds);
    ride.parent_velocities[size_t(moment)] = is_moved ? moved / seconds : math::vec3{0.0f};
}

/// A character that came down with its parent went as far along the level as the ground is seen, not only as far as the
/// steps took the ground's body.
void begin_ride(character_controller_component& character, const physics_backend& backend)
{
    auto& ride = character.get_ride();
    ride.goes_with_parent = is_ground_of_parent(character, backend);
    if(!ride.goes_with_parent)
    {
        ride.parent_velocities = {};
        return;
    }
    ride.velocities = ride.parent_velocities;
    const float height = ride.stepped_ground.position.y;
    ride.stepped_ground = ride.seen_ground;
    ride.stepped_ground.position.y = height;
}

/// The body that carries a character: what it stands on, unless the character itself carries that along.
auto find_carrier(character_controller_component& character) -> entt::handle
{
    const entt::handle ground = character.get_ground_entity();
    if(!is_ground(ground) || transform_component::is_parent_of(character.get_owner(), ground))
    {
        return {};
    }
    return ground;
}
} // namespace

void look_at_ground(const transform_component& transform,
                    character_controller_component& character,
                    const physics_backend& backend,
                    ride_moment moment,
                    float seconds)
{
    auto& ride = character.get_ride();
    if(!is_ground(ride.ground))
    {
        look_at_parent(transform, ride, moment, seconds);
        return;
    }
    const math::vec3 feet = get_feet(character, transform.get_position_global());
    const body_pose ground_before = ride.seen_ground;
    const body_pose parent_before = ride.seen_parent;
    ride.seen_ground = read_ground_pose(ride.ground);
    ride.seen_parent = read_parent_pose(transform, ride);
    const math::vec3 moved = get_carried_move(ground_before, ride.seen_ground, feet);
    const math::vec3 parent_moved = get_carried_move(parent_before, ride.seen_parent, feet);
    if(is_teleported(ride, moved, seconds) || is_moved_off(moved, parent_moved))
    {
        ride = {};
        return;
    }
    if(ride.is_simulated)
    {
        ride.velocities = {};
        ride.velocities[size_t(moment)] = backend.get_point_velocity(ride.ground.get<physics_component>(), feet);
        return;
    }
    ride.velocities[size_t(moment)] = seconds > 0.0f ? moved / seconds : math::vec3{0.0f};
    ride.parent_velocities[size_t(moment)] = seconds > 0.0f ? parent_moved / seconds : math::vec3{0.0f};
    if(moved != math::vec3{0.0f} || parent_moved != math::vec3{0.0f})
    {
        ride.goes_with_parent = is_moved_along(moved, parent_moved);
    }
}

void hand_ride_to_step(transform_component& transform,
                       character_controller_component& character,
                       const physics_backend& backend,
                       float step_seconds)
{
    auto& ride = character.get_ride();
    ride.step_move = {};
    ride.stopped_move = {};
    if(!is_ground(ride.ground))
    {
        return;
    }
    const math::vec3 move = get_step_ride(character, backend, step_seconds);
    const math::vec3 moved_already = transform.get_position_global() - ride.stepped_position;
    const math::vec3 parent_move =
        get_carried_move(ride.stepped_parent, ride.seen_parent, get_feet(character, ride.stepped_position));
    const bool is_moved_by_parent =
        parent_move != math::vec3{0.0f} && math::distance(moved_already, parent_move) <= RIDE_TOLERANCE;
    if(ride.goes_with_parent && is_moved_by_parent)
    {
        transform.set_position_global(ride.stepped_position);
    }
    else if(math::length(moved_already) > RIDE_TOLERANCE)
    {
        character.end_ride();
        return;
    }
    ride.step_move = move;
}

void end_ride_step(const transform_component& transform,
                   character_controller_component& character,
                   const physics_backend& backend)
{
    auto& ride = character.get_ride();
    if(ride.step_move != math::vec3{0.0f} && is_ground(ride.ground))
    {
        math::vec3& start = character.get_motion().step_start_position;
        const body_pose ground_now =
            ride.is_launched ? ride.seen_ground : ride.ground.get<physics_component>().get_stepped_pose();
        start += get_carried_move(ride.stepped_ground, ground_now, get_feet(character, start)) - ride.stopped_move;
    }
    const entt::handle ground = find_carrier(character);
    const bool is_ground_new = ground != ride.ground;
    if(is_ground_new)
    {
        change_ground(ride, ground);
    }
    ride.is_simulated = ground && ground.get<physics_component>().get_body_type() == rigidbody_type::dynamic;
    ride.stepped_parent = read_parent_pose(transform, ride);
    ride.seen_parent = ride.stepped_parent;
    if(ground)
    {
        ride.stepped_ground = ground.get<physics_component>().get_stepped_pose();
        ride.seen_ground = read_ground_pose(ground);
    }
    if(ground && is_ground_new)
    {
        begin_ride(character, backend);
    }
    ride.stepped_position = transform.get_position_global();
    ride.step_move = {};
    ride.is_launched = false;
}

void rebase_ride(character_controller_component& character)
{
    auto& ride = character.get_ride();
    if(ride.is_simulated)
    {
        ride.stepped_ground = ride.seen_ground;
    }
    else if(ride.goes_with_parent)
    {
        // The ground went with the parent, and so did the place on its way that the last step left it at.
        ride.stepped_ground = get_carried_pose(ride.stepped_parent, ride.seen_parent, ride.stepped_ground);
    }
    ride.stepped_parent = ride.seen_parent;
    ride.stepped_position = character.get_motion().step_end_position;
}

auto has_ride_to_show(character_controller_component& character) -> bool
{
    const auto& ride = character.get_ride();
    const auto& shown = character.get_motion().shown_ride;
    const bool is_ground_still = !ride.ground || (!ride.is_simulated && ride.seen_ground == ride.stepped_ground);
    return !is_ground_still || shown.is_carried || shown.error != math::vec3{0.0f};
}

auto get_ride_lead(character_controller_component& character, const math::vec3& position) -> math::vec3
{
    const auto& ride = character.get_ride();
    if(!is_ground(ride.ground))
    {
        return math::vec3{0.0f};
    }
    const math::vec3 move =
        get_carried_move(ride.stepped_ground, read_ground_pose(ride.ground), get_feet(character, position));
    return remove_stopped_part(move, ride.stopped_move);
}

void smooth_ride_change(character_controller_component& character,
                        float step_fraction,
                        float step_seconds,
                        float frame_seconds)
{
    auto& motion = character.get_motion();
    auto& shown = motion.shown_ride;
    const auto& ride = character.get_ride();
    const bool is_stopped = ride.stopped_move != math::vec3{0.0f};
    const bool is_ground_new = ride.ground != shown.ground;
    // What a character that left the ground covers between its step poses.
    const math::vec3 step_move =
        remove_stopped_part(character.get_leaving_velocity() * step_seconds, ride.stopped_move);
    if(is_ground_new)
    {
        // The step that landed here began beside the ground: from here on its poses go along with it.
        motion.step_start_position += step_move;
    }
    // A parent moves the character on the ground and in the air alike.
    const math::vec3 parent_lead = get_parent_lead(character, get_feet(character, motion.step_end_position));
    const math::vec3 ahead = get_ride_lead(character, motion.step_end_position) -
                             remove_stopped_part(parent_lead, ride.stopped_move) + step_move * (1.0f - step_fraction);
    if(is_ground_new || is_stopped != shown.is_stopped)
    {
        shown.error += shown.ahead - ahead;
    }
    else if(character.is_grounded() && shown.error != math::vec3{0.0f})
    {
        constexpr float smallest = 1e-4f;
        shown.error *= std::exp(-frame_seconds / RIDE_CHANGE_FADE);
        if(math::length(shown.error) < smallest)
        {
            shown.error = {};
        }
    }
    shown.ground = ride.ground;
    shown.is_stopped = is_stopped;
    shown.ahead = ahead;
}

} // namespace unravel
