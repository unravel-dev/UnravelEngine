#pragma once
#include <base/basetypes.hpp>
#include <context/context.hpp>
#include <engine/frame_times.h>

#include <engine/physics/backend/physics_backend.h>
#include <engine/physics/ecs/components/character_controller_component.h>
#include <engine/physics/ecs/components/physics_component.h>
#include <engine/physics/physics_types.h>

#include <hpp/optional.hpp>

#include <memory>

namespace unravel
{

/// The length of a fixed step in seconds, and the most of them one frame runs.
struct fixed_step_settings
{
    float step_seconds{};
    int max_steps{};
};

/**
 * @class fixed_step_runner
 * @brief Runs the fixed steps a frame's game time pays for and shows interpolated characters and dynamic bodies
 *        between them.
 *
 * A mover steps at a fixed rate but is seen every frame, and a follow camera reads its transform: left at the last
 * step's pose it stands still for some frames and takes double steps on others. Through the steps its transform holds
 * where it really is, which is what the backend syncs; afterwards it is placed between the last step's two poses, by
 * how far game time has come through the next step. A body is shown turning too; a character's rotation is left to
 * scripts.
 *
 * One rule tells other moves apart, for characters and bodies alike. The runner remembers the pose it drew last, in
 * world space and in the parent's space:
 * - a transform whose pose in its parent's space changed was written (a teleport, a warp, a reset): the mover starts
 *   over there, and the backend places it there;
 * - the same local pose somewhere else was carried by a moving parent: the step poses move along with it, so no
 *   travel is lost, and the backend places the mover at the carried step pose.
 * A character on a moving body is carried by the steps as well, which stop it at walls, and is shown between its step
 * poses moved along with the body since (character_ride).
 * Interpolation that ends leaves the mover at its last step's pose, unless its transform was written since it was
 * drawn.
 */
class fixed_step_runner
{
public:
    /**
     * @brief Advances by a frame's game time.
     * @param frame_seconds The frame's game time, greater than 0.
     * @param step_seconds Length of a fixed step, greater than 0.
     * @param max_steps The most steps one frame runs; game time beyond what they catch up is dropped.
     */
    void advance(rtti::context& ctx, physics_backend& backend, float frame_seconds, float step_seconds, int max_steps);

    /**
     * @brief Shows the characters on a body that moved since the fixed steps where it took them.
     * @param moment Who has moved bodies since the last look.
     * @param frame_seconds The frame's game time.
     */
    void show_riders(rtti::context& ctx, const physics_backend& backend, ride_moment moment, float frame_seconds) const;

    /// Forgets the game time not yet stepped.
    void reset() noexcept;

    /// Whether the fixed update event is running: a move made there belongs to that step alone.
    auto is_in_fixed_update() const noexcept -> bool;

    /// How far game time had come through the next fixed step when the last frame was shown, 0..1: where shown poses
    /// sit between the last two.
    auto get_step_fraction() const noexcept -> float;

private:
    /// Raises the fixed update event, marking the time a move belongs to its step.
    void run_fixed_update(rtti::context& ctx, delta_t step);

    float elapsed_{};
    float step_seconds_{};
    float step_fraction_{};
    bool is_in_fixed_update_{};
};

/**
 * @class physics_system
 * @brief Owns fixed-step simulation and dispatches work to the compile-time physics backend.
 *
 * Casts take any direction and length. The direction is made unit length, so a hit's distance is travel along it,
 * and the length is cut to MAX_QUERY_DISTANCE, which a script's default of infinity reaches. A cast or overlap with a
 * zero or non-finite direction, a non-finite origin, rotation or radius, or a NaN or negative distance hits nothing.
 */
class physics_system
{
public:
    /**
     * @brief Initializes the physics system with the given context.
     * @param ctx The context to initialize with.
     * @return True if initialization was successful, false otherwise.
     */
    auto init(rtti::context& ctx) -> bool;

    /**
     * @brief Deinitializes the physics system with the given context.
     * @param ctx The context to deinitialize.
     * @return True if deinitialization was successful, false otherwise.
     */
    auto deinit(rtti::context& ctx) -> bool;

    static void on_create_component(entt::registry& r, entt::entity e);
    static void on_destroy_component(entt::registry& r, entt::entity e);

    static void apply_explosion_force(physics_component& comp,
                                      float explosion_force,
                                      const math::vec3& explosion_position,
                                      float explosion_radius,
                                      float upwards_modifier,
                                      force_mode mode);

    static void apply_force(physics_component& comp, const math::vec3& force, force_mode mode);
    static void apply_force_at_position(physics_component& comp,
                                        const math::vec3& force,
                                        const math::vec3& position,
                                        force_mode mode);
    static void apply_torque(physics_component& comp, const math::vec3& torque, force_mode mode);
    static void clear_kinematic_velocities(physics_component& comp);
    static void set_body_awake(physics_component& comp, bool awake);

    static void on_create_joint_component(entt::registry& r, entt::entity e);
    static void on_destroy_joint_component(entt::registry& r, entt::entity e);
    static void on_create_ragdoll_component(entt::registry& r, entt::entity e);
    static void on_destroy_ragdoll_component(entt::registry& r, entt::entity e);
    static void on_create_destructible_component(entt::registry& r, entt::entity e);
    static void on_destroy_destructible_component(entt::registry& r, entt::entity e);

