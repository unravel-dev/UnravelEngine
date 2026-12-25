#pragma once
#include <engine/engine_export.h>

#include <engine/physics/backend/physics_backend.h>

#include <string>
#include <unordered_set>

namespace unravel
{

/**
 * @class bullet_backend
 * @brief Bullet3 implementation of physics_backend.
 */
class bullet_backend : public physics_backend
{
public:
    void init() override;
    void deinit() override;
    void on_play_begin(rtti::context& ctx) override;
    void on_play_end(rtti::context& ctx) override;
    void on_pause(rtti::context& ctx) override;
    void on_resume(rtti::context& ctx) override;

    void sync_to_physics(rtti::context& ctx, delta_t step_dt) override;
    void simulate(delta_t step_dt) override;
    void sync_from_physics(rtti::context& ctx) override;
    void dispatch_contacts(rtti::context& ctx) override;

    void apply_explosion_force(physics_component& comp,
                               float explosion_force,
                               const math::vec3& explosion_position,
                               float explosion_radius,
                               float upwards_modifier,
                               force_mode mode) override;
    void apply_force(physics_component& comp, const math::vec3& force, force_mode mode) override;
    void apply_force_at_position(physics_component& comp,
                                 const math::vec3& force,
                                 const math::vec3& position,
                                 force_mode mode) override;
    void apply_torque(physics_component& comp, const math::vec3& torque, force_mode mode) override;
    void set_body_awake(physics_component& comp, bool awake) override;

    void set_gravity(const math::vec3& gravity) override;
    auto get_gravity() const -> math::vec3 override;
    void explode(const math::vec3& center, float radius, float falloff, float impulse_per_area, int layer_mask) override;

    /// Spheres only: box and capsule shapes warn once per play and find nothing.
    auto shape_cast(const physics_compound_shape& shape,
                    const math::vec3& origin,
                    const math::quat& rotation,
                    const math::vec3& direction,
                    float max_distance,
                    int layer_mask,
                    bool query_sensors) -> hpp::optional<raycast_hit> override;
    auto shape_cast_all(const physics_compound_shape& shape,
                        const math::vec3& origin,
                        const math::quat& rotation,
                        const math::vec3& direction,
                        float max_distance,
                        int layer_mask,
                        bool query_sensors) -> physics_vector<raycast_hit> override;
    auto shape_overlap(const physics_compound_shape& shape,
                       const math::vec3& origin,
                       const math::quat& rotation,
                       int layer_mask,
                       bool query_sensors) -> physics_vector<entt::entity> override;

    /// Joints and ragdolls are Box3D features: the Bullet backend warns once per play and leaves them out.
    void on_create_joint_component(entt::registry& r, entt::entity e) override;
    void on_destroy_joint_component(entt::registry& r, entt::entity e) override;
    void on_create_ragdoll_component(entt::registry& r, entt::entity e) override;
    void on_destroy_ragdoll_component(entt::registry& r, entt::entity e) override;

    /// Destructibles are solid on Bullet: one static body of their piece hulls that never breaks, with a warning once
    /// per play.
    void on_create_destructible_component(entt::registry& r, entt::entity e) override;
    void on_destroy_destructible_component(entt::registry& r, entt::entity e) override;
    void sync_destructible(entt::handle entity) override;
    auto breaks_destructibles() const -> bool override
    {
        return false;
    }
    /// Nothing breaks on Bullet, so no push carries a body on.
    void carry_on_pusher(std::uint64_t /*body*/, const math::vec3& /*direction*/, float /*speed*/) override
    {
    }

    void set_terrain_colliders(entt::handle entity, const physical_terrain& terrain) override;
    void remove_terrain_colliders(entt::handle entity) override;
    void update_foliage_colliders(entt::handle entity,
                                  const std::vector<physical_foliage_collider>& added,
                                  const std::vector<uint32_t>& removed) override;
    void remove_foliage_colliders(entt::handle entity) override;

    auto get_world_stats() const -> world_stats override;
    void clear_kinematic_velocities(physics_component& comp) override;

    auto ray_cast(const math::vec3& origin,
                  const math::vec3& direction,
                  float max_distance,
                  int layer_mask,
                  bool query_sensors) -> hpp::optional<raycast_hit> override;

    auto ray_cast_all(const math::vec3& origin,
                      const math::vec3& direction,
                      float max_distance,
                      int layer_mask,
                      bool query_sensors) -> physics_vector<raycast_hit> override;

    auto sphere_cast(const math::vec3& origin,
                     const math::vec3& direction,
                     float radius,
                     float max_distance,
                     int layer_mask,
                     bool query_sensors) -> hpp::optional<raycast_hit> override;

    auto sphere_cast_all(const math::vec3& origin,
                         const math::vec3& direction,
                         float radius,
                         float max_distance,
                         int layer_mask,
                         bool query_sensors) -> physics_vector<raycast_hit> override;

    auto sphere_overlap(const math::vec3& origin, float radius, int layer_mask, bool query_sensors)
        -> physics_vector<entt::entity> override;

    void on_create_component(entt::registry& r, entt::entity e) override;
    void on_destroy_component(entt::registry& r, entt::entity e) override;

    void on_create_cc_component(entt::registry& r, entt::entity e) override;
    void on_destroy_cc_component(entt::registry& r, entt::entity e) override;

    void move_character(character_controller_component& comp, const math::vec3& displacement) override;
    void jump_character(character_controller_component& comp, const math::vec3& direction) override;
    void apply_impulse_character(character_controller_component& comp, const math::vec3& impulse) override;
    void warp_character(character_controller_component& comp, const math::vec3& position) override;
    void set_character_linear_velocity(character_controller_component& comp, const math::vec3& velocity) override;

    auto get_point_velocity(const physics_component& comp, const math::vec3& position) const -> math::vec3 override;

    void draw_system_gizmos(rtti::context& ctx, const camera& cam, gfx::dd_raii& dd) override;
    void draw_gizmo(rtti::context& ctx, physics_component& comp, const camera& cam, gfx::dd_raii& dd) override;
    void draw_gizmo(rtti::context& ctx,
                    character_controller_component& comp,
                    const camera& cam,
                    gfx::dd_raii& dd) override;

    static void on_create_active_component(entt::registry& r, entt::entity e);
    static void on_destroy_active_component(entt::registry& r, entt::entity e);

    /**
     * @brief Reports the exits an entity still owes, while it is still whole.
     *
     * Subscribed to scene::on_pre_destroy for the duration of play. Returns after a
     * single integer compare for a body that owes nothing.
     */
    static void on_pre_destroy_entity(entt::registry& r, entt::entity e);
    static void on_destroy_bullet_rigidbody_component(entt::registry& r, entt::entity e);
    static void on_destroy_bullet_cc_component(entt::registry& r, entt::entity e);

private:
    void warn_unsupported(const char* feature) const;
    /// Warns at play start about joints and ragdolls the scene already holds, which Bullet leaves out.
    void warn_unsupported_components(entt::registry& registry);

    mutable std::unordered_set<std::string> warned_;
};

} // namespace unravel
