#pragma once
#include <engine/engine_export.h>

#include <engine/assets/asset_handle.h>
#include <engine/foliage/foliage_type.h>
#include <engine/physics/backend/physics_backend.h>

#include <entt/entity/fwd.hpp>
#include <math/math.h>

#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace unravel
{

class foliage_component;
class foliage_store;
class mesh;
class scene;

/// How far past what a body and a plant reach the plant collides, in metres: a body pushed between two updates, or woken
/// and thrown during the steps of one, finds it there. A sleeping body keeps it too: the plants near it collide when
/// something wakes it, and the plant under it is never released.
constexpr float FOLIAGE_COLLISION_MARGIN = 4.0f;
/// How many times the margin a plant keeps its collider once made: a body moving to and fro across the edge does not
/// make and release it every frame.
constexpr float FOLIAGE_COLLISION_KEEP = 2.0f;
/// How far the bodies move, or their reach changes, before the plants that collide are searched for again, in metres:
/// within it every plant that should collide already does.
constexpr float FOLIAGE_COLLISION_MOVE_TOLERANCE = 0.5f;
/// The game time a body's speed is led by, as frames of it: the colliders stand where the body is going before it gets
/// there.
constexpr float FOLIAGE_COLLISION_LEAD_FRAMES = 2.0f;
/// The fewest seconds a body is led by: a fast frame still leads it by a fair share of a frame at 30 frames a second.
constexpr float FOLIAGE_COLLISION_MIN_LEAD_SECONDS = 1.0f / 30.0f;
/// The most seconds a body is led by: a very slow frame does not make a fast body's whole path collide.
constexpr float FOLIAGE_COLLISION_MAX_LEAD_SECONDS = 0.25f;

/// A body plants collide with: where it is in world space, and how far it reaches from there, its lead included.
struct foliage_collision_body
{
    math::vec3 position{0.0f};
    float reach = 0.0f;
};

/// A body that bends plants (foliage_interactors), as an upright capsule in world space: the bottom of its axis, how
/// long the axis is (0 for a ball), how far around the axis it reaches, and what it is from frame to frame (its entity,
/// its kind, and its index among a ragdoll's bodies).
struct foliage_interaction_body
{
    math::vec3 base{0.0f};
    float height = 0.0f;
    float radius = 0.0f;
    uint64_t id = 0;
    /// How far the capsule runs along the ground from @p base (world x and z): a long body's footprint, 0 for others.
    math::vec2 run{0.0f};
    /// Whether its sides are flat (a box's footprint): it reaches no farther up or down than its axis.
    bool is_flat = false;
};

/// What a type's plants collide by: nothing, their trunk's box (mesh::get_trunk_bounds), or the hull of their mesh.
struct foliage_collision_shape
{
    foliage_collision kind = foliage_collision::none;
    math::bbox trunk;
    asset_handle<mesh> hull;
    /// How far the shape reaches from the plant's origin at scale 1, in metres.
    float reach = 0.0f;
    /// The fingerprint of what the shape is made of: its kind, its trunk box or its mesh's hull points.
    uint64_t key = 0;
};

/// A plant that collides: its id, and where its store holds it (its cell's index, and its index there).
struct foliage_colliding_plant
{
    uint32_t id = 0;
    uint32_t cell = 0;
    uint32_t instance = 0;
};

/// The collision shape of @p type, whose mesh is @p mesh_ptr, by the collision it resolves to
/// (get_foliage_type_collision): none without the mesh, and where the mesh's compile found no trunk for a trunk or no
/// hull points for a hull.
ENGINE_EXPORT auto make_foliage_collision_shape(const foliage_type& type, const mesh* mesh_ptr) -> foliage_collision_shape;

/// The collision shapes of @p component's palette into @p shapes, by index, of the types and meshes loaded (the
/// foliage system starts their loads); whether any of them collides. None does while the component's Plants Collide is
/// off.
ENGINE_EXPORT auto resolve_foliage_collision_shapes(const foliage_component& component,
                                                    std::vector<foliage_collision_shape>& shapes) -> bool;

/// The bodies of @p registry that bend plants, where they are drawn, into @p bodies: dynamic and kinematic bodies that
/// are not sensors (a sleeping one counts) and the simulating bodies of ragdolls, one sphere as that ball and any other
/// shapes as the flat-sided capsule along the footprint of the box that holds them, and characters as their upright
/// capsules.
ENGINE_EXPORT void gather_foliage_interaction_bodies(entt::registry& registry,
                                                     std::vector<foliage_interaction_body>& bodies);

/**
 * @brief The plants of @p store, placed by @p world, that collide with @p bodies into @p out, sorted by id: each plant
 * whose type has a shape in @p shapes (by palette index), that density @p density keeps (foliage_thinning_rank) and
 * that @p hidden does not hold (null for none), within FOLIAGE_COLLISION_MARGIN past what a body and the plant reach; a
 * plant in @p held (sorted ids) within FOLIAGE_COLLISION_KEEP margins.
 */
ENGINE_EXPORT void find_foliage_colliding_plants(const foliage_store& store,
                                                 const math::mat4& world,
                                                 const std::vector<foliage_collision_body>& bodies,
                                                 const std::vector<foliage_collision_shape>& shapes,
                                                 float density,
                                                 const std::unordered_set<uint32_t>* hidden,
                                                 const std::vector<uint32_t>& held,
                                                 std::vector<foliage_colliding_plant>& out);

/// The collider of @p plant of @p store, placed by @p world, of @p shape: where it is drawn, turned and scaled.
ENGINE_EXPORT auto make_foliage_collider(const foliage_store& store,
                                         const foliage_colliding_plant& plant,
                                         const math::mat4& world,
                                         const foliage_collision_shape& shape) -> physical_foliage_collider;

/**
 * @class foliage_colliders
 * @brief Gives the plants of a scene's Foliage components colliders only near the bodies that may move (foliage_type::
 * collision): the dynamic bodies, the characters and the simulating bodies of ragdolls. The plants are searched for
 * again only once a body moved; the colliders are made and released through the physics backend by plant id. The rest
 * of a forest costs the physics nothing, and a ray far from every body passes through its plants.
 */
class ENGINE_EXPORT foliage_colliders
{
public:
    /**
     * @brief Brings the colliders of @p scn's Foliage components up to date with its bodies, through @p physics: the
     * plants @p density keeps (the project's Density Scale, times each component's), the bodies led by @p delta
     * seconds of game time. Waits for no asset: a component's plants collide once its types, their meshes and its store
     * are loaded (the foliage system starts their loads when the scene does). No script runs during the update.
     */
    void update(scene& scn, physics_backend& physics, float density, float delta);

    /// Takes the colliders of @p owner's component away at once, through @p physics when given: its component goes.
    void remove(entt::handle owner, physics_backend* physics);

    /// Forgets every component's colliders: the physics world that held them is gone.
    void reset();

private:
    /// A component's colliders: its plants' ids that have them, sorted, and the fingerprints of what they were made
    /// from (where the plants stand and by what they collide; which plants are kept).
    struct component_state
    {
        std::vector<uint32_t> plants;
        uint64_t placement_key = 0;
        uint64_t filter_key = 0;
        /// Where the component stood when its plants were last searched for.
        math::mat4 world{1.0f};
        bool is_searched = false;

        /// Whether the last search still holds: the component stands where it did, keeps the plants @p filter_key says,
        /// and no body moved (@p bodies_moved) since.
        auto is_search_current(const math::mat4& now, uint64_t filter_key_now, bool bodies_moved) const -> bool
        {
            return is_searched && now == world && filter_key_now == filter_key && !bodies_moved;
        }
    };

    /// Whether a body moved, came, went, or changed its reach by FOLIAGE_COLLISION_MOVE_TOLERANCE since the last
    /// search; the bodies then become the searched ones.
    auto have_bodies_moved() -> bool;
    /// Takes the colliders of @p owner's component away plant by plant, through @p physics: its types stopped colliding
    /// or its entity was deactivated.
    void release(entt::handle owner, physics_backend& physics);
    /// Brings @p owner's colliders up to date with the bodies, @p component's plants in @p store colliding by shapes_.
    void update_component(entt::handle owner,
                          const foliage_component& component,
                          const foliage_store& store,
                          physics_backend& physics,
                          float density,
                          bool bodies_moved);

    std::unordered_map<entt::entity, component_state> components_;
    /// This update's bodies, and the ones the plants were last searched for.
    std::vector<foliage_collision_body> bodies_;
    std::vector<foliage_collision_body> searched_bodies_;
    /// Scratch kept between updates: a component's shapes and its plants that collide.
    std::vector<foliage_collision_shape> shapes_;
    std::vector<foliage_colliding_plant> plants_;
};

} // namespace unravel
