#pragma once
#include <engine/engine_export.h>

#include <engine/ecs/components/basic_component.h>
#include <engine/layers/layer_mask.h>
#include <engine/physics/physics_types.h>
#include <math/math.h>

#include <array>
#include <bitset>

namespace unravel
{

/**
 * @enum character_controller_property
 * @brief Enum for trackable character controller properties.
 */
enum class character_controller_property : uint8_t
{
    shape,
    step_height,
    slope_limit,
    skin_width,
    gravity_scale,
    layer,
    movement_params,
    count
};

/**
 * @struct ride_display
 * @brief How the ground a character stands on moved it on screen in the last frame, and what is left to smooth over of
 *        a change of ground.
 */
struct ride_display
{
    entt::handle ground{};
    /// Something in the way stopped the character on that ground.
    bool is_stopped{false};
    /// The character was drawn where the ground took it since its last step.
    bool is_carried{false};
    /// How far the ground showed the character ahead of where its steps alone would.
    math::vec3 ahead{};
    /// What is left of the jump a change of ground would make in the shown position.
    math::vec3 error{};
};

/**
 * @struct character_motion
 * @brief What fixed_step_runner keeps to show a character between fixed steps, and the moves waiting for them.
 *        Runtime state, not serialized. Only the step positions are shown: a character's rotation is left to scripts.
 */
struct character_motion : stepped_motion
{
    /// Moves waiting for a fixed step, and the game time they span.
    math::vec3 queued_move{};
    float queued_time{};

    ride_display shown_ride{};

    /**
     * @brief Counts a frame's game time for the moves waiting, up to a limit that keeps a slow frame rate from
     *        building a backlog.
     */
    void add_queued_time(float seconds, float max_seconds) noexcept;

    /**
     * @brief Takes the share of the queued moves one fixed step covers.
     *
     * Moves arrive per frame and steps per fixed time: handing a step all that waits gives it one frame's move, then
     * two, and a character shown between steps speeds up and slows down with them. A share by time gives every step
     * of a steady walk the same length.
     */
    auto take_step_move(float step_seconds) noexcept -> math::vec3;
};

/**
 * @struct character_ground
 * @brief What a character stands on after its last fixed step. Runtime state, not serialized.
 */
struct character_ground
{
    /// The entity that owns the surface; empty in the air and for a surface without one.
    entt::handle entity{};
    /// The surface's outward normal; straight up in the air.
    math::vec3 normal{0.0f, 1.0f, 0.0f};
};

/// When fixed_step_runner looks at how a body that carries characters moved. An animation has moved it before the fixed
/// steps, a script in a fixed update, in Update or in LateUpdate: each moves it for a time of its own.
enum class ride_moment : uint8_t
{
    before_steps,
    fixed_update,
    update,
    late_update,
    count
};

/**
 * @struct character_ride
 * @brief The body that carries a character along, and where it was. Runtime state, not serialized.
 *
 * A character goes where the place under its feet goes, turns of the body included. The poses of its last step belong
 * to the ground as that step left it, and are shown moved along with the ground since.
 */
struct character_ride
{
    /// The body stood on after the last step; empty in the air and on what is no body.
    entt::handle ground{};
    /// The simulation moves that body. Any other one goes where its transform is.
    bool is_simulated{false};
    /// Where the last step left the ground and the character.
    body_pose stepped_ground{};
    math::vec3 stepped_position{};
    /// How far the ground takes the character in the running step. The backend carries it out.
    math::vec3 step_move{};
    /// What of that the backend left out in the last step, because something stood in the way.
    math::vec3 stopped_move{};
    /// Where the ground was last seen, and how fast the place under the character moved up to then, by moment.
    body_pose seen_ground{};
    std::array<math::vec3, size_t(ride_moment::count)> velocities{};
    /// The same for the character's parent, which goes on moving a character that left the ground. A parent the
    /// simulation moves does not, the step places the character then.
    body_pose stepped_parent{};
    body_pose seen_parent{};
    std::array<math::vec3, size_t(ride_moment::count)> parent_velocities{};
    /// What moves that parent moves the ground too: the character is where the ground is seen, ahead of its body.
    bool goes_with_parent{false};
    /// A jump or a set velocity already gave the character the speed it leaves the ground with.
    bool is_launched{false};
};

/**
 * @brief What an obstacle leaves of a level velocity: the part that goes into it is no faster than it gives way.
 * @param normal The obstacle's outward normal. Its level part counts.
 * @param obstacle_velocity How the obstacle itself moves, in m/s.
 * @param blocked_velocity How far the character fell short of the speed it was asked for, in m/s. No more is lost, so
 *        a stair it stepped up takes nothing.
 */
auto stop_at_obstacle(const math::vec3& velocity,
                      const math::vec3& normal,
                      const math::vec3& obstacle_velocity,
                      const math::vec3& blocked_velocity) -> math::vec3;

/**
 * @class character_controller_component
 * @brief Component for character controller physics with sweep-based movement.
 *
 * Uses a capsule shape internally. Movement is performed via move(displacement)
 * rather than forces/impulses. Mutually exclusive with physics_component.
 *
 * It shoves dynamic bodies it walks into with at most its push strength. The horizontal part of an impulse is a
 * knockback: it carries the character along beside its walk, slows down on the ground and ends at what it cannot push.
 *
 * The body it stands on carries it along, whatever moves that body, and stays its base when it turns: the character
 * keeps its place there, though not its facing. What stands in the way still stops it. A character that jumps or walks
 * off keeps the speed of the place it left. A body that is teleported leaves the character behind.
 *
 * With interpolation on (the default) the entity's transform is placed between the last two fixed steps every frame,
 * so it trails the character's physics position by at most one step and moves evenly at any frame rate. During a
 * fixed step it holds the physics position. Writing the position, in world or local space, or warping teleports at
 * once; a moving parent carries the character along without losing its travel.
 */
class character_controller_component : public component_crtp<character_controller_component, owned_component>
{
public:
    /**
     * @brief Called when the component is created.
     * @param r The registry containing the component.
     * @param e The entity associated with the component.
     */
    static void on_create_component(entt::registry& r, entt::entity e);

