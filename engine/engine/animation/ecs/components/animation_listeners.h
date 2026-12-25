#pragma once

namespace unravel
{

/**
 * @struct hears_animation_states
 * @brief Marks an entity whose scripts are told which states the animated entities it answers for enter and leave
 * (find_script_receiver). Without the mark their controllers note nothing.
 */
struct hears_animation_states
{
};

/// Marks an entity whose scripts take the root motion of the animated entities it answers for: the animation system
/// leaves it to them (animation_component::take_root_motion) in place of moving the entity.
struct takes_root_motion
{
};

} // namespace unravel
