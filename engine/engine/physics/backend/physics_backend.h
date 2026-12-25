#pragma once

#include <engine/engine_export.h>

#include <base/basetypes.hpp>
#include <context/context.hpp>

#include <engine/physics/ecs/components/character_controller_component.h>
#include <engine/physics/ecs/components/destructible_component.h>
#include <engine/physics/ecs/components/joint_component.h>
#include <engine/physics/ecs/components/physics_component.h>
#include <engine/physics/ecs/components/ragdoll_component.h>
#include <engine/physics/physics_types.h>
#include <engine/rendering/camera.h>
#include <engine/terrain/terrain_data.h>
#include <graphics/debugdraw.h>

#include <memory>
#include <vector>

namespace unravel
{

class contact_listener;

/// A terrain's collision: its baked tiles, placed with their first sample at origin, and its surfaces.
struct physical_terrain
{
    std::shared_ptr<const terrain_data> data;
    math::vec3 origin{0.0f};
    /// The surface where no layer has one of its own.
    physics_material material;
    /// Per terrain layer, the surface where that layer is painted most. Empty when no layer has one of its own.
    std::vector<physics_material> layer_materials;

    /// The surface where terrain layer @p layer is painted most: its own, else material.
    auto get_layer_material(uint32_t layer) const -> const physics_material&
    {
        return layer < layer_materials.size() ? layer_materials[layer] : material;
    }
};

/**
 * @brief A plant's static collider (foliage_collision.h): its trunk as a capsule, or its mesh's convex hull, where the
 * plant stands.
 */
struct physical_foliage_collider
{
    /// The plant's id in its Foliage component's store: the key it is taken away by.
    uint32_t id = 0;
    /// Where the plant stands in world space, how it is turned and its uniform scale.
    math::vec3 position{0.0f};
    math::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    float scale = 1.0f;
    /// A trunk: its box in the plant's space at scale 1 (mesh::get_trunk_bounds), the capsule standing in it. Empty for
    /// a hull.
    math::bbox trunk;
    /// A hull: the mesh whose hull points (mesh::get_hull_points) it is made from, once per loaded mesh.
    asset_handle<mesh> hull;
};

/**
 * @class physics_backend
 * @brief Physics engine adapter selected at runtime via create_physics_backend.
 *
 * Owns world lifetime, body creation, queries, and contact dispatch.
 * Fixed-step accumulation and body-type sync policy live in physics_system.
 */
class physics_backend
{
public:
    virtual ~physics_backend() = default;

    virtual void init() = 0;
    virtual void deinit() = 0;

    virtual void on_play_begin(rtti::context& ctx) = 0;
    virtual void on_play_end(rtti::context& ctx) = 0;
    virtual void on_pause(rtti::context& ctx) = 0;
    virtual void on_resume(rtti::context& ctx) = 0;

    /**
     * @brief Push dirty ECS state into the backend for one fixed step.
     * @param step_dt Fixed step length (used for kinematic velocity derivation).
     */
    virtual void sync_to_physics(rtti::context& ctx, delta_t step_dt) = 0;

    /**
     * @brief Advance the backend simulation by exactly one fixed step.
     */
    virtual void simulate(delta_t step_dt) = 0;

    /**
     * @brief Pull dynamic (and other backend-owned) state back into ECS.
     */
    virtual void sync_from_physics(rtti::context& ctx) = 0;

    /**
     * @brief Dispatch enter/exit contact events accumulated during simulate.
     */
    virtual void dispatch_contacts(rtti::context& ctx) = 0;

    /// Has @p listener hear the contacts from the next play on, instead of the scripts. It outlives the plays.
    void set_contact_listener(contact_listener& listener) noexcept;

    virtual void apply_explosion_force(physics_component& comp,
                                       float explosion_force,
                                       const math::vec3& explosion_position,
                                       float explosion_radius,
                                       float upwards_modifier,
                                       force_mode mode) = 0;
    virtual void apply_force(physics_component& comp, const math::vec3& force, force_mode mode) = 0;
    /// Applies a force (or impulse, by @p mode) at a world point, so it also turns the body.
    virtual void apply_force_at_position(physics_component& comp,
                                         const math::vec3& force,
                                         const math::vec3& position,
                                         force_mode mode) = 0;
    virtual void apply_torque(physics_component& comp, const math::vec3& torque, force_mode mode) = 0;
    virtual void clear_kinematic_velocities(physics_component& comp) = 0;
    /// Wakes a dynamic body, or puts it to sleep together with its island: the bodies it touches sleep with it, even
    /// ones that may not fall asleep on their own.
    virtual void set_body_awake(physics_component& comp, bool awake) = 0;