    /**
     * @brief Called when the component is destroyed.
     * @param r The registry containing the component.
     * @param e The entity associated with the component.
     */
    static void on_destroy_component(entt::registry& r, entt::entity e);

    void set_radius(float radius);
    auto get_radius() const noexcept -> float;

    void set_height(float height);
    auto get_height() const noexcept -> float;

    void set_center(const math::vec3& center);
    auto get_center() const noexcept -> const math::vec3&;

    void set_step_height(float step_height);
    auto get_step_height() const noexcept -> float;

    void set_slope_limit(float slope_limit_degrees);
    auto get_slope_limit() const noexcept -> float;

    void set_skin_width(float skin_width);
    auto get_skin_width() const noexcept -> float;

    void set_gravity_scale(float scale);
    auto get_gravity_scale() const noexcept -> float;

    void set_collision_include_mask(layer_mask mask);
    auto get_collision_include_mask() const -> layer_mask;

    void set_collision_exclude_mask(layer_mask mask);
    auto get_collision_exclude_mask() const -> layer_mask;

    auto get_collision_mask() const -> layer_mask;

    /**
     * @brief Queue a collision-constrained displacement. Applied once, spread over the
     *        fixed steps that cover the frames it was queued in; from a fixed update, in
     *        that step. Not re-applied across fixed-step catch-up.
     */
    void move(const math::vec3& displacement);

    /**
     * @brief Trigger a jump straight up with the given speed (m/s).
     * @param speed Initial upward speed; must be > 0.
     */
    void jump(float speed);

    /**
     * @brief Trigger a directional jump. The velocity's magnitude is the jump speed
     *        and its direction is the jump axis.
     * @param velocity World-space jump velocity; must be non-zero.
     */
    void jump(const math::vec3& velocity);

    /**
     * @brief Changes the character's speed at once, by @p impulse in m/s (a character has no mass). The vertical part
     *        lifts it, the horizontal part knocks it back. A jump, a warp or set_linear_velocity ends it.
     */
    void apply_impulse(const math::vec3& impulse);
    void warp(const math::vec3& position);

    /// The most force, in newtons, a walk shoves each dynamic body with. 0 moves none.
    void set_push_strength(float newtons) noexcept;
    auto get_push_strength() const noexcept -> float;

    /// How fast a knockback slows down on the ground, in m/s per second. In the air it keeps its speed.
    void set_knockback_friction(float deceleration) noexcept;
    auto get_knockback_friction() const noexcept -> float;

    void set_terminal_velocity(float speed);
    auto get_terminal_velocity() const noexcept -> float;

    void set_linear_velocity(const math::vec3& velocity);
    auto get_linear_velocity() const noexcept -> math::vec3;

    void set_linear_damping(float damping);
    auto get_linear_damping() const noexcept -> float;

    auto can_jump() const noexcept -> bool;
    auto is_grounded() const noexcept -> bool;
    /// The normal of the ground stood on after the last fixed step; straight up in the air.
    auto get_ground_normal() const noexcept -> const math::vec3&;
    /// The entity stood on after the last fixed step; empty in the air and once it is destroyed.
    auto get_ground_entity() const -> entt::handle;
    auto get_velocity() const noexcept -> const math::vec3&;