    /// World gravity while playing. Outside play it is the project setting, and setting it changes nothing.
    void set_gravity(const math::vec3& gravity);
    auto get_gravity() const -> math::vec3;

    /// The fixed steps in use: the project settings, with what scripts changed for the play session. The step is no
    /// shorter than settings::physics_settings::min_fixed_timestep, and a frame runs at least one.
    auto get_fixed_steps() const -> fixed_step_settings;

    /// Changes the fixed step from the next frame until play ends. Outside play, or given a time that is not positive,
    /// it changes nothing.
    void set_fixed_timestep(float seconds);

    /// Changes the most fixed steps a frame runs from the next frame until play ends. Outside play it changes nothing.
    void set_max_fixed_steps(int steps);

    /// Pushes dynamic bodies away from a point, by the area each turns to it (Box3D's explosion).
    void explode(const math::vec3& center, float radius, float falloff, float impulse_per_area, int layer_mask);

    auto shape_cast(const physics_compound_shape& shape,
                    const math::vec3& origin,
                    const math::quat& rotation,
                    const math::vec3& direction,
                    float max_distance,
                    int layer_mask,
                    bool query_sensors) const -> hpp::optional<raycast_hit>;

    auto shape_cast_all(const physics_compound_shape& shape,
                        const math::vec3& origin,
                        const math::quat& rotation,
                        const math::vec3& direction,
                        float max_distance,
                        int layer_mask,
                        bool query_sensors) const -> physics_vector<raycast_hit>;

    auto shape_overlap(const physics_compound_shape& shape,
                       const math::vec3& origin,
                       const math::quat& rotation,
                       int layer_mask,
                       bool query_sensors) const -> physics_vector<entt::entity>;

    auto get_world_stats() const -> physics_backend::world_stats;

    static void on_create_cc_component(entt::registry& r, entt::entity e);
    static void on_destroy_cc_component(entt::registry& r, entt::entity e);

    static void move_character(character_controller_component& comp, const math::vec3& displacement);
    static void jump_character(character_controller_component& comp, const math::vec3& direction);
    static void apply_impulse_character(character_controller_component& comp, const math::vec3& impulse);
    static void warp_character(character_controller_component& comp, const math::vec3& position);
    static void set_character_linear_velocity(character_controller_component& comp, const math::vec3& velocity);

    auto ray_cast(const math::vec3& origin,
                  const math::vec3& direction,
                  float max_distance,
                  int layer_mask,
                  bool query_sensors) const -> hpp::optional<raycast_hit>;

    auto ray_cast_all(const math::vec3& origin,
                      const math::vec3& direction,
                      float max_distance,
                      int layer_mask,
                      bool query_sensors) const -> physics_vector<raycast_hit>;

    auto sphere_cast(const math::vec3& origin,
                     const math::vec3& direction,
                     float radius,
                     float max_distance,
                     int layer_mask,
                     bool query_sensors) const -> hpp::optional<raycast_hit>;

    auto sphere_cast_all(const math::vec3& origin,
                         const math::vec3& direction,
                         float radius,
                         float max_distance,
                         int layer_mask,
                         bool query_sensors) const -> physics_vector<raycast_hit>;

    auto sphere_overlap(const math::vec3& origin, float radius, int layer_mask, bool query_sensors) const
        -> physics_vector<entt::entity>;

    /**
     * @brief How far game time had come through the next fixed step when the last frame was shown, 0..1: where
     *        interpolated bodies, characters and ragdolls were drawn between their last two step poses.
     */
    auto get_step_fraction() const noexcept -> float;

    /**
     * @brief Draws backend physics debug gizmos for the active world.
     */
    void draw_system_gizmos(rtti::context& ctx, const camera& cam, gfx::dd_raii& dd);

    auto get_backend() -> physics_backend*;
    auto get_backend() const -> const physics_backend*;

    /// The backend of the scene's physics while the simulation runs; null in edit mode or without a physics system.
    static auto find_running_backend(rtti::context& ctx) -> physics_backend*;

private:
    void on_frame_update(rtti::context& ctx, const frame_times& times);
    /// After the scripts' Update: shows the characters on a body it moved where that took them.
    void on_frame_scripts_updated(rtti::context& ctx, const frame_times& times);
    /// After every script: the same for LateUpdate, and shows again the ragdolls whose character a script moved since
    /// the fixed steps.
    void on_frame_late_update(rtti::context& ctx, const frame_times& times);
    void on_play_begin(rtti::context& ctx);
    void on_play_end(rtti::context& ctx);
    void on_pause(rtti::context& ctx);
    void on_resume(rtti::context& ctx);
    /// Drops the game time no step has covered and what scripts set, so the project settings apply again.
    void reset_fixed_steps() noexcept;

    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
    std::unique_ptr<physics_backend> backend_;
    fixed_step_runner step_runner_;
    /// What scripts set for the play session, in place of the project settings.
    hpp::optional<float> script_step_seconds_;
    hpp::optional<int> script_max_steps_;
};

} // namespace unravel