    /// World gravity while playing; the project setting seeds it at play start.
    virtual void set_gravity(const math::vec3& gravity) = 0;
    virtual auto get_gravity() const -> math::vec3 = 0;

    /**
     * @brief Pushes every dynamic body within @p radius of @p center away from it, by the area each one turns to it.
     * @param falloff Distance beyond the radius over which the push fades to nothing.
     * @param impulse_per_area Newton seconds per square meter facing the center; negative pulls in.
     */
    virtual void explode(const math::vec3& center, float radius, float falloff, float impulse_per_area, int layer_mask) = 0;

    /**
     * @brief Sweeps a box, capsule or sphere and returns the first hit. The shape is placed at @p origin turned by
     *        @p rotation; its own center and rotation offset it from there.
     *
     * Every cast takes a unit @p direction and a finite @p max_distance (physics_system sees to both) and reports the
     * contact point, the surface normal and the distance travelled along the direction.
     */
    virtual auto shape_cast(const physics_compound_shape& shape,
                            const math::vec3& origin,
                            const math::quat& rotation,
                            const math::vec3& direction,
                            float max_distance,
                            int layer_mask,
                            bool query_sensors) -> hpp::optional<raycast_hit> = 0;

    /// Like shape_cast, every hit, nearest first.
    virtual auto shape_cast_all(const physics_compound_shape& shape,
                                const math::vec3& origin,
                                const math::quat& rotation,
                                const math::vec3& direction,
                                float max_distance,
                                int layer_mask,
                                bool query_sensors) -> physics_vector<raycast_hit> = 0;

    /// Entities whose shapes touch a box, capsule or sphere placed like a shape cast's start.
    virtual auto shape_overlap(const physics_compound_shape& shape,
                               const math::vec3& origin,
                               const math::quat& rotation,
                               int layer_mask,
                               bool query_sensors) -> physics_vector<entt::entity> = 0;

    virtual auto ray_cast(const math::vec3& origin,
                          const math::vec3& direction,
                          float max_distance,
                          int layer_mask,
                          bool query_sensors) -> hpp::optional<raycast_hit> = 0;

    virtual auto ray_cast_all(const math::vec3& origin,
                              const math::vec3& direction,
                              float max_distance,
                              int layer_mask,
                              bool query_sensors) -> physics_vector<raycast_hit> = 0;

    virtual auto sphere_cast(const math::vec3& origin,
                             const math::vec3& direction,
                             float radius,
                             float max_distance,
                             int layer_mask,
                             bool query_sensors) -> hpp::optional<raycast_hit> = 0;

    virtual auto sphere_cast_all(const math::vec3& origin,
                                 const math::vec3& direction,
                                 float radius,
                                 float max_distance,
                                 int layer_mask,
                                 bool query_sensors) -> physics_vector<raycast_hit> = 0;

    virtual auto sphere_overlap(const math::vec3& origin, float radius, int layer_mask, bool query_sensors)
        -> physics_vector<entt::entity> = 0;

    virtual void on_create_component(entt::registry& r, entt::entity e) = 0;
    virtual void on_destroy_component(entt::registry& r, entt::entity e) = 0;

    virtual void on_create_cc_component(entt::registry& r, entt::entity e) = 0;
    virtual void on_destroy_cc_component(entt::registry& r, entt::entity e) = 0;

    /// Joints are made in the next sync, once their bodies exist.
    virtual void on_create_joint_component(entt::registry& r, entt::entity e) = 0;
    virtual void on_destroy_joint_component(entt::registry& r, entt::entity e) = 0;

    /// Ragdoll bodies are made in the next sync, from the animated pose physics_system captured.
    virtual void on_create_ragdoll_component(entt::registry& r, entt::entity e) = 0;
    virtual void on_destroy_ragdoll_component(entt::registry& r, entt::entity e) = 0;