    auto is_dirty(uint8_t id) const noexcept -> bool;
    void set_dirty(uint8_t id, bool dirty) noexcept;

    auto is_property_dirty(character_controller_property prop) const noexcept -> bool;
    auto are_any_properties_dirty() const noexcept -> bool;
    void set_property_dirty(character_controller_property prop, bool dirty) noexcept;

    /// Takes what a backend's step found under the character; @p ground counts only while it is grounded.
    void set_ground(bool grounded, const character_ground& ground) noexcept;
    void set_velocity_internal(const math::vec3& vel) noexcept;

    /// How fast what the character stands on carries it, in m/s; zero in the air.
    auto get_ground_velocity() const noexcept -> math::vec3;
    /// How fast a parent moves the character, in m/s, on the ground and in the air alike.
    auto get_parent_velocity() const noexcept -> math::vec3;
    /// The speed the character takes with it as it leaves its ground: the ground's, without what a parent of the
    /// character goes on moving it.
    auto get_leaving_velocity() const noexcept -> math::vec3;
    auto get_ride() noexcept -> character_ride&;
    /// Notes what a step tries to move the character at, in m/s: its own walk, and what a fall and its ground add.
    void add_approach(const math::vec3& walk, const math::vec3& rest) noexcept;
    /// Notes a surface the step met; the next one meets nothing at the speed this one stopped.
    /// @param normal The surface's normal, unit length, toward the character.
    void meet_surface(const math::vec3& normal, const math::vec3& surface_velocity) noexcept;
    /// How the character met a surface with this normal. Ground it can stand on stops a fall, not the walk over it.
    auto get_approach(const math::vec3& normal) const noexcept -> const approach_motion&;
    /// Ends what carried the character, as a teleport does.
    void end_ride() noexcept;
    /// Ends all that moves the character beside its walk: a play, an activation and a warp begin without.
    void end_knockback_and_ride() noexcept;

    /**
     * @brief Launches the character off its ground, as a jump does.
     * @return The velocity it leaves with: the launch and the speed the ground carried it with.
     */
    auto launch(const math::vec3& velocity) noexcept -> math::vec3;
    /// A velocity set from outside replaces the knockback, and an upward one also the speed of the ground it leaves.
    void replace_velocity(const math::vec3& velocity) noexcept;
    /// What a step adds to the velocity of a character that lost its ground in it: the speed that carried it, unless a
    /// launch had it already. Ask before set_ground.
    auto get_kept_velocity(bool is_grounded_now) const noexcept -> math::vec3;

    /// The horizontal speed impulses left the character with, which a backend adds to each step's walk.
    auto get_knockback() const noexcept -> const math::vec3&;
    void set_knockback(const math::vec3& velocity) noexcept;

    /// The share of a velocity the linear damping leaves after @p seconds.
    auto get_damping_factor(float seconds) const noexcept -> float;

    /// Slows the knockback for one fixed step, by the damping and, on the ground, the knockback friction.
    void slow_knockback(bool grounded, float step_seconds) noexcept;

    /**
     * @brief Sets whether the transform is placed between fixed steps every frame.
     */
    void set_interpolate(bool interpolate) noexcept;
    auto get_interpolate() const noexcept -> bool;

    /**
     * @brief Where the last fixed step left the character (entity position, without the center), or where a teleport
     *        placed it since. The transform trails this while interpolating.
     */
    auto get_position() const -> math::vec3;

    auto get_motion() noexcept -> character_motion&;

private:
    void on_change_shape();

    float radius_{0.5f};
    float height_{1.0f};
    math::vec3 center_{};
    float step_height_{0.3f};
    float slope_limit_{45.0f};
    float skin_width_{0.08f};
    float gravity_scale_{1.0f};

    float terminal_velocity_{55.0f};
    float linear_damping_{0.0f};
    float push_strength_{500.0f};
    float knockback_friction_{20.0f};

    layer_mask collision_include_mask_{layer_reserved::everything_layer};
    layer_mask collision_exclude_mask_{layer_reserved::nothing_layer};

    math::vec3 velocity_{};
    math::vec3 knockback_{};
    character_ground ground_{};
    character_ride ride_{};
    approach_motion approach_{};
    /// The same without the character's own walk.
    approach_motion fall_approach_{};
    bool grounded_{false};

    bool interpolate_{true};
    character_motion motion_{};

    using underlying_t = std::underlying_type_t<character_controller_property>;
    std::bitset<static_cast<underlying_t>(character_controller_property::count)> dirty_properties_;
    std::bitset<8> dirty_;
};

} // namespace unravel
