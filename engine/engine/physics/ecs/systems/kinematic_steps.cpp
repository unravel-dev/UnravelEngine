#include "kinematic_steps.h"

#include <engine/ecs/components/transform_component.h>
#include <engine/physics/ecs/components/character_controller_component.h>
#include <engine/physics/ecs/components/physics_component.h>

namespace unravel
{
namespace
{
/// Something faster than this, in m/s, was teleported.
constexpr float FASTEST_MOVE = 100.0f;

/// A move seen in less time than this, in seconds, is judged as if it took this long: a script may move a platform
/// while game time stands still.
constexpr float SHORTEST_MOVE_TIME = 0.02f;

/// The cosine of half the largest turn of a frame that counts as a move, 45 degrees.
constexpr float LARGEST_TURN_HALF_COS = 0.92388f;

/// Whether a transform may be elsewhere than when a step last synced it.
auto may_have_moved(const transform_component& transform) -> bool
{
    return transform.is_dirty(dirty_ids::physics);
}

auto is_put_elsewhere(const body_pose& from, const body_pose& to, float seconds) -> bool
{
    return is_teleport(to.position - from.position, seconds) ||
           math::abs(math::dot(from.rotation, to.rotation)) < LARGEST_TURN_HALF_COS;
}

/// The part of a pose that does not change stays exactly as it is: mixing it with itself would not.
auto get_pose_between(const body_pose& from, const body_pose& to, float share) -> body_pose
{
    if(share >= 1.0f)
    {
        return to;
    }
    body_pose pose = to;
    if(from.position != to.position)
    {
        pose.position = math::mix(from.position, to.position, share);
    }
    if(from.rotation != to.rotation)
    {
        pose.rotation = math::normalize(math::slerp(from.rotation, to.rotation, share));
    }
    return pose;
}

/// Whether something in the scene has a way of its own, with all below it, and does not go along with what is above.
auto goes_its_own_way(entt::handle entity) -> bool
{
    if(entity.all_of<character_controller_component>())
    {
        return true;
    }
    const auto* body = entity.try_get<physics_component>();
    return body != nullptr && body->get_body_type() != rigidbody_type::static_body;
}

/// Whether a step takes a body all the way to its transform: one not followed yet, or that the fixed update moved.
auto is_start_due(const transform_component& transform, const kinematic_motion& motion) -> bool
{
    return !motion.is_tracked || (may_have_moved(transform) && read_pose(transform) != motion.seen);
}
} // namespace

auto find_kinematic_parent(const transform_component& transform) -> physics_component*
{
    entt::handle parent = transform.get_parent();
    while(parent && !goes_its_own_way(parent))
    {
        parent = parent.get<transform_component>().get_parent();
    }
    auto* body = parent ? parent.try_get<physics_component>() : nullptr;
    return body != nullptr && body->get_body_type() == rigidbody_type::kinematic ? body : nullptr;
}

auto read_pose(const transform_component& transform) -> body_pose
{
    return {transform.get_position_global(), transform.get_rotation_global()};
}

auto get_carried_move(const body_pose& from, const body_pose& to, const math::vec3& point) -> math::vec3
{
    const math::vec3 moved = to.position - from.position;
    if(from.rotation == to.rotation)
    {
        return moved;
    }
    const math::vec3 arm = point - from.position;
    const math::quat turn = math::normalize(to.rotation * glm::inverse(from.rotation));
    return moved + turn * arm - arm;
}

auto get_carried_pose(const body_pose& from, const body_pose& to, const body_pose& pose) -> body_pose
{
    const math::vec3 position = pose.position + get_carried_move(from, to, pose.position);
    if(from.rotation == to.rotation)
    {
        return {position, pose.rotation};
    }
    return {position, math::normalize(to.rotation * glm::inverse(from.rotation) * pose.rotation)};
}

auto get_pose_with_kinematic_parent(const transform_component& transform) -> body_pose
{
    const body_pose pose = read_pose(transform);
    auto* body = find_kinematic_parent(transform);
    if(body == nullptr)
    {
        return pose;
    }
    const kinematic_motion& motion = body->get_kinematic_motion();
    return get_carried_pose(motion.seen, motion.stepped, pose);
}

void request_kinematic_sync(transform_component& transform)
{
    transform.set_dirty(dirty_ids::physics, true);
    for(const entt::handle child : transform.get_children())
    {
        const bool goes_along = child.valid() && !goes_its_own_way(child);
        if(auto* below = goes_along ? child.try_get<transform_component>() : nullptr)
        {
            request_kinematic_sync(*below);
        }
    }
}

auto is_teleport(const math::vec3& moved, float seconds) -> bool
{
    return math::length(moved) > FASTEST_MOVE * math::max(seconds, SHORTEST_MOVE_TIME);
}

void follow_kinematic_transform(const transform_component& transform, physics_component& body, float seconds)
{
    kinematic_motion& motion = body.get_kinematic_motion();
    if(motion.is_tracked && !may_have_moved(transform))
    {
        motion.is_moving = false;
        return;
    }
    const body_pose pose = read_pose(transform);
    if(!motion.is_tracked || is_put_elsewhere(motion.seen, pose, seconds))
    {
        motion = {pose, pose, true, false};
        return;
    }
    motion.is_moving = pose != motion.seen;
    motion.seen = pose;
}

auto take_kinematic_step(transform_component& transform, physics_component& body, float share) -> bool
{
    kinematic_motion& motion = body.get_kinematic_motion();
    if(is_start_due(transform, motion))
    {
        return false;
    }
    if(motion.stepped == motion.seen)
    {
        return true;
    }
    motion.stepped = get_pose_between(motion.stepped, motion.seen, motion.is_moving ? share : 1.0f);
    // A transform that moved since the last step has the sync of all below it due already.
    if(!may_have_moved(transform))
    {
        request_kinematic_sync(transform);
    }
    return true;
}

void start_kinematic_step(const transform_component& transform, physics_component& body)
{
    kinematic_motion& motion = body.get_kinematic_motion();
    if(!is_start_due(transform, motion))
    {
        return;
    }
    const body_pose pose = read_pose(transform);
    const body_pose stepped = get_pose_with_kinematic_parent(transform);
    motion = {stepped, pose, true, stepped != pose};
}

} // namespace unravel