    /// Destructible bodies are made in the next sync, once the asset has loaded.
    virtual void on_create_destructible_component(entt::registry& r, entt::entity e) = 0;
    virtual void on_destroy_destructible_component(entt::registry& r, entt::entity e) = 0;
    /**
     * @brief Makes the bodies of @p entity's destructible match the islands of its run-time state now: new islands get
     *        bodies moving as the part they broke off, cleared ones lose theirs. Called between steps, after damage
     *        split the object. While playing only.
     */
    virtual void sync_destructible(entt::handle entity) = 0;
    /// Whether the backend breaks destructibles into parts that move. One that does not keeps each whole, as one solid
    /// collider, and nothing damages it.
    virtual auto breaks_destructibles() const -> bool = 0;
    /**
     * @brief Sets the body whose push broke parts off a held destructible moving on with them: at least @p speed meters
     *        per second along @p direction (a unit vector in world space), as the part it pushed gave way. @p body is
     *        the backend's own handle of the body (destructible_damage_request::pusher). Between steps.
     */
    virtual void carry_on_pusher(std::uint64_t body, const math::vec3& direction, float speed) = 0;

    /**
     * @brief Gives @p entity static height-field colliders for @p terrain, one per tile, in place of any it had.
     * While playing only. Holes let bodies through where the backend has them (Box3D); elsewhere they collide.
     */
    virtual void set_terrain_colliders(entt::handle entity, const physical_terrain& terrain) = 0;
    /// Removes the colliders set_terrain_colliders gave @p entity. Contacts with them end at the next step.
    virtual void remove_terrain_colliders(entt::handle entity) = 0;

    /**
     * @brief Takes the colliders of the plants @p removed (by id) of @p entity's Foliage component away, then gives the
     * plants @p added static colliders; a plant of @p added that has one is moved where it says, its shape kept. While
     * playing only. Rays, casts and contacts report @p entity: what touches several of its plants has one contact with
     * it. Sensors do not report plants, which come and go with the bodies near them.
     */
    virtual void update_foliage_colliders(entt::handle entity,
                                          const std::vector<physical_foliage_collider>& added,
                                          const std::vector<uint32_t>& removed) = 0;
    /// Removes every collider update_foliage_colliders gave @p entity.
    virtual void remove_foliage_colliders(entt::handle entity) = 0;

    virtual void move_character(character_controller_component& comp, const math::vec3& displacement) = 0;
    virtual void jump_character(character_controller_component& comp, const math::vec3& direction) = 0;
    virtual void apply_impulse_character(character_controller_component& comp, const math::vec3& impulse) = 0;
    virtual void warp_character(character_controller_component& comp, const math::vec3& position) = 0;
    virtual void set_character_linear_velocity(character_controller_component& comp, const math::vec3& velocity) = 0;

    /// How fast the place of a running body at a world position moves, in m/s; zero for a body that does not run.
    virtual auto get_point_velocity(const physics_component& comp, const math::vec3& position) const -> math::vec3 = 0;

    virtual void draw_system_gizmos(rtti::context& ctx, const camera& cam, gfx::dd_raii& dd) = 0;
    virtual void draw_gizmo(rtti::context& ctx, physics_component& comp, const camera& cam, gfx::dd_raii& dd) = 0;
    virtual void draw_gizmo(rtti::context& ctx,
                            character_controller_component& comp,
                            const camera& cam,
                            gfx::dd_raii& dd) = 0;

    /// Counts of what the running world holds, for tools. A backend that cannot count something reports 0.
    struct world_stats
    {
        int body_count{};
        int awake_body_count{};
        int shape_count{};
        int contact_count{};
        int joint_count{};
        int island_count{};
        /// Milliseconds the last step took.
        float step_ms{};
    };
    /// What the running world holds now; all zero when no world runs.
    virtual auto get_world_stats() const -> world_stats = 0;

protected:
    /// Who hears the contacts: the scripts, unless set_contact_listener named another.
    auto get_contact_listener() const -> contact_listener&;

private:
    contact_listener* contact_listener_{};
};

/**
 * @brief The threads a backend steps a world on, the calling one included: one per performance core but one, at
 * least one; one in the single-threaded mode, where a backend starts no threads.
 */
auto get_physics_worker_count() -> int;

/**
 * @brief Create a physics backend instance.
 * @param type Backend to create. auto_detect resolves to the engine default.
 * @return Backend instance, or nullptr if the type is unavailable in this build.
 */
auto create_physics_backend(physics_backend_type type = physics_backend_type::auto_detect)
    -> std::unique_ptr<physics_backend>;

} // namespace unravel
