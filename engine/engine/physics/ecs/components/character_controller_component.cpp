#include "character_controller_component.h"
#include <engine/ecs/components/transform_component.h>
#include <engine/physics/ecs/systems/physics_system.h>

#include <numeric>

namespace unravel
{

void character_controller_component::on_create_component(entt::registry& r, entt::entity e)
{
    entt::handle entity(r, e);
    auto& component = entity.get<character_controller_component>();
    component.set_owner(entity);
    component.dirty_.set();
    component.dirty_properties_.set();
}

void character_controller_component::on_destroy_component(entt::registry& r, entt::entity e)
{
}

void character_controller_component::set_radius(float radius)
{
    if(math::epsilonEqual(radius_, radius, math::epsilon<float>()))
    {
        return;
    }
    radius_ = radius;
    on_change_shape();
}

auto stop_at_obstacle(const math::vec3& velocity,
                      const math::vec3& normal,
                      const math::vec3& obstacle_velocity,
                      const math::vec3& blocked_velocity) -> math::vec3
{
    constexpr float smallest_level_part = 1e-3f;
    const math::vec3 level{-normal.x, 0.0f, -normal.z};
    const float level_part = math::length(level);
    if(level_part < smallest_level_part)
    {
        return velocity;
    }
    const math::vec3 into_obstacle = level / level_part;
    const float gives_way = math::max(math::dot(obstacle_velocity, into_obstacle), 0.0f);
    const float blocked = math::max(math::dot(blocked_velocity, into_obstacle), 0.0f);
    return velocity - into_obstacle * math::clamp(math::dot(velocity, into_obstacle) - gives_way, 0.0f, blocked);
}

auto character_controller_component::get_radius() const noexcept -> float
{
    return radius_;
}

void character_controller_component::set_height(float height)
{
    if(math::epsilonEqual(height_, height, math::epsilon<float>()))
    {
        return;
    }
    height_ = height;
    on_change_shape();
}

auto character_controller_component::get_height() const noexcept -> float
{
    return height_;
}

void character_controller_component::set_center(const math::vec3& center)
{
    if(center_ == center)
    {
        return;
    }
    center_ = center;
    on_change_shape();
}

auto character_controller_component::get_center() const noexcept -> const math::vec3&
{
    return center_;
}

void character_controller_component::set_step_height(float step_height)
{
    if(math::epsilonEqual(step_height_, step_height, math::epsilon<float>()))
    {
        return;
    }
    step_height_ = step_height;
    dirty_.set();
    set_property_dirty(character_controller_property::step_height, true);
}

auto character_controller_component::get_step_height() const noexcept -> float
{
    return step_height_;
}

void character_controller_component::set_slope_limit(float slope_limit_degrees)
{
    if(math::epsilonEqual(slope_limit_, slope_limit_degrees, math::epsilon<float>()))
    {
        return;
    }
    slope_limit_ = slope_limit_degrees;
    dirty_.set();
    set_property_dirty(character_controller_property::slope_limit, true);
}

auto character_controller_component::get_slope_limit() const noexcept -> float
{
    return slope_limit_;
}

void character_controller_component::set_skin_width(float skin_width)
{
    if(math::epsilonEqual(skin_width_, skin_width, math::epsilon<float>()))
    {
        return;
    }
    skin_width_ = skin_width;
    dirty_.set();
    set_property_dirty(character_controller_property::skin_width, true);
}

auto character_controller_component::get_skin_width() const noexcept -> float
{
    return skin_width_;
}

void character_controller_component::set_gravity_scale(float scale)
{
    if(math::epsilonEqual(gravity_scale_, scale, math::epsilon<float>()))
    {
        return;
    }
    gravity_scale_ = scale;
    dirty_.set();
    set_property_dirty(character_controller_property::gravity_scale, true);
}

auto character_controller_component::get_gravity_scale() const noexcept -> float
{
    return gravity_scale_;
}

void character_controller_component::set_collision_include_mask(layer_mask mask)
{
    dirty_.set();
    set_property_dirty(character_controller_property::layer, true);
    collision_include_mask_ = mask;
}

auto character_controller_component::get_collision_include_mask() const -> layer_mask
{
    return collision_include_mask_;
}

void character_controller_component::set_collision_exclude_mask(layer_mask mask)
{
    dirty_.set();
    set_property_dirty(character_controller_property::layer, true);
    collision_exclude_mask_ = mask;
}

auto character_controller_component::get_collision_exclude_mask() const -> layer_mask
{
    return collision_exclude_mask_;
}

auto character_controller_component::get_collision_mask() const -> layer_mask
{
    return layer_mask{collision_include_mask_.mask & ~collision_exclude_mask_.mask};
}

void character_controller_component::move(const math::vec3& displacement)
{
    physics_system::move_character(*this, displacement);
}

void character_controller_component::jump(float speed)
{
    physics_system::jump_character(*this, math::vec3{0.0f, speed, 0.0f});
}

void character_controller_component::jump(const math::vec3& velocity)
{
    physics_system::jump_character(*this, velocity);
}

void character_controller_component::apply_impulse(const math::vec3& impulse)
{
    physics_system::apply_impulse_character(*this, impulse);
}

void character_controller_component::set_push_strength(float newtons) noexcept
{
    push_strength_ = math::max(newtons, 0.0f);
}

auto character_controller_component::get_push_strength() const noexcept -> float
{
    return push_strength_;
}

void character_controller_component::set_knockback_friction(float deceleration) noexcept
{
    knockback_friction_ = math::max(deceleration, 0.0f);
}

auto character_controller_component::get_knockback_friction() const noexcept -> float
{
    return knockback_friction_;
}

void character_controller_component::warp(const math::vec3& position)
{
    physics_system::warp_character(*this, position);
}

void character_controller_component::set_terminal_velocity(float speed)
{
    if(math::epsilonEqual(terminal_velocity_, speed, math::epsilon<float>()))
    {
        return;
    }
    terminal_velocity_ = speed;
    dirty_.set();
    set_property_dirty(character_controller_property::movement_params, true);
}

auto character_controller_component::get_terminal_velocity() const noexcept -> float
{
    return terminal_velocity_;
}

void character_controller_component::set_linear_velocity(const math::vec3& velocity)
{
    physics_system::set_character_linear_velocity(*this, velocity);
}

auto character_controller_component::get_linear_velocity() const noexcept -> math::vec3
{
    return velocity_;
}

void character_controller_component::set_linear_damping(float damping)
{
    if(math::epsilonEqual(linear_damping_, damping, math::epsilon<float>()))
    {
        return;
    }
    linear_damping_ = damping;
    dirty_.set();
    set_property_dirty(character_controller_property::movement_params, true);
}

auto character_controller_component::get_linear_damping() const noexcept -> float
{
    return linear_damping_;
}

auto character_controller_component::can_jump() const noexcept -> bool
{
    return grounded_;
}

auto character_controller_component::is_grounded() const noexcept -> bool
{
    return grounded_;
}

auto character_controller_component::get_ground_normal() const noexcept -> const math::vec3&
{
    return ground_.normal;
}

auto character_controller_component::get_ground_entity() const -> entt::handle
{
    return ground_.entity.valid() ? ground_.entity : entt::handle{};
}

auto character_controller_component::get_velocity() const noexcept -> const math::vec3&
{
    return velocity_;
}

void character_controller_component::set_ground(bool grounded, const character_ground& ground) noexcept
{
    grounded_ = grounded;
    ground_ = grounded ? ground : character_ground{};
}

namespace
{
template<typename Velocities>
auto add_up(const Velocities& velocities) -> math::vec3
{
    return std::accumulate(velocities.begin(), velocities.end(), math::vec3{0.0f});
}
} // namespace

auto character_controller_component::get_ground_velocity() const noexcept -> math::vec3
{
    return add_up(ride_.velocities);
}

auto character_controller_component::get_parent_velocity() const noexcept -> math::vec3
{
    return add_up(ride_.parent_velocities);
}

auto character_controller_component::get_leaving_velocity() const noexcept -> math::vec3
{
    return ride_.ground ? add_up(ride_.velocities) - add_up(ride_.parent_velocities) : math::vec3{0.0f};
}

auto character_controller_component::get_ride() noexcept -> character_ride&
{
    return ride_;
}

void character_controller_component::add_approach(const math::vec3& walk, const math::vec3& rest) noexcept
{
    approach_.add_step(walk + rest);
    fall_approach_.add_step(rest);
}

void character_controller_component::meet_surface(const math::vec3& normal,
                                                  const math::vec3& surface_velocity) noexcept
{
    approach_.meet(normal, surface_velocity);
    fall_approach_.meet(normal, surface_velocity);
}

auto character_controller_component::get_approach(const math::vec3& normal) const noexcept -> const approach_motion&
{
    const bool is_ground = normal.y >= math::cos(math::radians(slope_limit_));
    return is_ground ? fall_approach_ : approach_;
}

void character_controller_component::end_ride() noexcept
{
    ride_ = {};
    motion_.shown_ride = {};
}

void character_controller_component::end_knockback_and_ride() noexcept
{
    knockback_ = {};
    approach_ = {};
    fall_approach_ = {};
    end_ride();
}

auto character_controller_component::launch(const math::vec3& velocity) noexcept -> math::vec3
{
    // On ground that falls faster than the jump rises, the character would go down onto it again.
    constexpr float slowest_rise = 1.0f;
    knockback_ = {};
    ride_.is_launched = true;
    math::vec3 launched = velocity + get_leaving_velocity();
    launched.y = math::max(launched.y, math::min(velocity.y, slowest_rise));
    return launched;
}

void character_controller_component::replace_velocity(const math::vec3& velocity) noexcept
{
    knockback_ = {};
    ride_.is_launched = velocity.y > 0.0f;
}

auto character_controller_component::get_kept_velocity(bool is_grounded_now) const noexcept -> math::vec3
{
    const bool has_lost_ground = grounded_ && !is_grounded_now;
    return has_lost_ground && !ride_.is_launched ? get_leaving_velocity() : math::vec3{0.0f};
}

auto character_controller_component::get_knockback() const noexcept -> const math::vec3&
{
    return knockback_;
}

void character_controller_component::set_knockback(const math::vec3& velocity) noexcept
{
    knockback_ = {velocity.x, 0.0f, velocity.z};
}

auto character_controller_component::get_damping_factor(float seconds) const noexcept -> float
{
    const float damping = math::clamp(linear_damping_, 0.0f, 1.0f);
    return damping > 0.0f ? math::pow(1.0f - damping, seconds) : 1.0f;
}

void character_controller_component::slow_knockback(bool grounded, float step_seconds) noexcept
{
    knockback_ *= get_damping_factor(step_seconds);

    const float speed = math::length(knockback_);
    const float slowed_by = grounded ? knockback_friction_ * step_seconds : 0.0f;
    knockback_ = speed > slowed_by ? knockback_ * ((speed - slowed_by) / speed) : math::vec3{0.0f};
}

void character_controller_component::set_velocity_internal(const math::vec3& vel) noexcept
{
    velocity_ = vel;
}

auto character_controller_component::is_dirty(uint8_t id) const noexcept -> bool
{
    return dirty_[id];
}

void character_controller_component::set_dirty(uint8_t id, bool dirty) noexcept
{
    dirty_.set(id, dirty);
    if(!dirty)
    {
        dirty_properties_ = {};
    }
}

auto character_controller_component::is_property_dirty(character_controller_property prop) const noexcept -> bool
{
    return dirty_properties_[static_cast<underlying_t>(prop)];
}

auto character_controller_component::are_any_properties_dirty() const noexcept -> bool
{
    return dirty_properties_.any();
}

void character_controller_component::set_property_dirty(character_controller_property prop, bool dirty) noexcept
{
    dirty_properties_[static_cast<underlying_t>(prop)] = dirty;
}

void character_controller_component::on_change_shape()
{
    dirty_.set();
    set_property_dirty(character_controller_property::shape, true);
}

void character_controller_component::set_interpolate(bool interpolate) noexcept
{
    interpolate_ = interpolate;
}

auto character_controller_component::get_interpolate() const noexcept -> bool
{
    return interpolate_;
}

auto character_controller_component::get_position() const -> math::vec3
{
    const math::vec3 position = get_owner().get<transform_component>().get_position_global();
    const bool is_shown_between_steps = interpolate_ && motion_.is_tracked && position == motion_.shown_position;
    return is_shown_between_steps ? motion_.step_end_position : position;
}

auto character_controller_component::get_motion() noexcept -> character_motion&
{
    return motion_;
}

void character_motion::add_queued_time(float seconds, float max_seconds) noexcept
{
    if(queued_move != math::vec3{0.0f})
    {
        queued_time = math::min(queued_time + seconds, max_seconds);
    }
}

auto character_motion::take_step_move(float step_seconds) noexcept -> math::vec3
{
    if(queued_time <= step_seconds)
    {
        const math::vec3 all = queued_move;
        queued_move = math::vec3{0.0f};
        queued_time = 0.0f;
        return all;
    }
    const math::vec3 share = queued_move * (step_seconds / queued_time);
    queued_move -= share;
    queued_time -= step_seconds;
    return share;
}

} // namespace unravel
