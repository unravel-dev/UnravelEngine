#include "box3d_backend.h"
#include "box3d_hull.h"

#include <engine/ecs/components/layer_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/ecs.h>
#include <engine/engine.h>
#include <engine/physics/backend/contact_events.h>
#include <engine/physics/physics_mesh_geometry.h>
#include <engine/terrain/terrain_layers.h>
#include <engine/physics/ecs/components/character_controller_component.h>
#include <engine/physics/ecs/components/destructible_component.h>
#include <engine/physics/ecs/systems/kinematic_steps.h>
#include <engine/profiler/profiler.h>
#include <engine/rendering/mesh.h>
#include <engine/scripting/ecs/systems/script_system.h>
#include <engine/settings/settings.h>

#include <graphics/graphics.h>
#include <logging/logging.h>
#include <math/transform.hpp>

#include <box3d/box3d.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace box3d
{
namespace
{
// --- tuning -----------------------------------------------------------------------

/// How many times a body's own inertia it has around the world axes it may not turn about.
constexpr float frozen_turn_stiffness = 1000.0f;
/// How far, in radians, those axes may turn in the body before that inertia is made for them again: what they carry
/// over to the free axes grows with the square of it.
constexpr float frozen_turn_tolerance = 0.001f;

/// Solver sub-steps per b3World_Step. physics_system already advances the world one
/// fixed step at a time, so the backend never catches up on its own; Box3D sub-steps
/// only subdivide the solver inside that one step (collision runs once per call).
/// Box3D's own recommendation is 4.
constexpr int sub_step_count = 4;
/// Upper bound for the sub-step setting.
constexpr int max_sub_step_count = 16;
/// Tessellation of the cylinder hull. Box3D hulls are capped at 128 vertices.
constexpr int cylinder_hull_sides = 16;
/// Box3D asserts on degenerate half widths; a collapsed axis is clamped to this.
constexpr float min_half_extent = 0.005f;
/// Box3D makes no hull thinner than a thousandth of its longest side: a cylinder keeps this much of it.
constexpr float least_cylinder_thinness = 0.0012f;
/// A box has eight corners.
constexpr int box_corner_count = 8;
/// Below this the entity scale is considered unchanged and shapes are not rebuilt.
constexpr float scale_epsilon = 1e-4f;
/// Generous epsilon for float conversion noise when writing transforms back.
constexpr float transform_sync_epsilon = 0.009f;
/// The same for a character: a slow walk or a slow platform would show anything larger, and one at rest moves by less.
constexpr float character_sync_epsilon = 1e-6f;
/// The most friction two surfaces combine to.
constexpr float max_combined_friction = 10.0f;
/// Inertia per unit mass for a body whose shapes produced no mass (mesh-only bodies):
/// a unit sphere of radius 0.5, 2/5 * r^2.
constexpr float fallback_unit_inertia = 0.1f;
/// Character mover solver.
constexpr int mover_plane_capacity = 16;
constexpr int mover_max_iterations = 4;
constexpr float mover_tolerance = 1e-3f;
/// How far below a character the ground that stopped it may lie: a cast stops a contact slop short of a surface.
constexpr float mover_ground_reach = 0.02f;
/// How much smaller than drawn a destructible's loose part collides, in meters on each side. A part is as large as the
/// hole it leaves by: at its full size it catches on the edges it slides past.
constexpr float loose_part_gap = 0.0005f;
/// The least of its size a loose part keeps along an axis: a splinter is not much wider than its gaps.
constexpr float loose_part_min_size = 0.9f;
/// Ragdoll limbs grip like skin and cloth, and roll to a stop instead of spinning on.
constexpr float ragdoll_friction = 0.7f;
constexpr float ragdoll_rolling_resistance = 0.05f;
/// Wheel steering is a spring towards the steering angle. Box3D's default of 1 Hz cannot turn a loaded tire
/// against the ground's friction, so the wheel stays near straight; at this stiffness it holds the angle and the
/// steering's max torque is what limits it. Critically damped, so it does not overshoot.
constexpr float wheel_steering_hertz = 10.0f;
constexpr float wheel_steering_damping_ratio = 1.0f;
/// Box3D steers a wheel through a term divided by the sine of the angle between its spin and suspension axes, so a
/// wheel turned towards its suspension axis (a chassis moved without its wheels) would make the solver's velocities
/// infinite. A wheel steers only while that angle's cosine stays below this one, of 45 degrees.
constexpr float wheel_steering_max_axis_cosine = 0.7071f;
/// A wheel steers less than a right angle: Box3D's steering term grows without bound towards it.
constexpr float max_steering_degrees = 89.0f;
/// An axis this close to Y (as a cosine) takes X as the helper axis for its perpendiculars instead.
constexpr float helper_axis_max_cosine = 0.9f;
/// Degrees in a whole turn: joint angles wrap at half of it either way.
constexpr float full_turn_degrees = 360.0f;
/// Debug draw sizes.
constexpr float debug_point_half_size = 0.02f;
constexpr float debug_axis_length = 0.25f;

// --- conversions ------------------------------------------------------------------

auto to_b3(const math::vec3& v) -> b3Vec3
{
    return {v.x, v.y, v.z};
}

auto to_b3_pos(const math::vec3& v) -> b3Pos
{
    return b3ToPos(to_b3(v));
}

auto from_b3(const b3Vec3& v) -> math::vec3
{
    return {v.x, v.y, v.z};
}

/// How fast the place of a body at a world point moves.
auto get_point_velocity(b3BodyId body, const math::vec3& point) -> math::vec3
{
    return from_b3(b3Body_GetWorldPointVelocity(body, to_b3_pos(point)));
}

auto from_b3_pos(const b3Pos& p) -> math::vec3
{
    return from_b3(b3ToVec3(p));
}

auto to_b3(const math::quat& q) -> b3Quat
{
    return {{q.x, q.y, q.z}, q.w};
}

auto from_b3(const b3Quat& q) -> math::quat
{
    math::quat r;
    r.x = q.v.x;
    r.y = q.v.y;
    r.z = q.v.z;
    r.w = q.s;
    return r;
}

auto identity_quat() -> b3Quat
{
    return {{0.0f, 0.0f, 0.0f}, 1.0f};
}

auto identity_transform() -> b3Transform
{
    return {b3Vec3_zero, identity_quat()};
}

auto to_bx(const math::vec3& v) -> bx::Vec3
{
    return {v.x, v.y, v.z};
}

auto to_bx_color(b3HexColor color) -> uint32_t
{
    const uint32_t rgb = static_cast<uint32_t>(color);
    const uint32_t r = (rgb >> 16) & 0xFFu;
    const uint32_t g = (rgb >> 8) & 0xFFu;
    const uint32_t b = rgb & 0xFFu;
    return 0xFF000000u | (b << 16) | (g << 8) | r;
}

auto to_b3_type(unravel::rigidbody_type type) -> b3BodyType
{
    switch(type)
    {
        case unravel::rigidbody_type::kinematic:
            return b3_kinematicBody;
        case unravel::rigidbody_type::dynamic:
            return b3_dynamicBody;
        case unravel::rigidbody_type::static_body:
        default:
            return b3_staticBody;
    }
}

// --- entity <-> user data ---------------------------------------------------------

/// Entities ride in shape/body user data offset by one, so a null pointer never
/// aliases entity 0.
auto encode_entity(entt::entity e) -> void*
{
    const auto value = static_cast<uintptr_t>(entt::to_integral(e)) + 1u;
    return reinterpret_cast<void*>(value);
}

auto decode_entity(void* user_data) -> entt::entity
{
    const auto value = reinterpret_cast<uintptr_t>(user_data);
    if(value == 0)
    {
        return entt::null;
    }
    return static_cast<entt::entity>(static_cast<std::underlying_type_t<entt::entity>>(value - 1u));
}

auto entity_from_shape(b3ShapeId shape) -> entt::entity
{
    if(!b3Shape_IsValid(shape))
    {
        return entt::null;
    }
    return decode_entity(b3Shape_GetUserData(shape));
}

// --- filtering --------------------------------------------------------------------

/// Layer masks are 32-bit ints where -1 means everything. Widening through uint32_t
/// keeps the bit pattern instead of sign-extending it.
auto to_filter_bits(int mask) -> uint64_t
{
    return static_cast<uint64_t>(static_cast<uint32_t>(mask));
}

auto make_filter(uint64_t category, uint64_t mask) -> b3Filter
{
    b3Filter filter = b3DefaultFilter();
    filter.categoryBits = category;
    filter.maskBits = mask;
    filter.groupIndex = 0;
    return filter;
}

/// Box3D requires the shape to accept the query as well, so a query carries every
/// category bit and only restricts what it is willing to hit.
auto make_query_filter(int layer_mask) -> b3QueryFilter
{
    b3QueryFilter filter = b3DefaultQueryFilter();
    filter.categoryBits = UINT64_MAX;
    filter.maskBits = to_filter_bits(layer_mask);
    return filter;
}

auto make_query_filter(uint64_t category, uint64_t mask) -> b3QueryFilter
{
    b3QueryFilter filter = b3DefaultQueryFilter();
    filter.categoryBits = category;
    filter.maskBits = mask;
    return filter;
}

// --- material combine -------------------------------------------------------------

constexpr uint64_t combine_bits = 2;
constexpr uint64_t combine_mask = (1u << combine_bits) - 1u;
constexpr uint64_t friction_shift = combine_bits;
constexpr uint64_t restitution_shift = 0;
/// The material of a character. It moves by its own rules, so it slides over what it touches: with friction, one that
/// stands on a body would hold that body in place.
constexpr uint64_t character_material = 1u << (2 * combine_bits);

auto encode_combine_modes(unravel::combine_mode friction, unravel::combine_mode restitution) -> uint64_t
{
    const uint64_t f = (static_cast<uint64_t>(friction) & combine_mask) << friction_shift;
    const uint64_t r = (static_cast<uint64_t>(restitution) & combine_mask) << restitution_shift;
    return f | r;
}

auto decode_friction_combine(uint64_t code) -> unravel::combine_mode
{
    return static_cast<unravel::combine_mode>((code >> friction_shift) & combine_mask);
}

auto decode_restitution_combine(uint64_t code) -> unravel::combine_mode
{
    return static_cast<unravel::combine_mode>((code >> restitution_shift) & combine_mask);
}

/// If both bodies asked for the same mode use it, otherwise fall back to averaging.
auto pick_combine_mode(unravel::combine_mode a, unravel::combine_mode b) -> unravel::combine_mode
{
    return a == b ? a : unravel::combine_mode::average;
}

auto combine_values(float a, float b, unravel::combine_mode mode) -> float
{
    switch(mode)
    {
        case unravel::combine_mode::multiply:
            return a * b;
        case unravel::combine_mode::minimum:
            return std::min(a, b);
        case unravel::combine_mode::maximum:
            return std::max(a, b);
        case unravel::combine_mode::average:
        default:
            return (a + b) * 0.5f;
    }
}

/// World level mixing callbacks. Called from worker threads; pure by design.
auto combined_friction_callback(float friction_a, uint64_t material_a, float friction_b, uint64_t material_b) -> float
{
    if(((material_a | material_b) & character_material) != 0)
    {
        return 0.0f;
    }
    const auto mode = pick_combine_mode(decode_friction_combine(material_a), decode_friction_combine(material_b));
    const float friction = combine_values(friction_a, friction_b, mode);
    return std::clamp(friction, -max_combined_friction, max_combined_friction);
}

auto combined_restitution_callback(float restitution_a, uint64_t material_a, float restitution_b, uint64_t material_b)
    -> float
{
    const auto mode = pick_combine_mode(decode_restitution_combine(material_a), decode_restitution_combine(material_b));
    return combine_values(restitution_a, restitution_b, mode);
}

// --- box3d diagnostics --------------------------------------------------------------

void log_callback(const char* message)
{
    if(is_trying_hull_within_limits())
    {
        return;
    }
    APPLOG_WARNING("box3d: {}", message ? message : "");
}

auto assert_callback(const char* condition, const char* file_name, int line_number) -> int
{
    APPLOG_ERROR("box3d: assertion failed: {} ({}:{})",
                 condition ? condition : "",
                 file_name ? file_name : "",
                 line_number);
    return 1;
}

// --- per entity backend state ---------------------------------------------------------

struct rigidbody
{
    b3BodyId body{};
    std::vector<b3ShapeId> shapes;
    /// Collision meshes referenced by mesh shapes. Box3D holds a pointer, so these live
    /// exactly as long as the shapes do.
    std::vector<b3MeshData*> meshes;
    /// Entity scale currently baked into the shapes.
    math::vec3 shape_scale{1.0f, 1.0f, 1.0f};
    /// Sensor flag currently baked into the shapes.
    bool shapes_are_sensor{false};
    uint64_t category_bits{0};
    uint64_t mask_bits{0};
    /// Last surface material pushed to the shapes, so unchanged materials cost a compare.
    float applied_friction{-1.0f};
    float applied_restitution{-1.0f};
    float applied_rolling_resistance{-1.0f};
    math::vec3 applied_surface_velocity{0.0f};
    uint64_t applied_material_id{UINT64_MAX};
    /// Whether a sync has put the body where its transform says since it was made, changed kind or was enabled
    /// again. Until one has, the pose the body holds is no place it moved from (a new prefab instance is made at the
    /// prefab's own pose and placed after), so a kinematic body is placed at once rather than moved there.
    bool placed{false};
};

/// Holds the center of mass of a dynamic body where it is on its frozen position axes. On the body's entity while one
/// is frozen.
struct position_lock
{
    b3JointId joint{};
};

/// Holds a dynamic body that may turn about some world axes only. On the body's entity while one or two are frozen: a
/// whole rotation Box3D holds itself (b3Body_SetFixedRotation).
struct turn_lock
{
    math::bvec3 frozen{false};
    /// The body's mass without what stiffen_frozen_turn adds around those axes.
    b3MassData mass{};
    /// The axis that is alone in being frozen or free, in the body, as the added inertia was last made for. Zero
    /// before that.
    b3Vec3 stiff_axis{};
    /// The rotation the step began with.
    b3Quat rotation{};
};

/// One surface the mover touched in its last step. Feeds collision events for the
/// character, which the proxy body cannot supply against static or kinematic geometry.
struct mover_contact
{
    entt::entity entity{entt::null};
    b3ShapeId shape{};
    math::vec3 point{};
    /// Outward normal of the touched surface (points at the character).
    math::vec3 normal{};
    float separation{};
    /// As a contact's speed (manifold_point::speed).
    float speed{};
};

struct character_controller
{
    /// Kinematic proxy so sensors detect the character and dynamic bodies collide with it.
    b3BodyId body{};
    b3ShapeId shape{};
    /// Capsule origin (entity position plus the component center).
    math::vec3 position{};
    math::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    math::vec3 velocity{};
    /// Accumulated move() displacement; consumed once per fixed step.
    math::vec3 pending_displacement{};
    float radius{0.5f};
    float half_segment{0.0f};
    uint64_t category_bits{0};
    uint64_t mask_bits{0};
    bool grounded{false};
    /// Set by jump, cleared on landing. Suppresses the step-down snap that would
    /// otherwise pull the character straight back onto the floor.
    bool jumping{false};
    /// The ragdoll on this character's model: the mover walks through its hitboxes.
    entt::entity own_ragdoll{entt::null};
    /// Empty while nobody hears of collisions.
    unravel::physics_vector<mover_contact, mover_plane_capacity> touching;
};

/// The Box3D joint of a joint component, on the joint's entity.
struct joint
{
    b3JointId id{};
    b3BodyId body_a{};
    b3BodyId body_b{};
    /// The joint frames in each body's space, kept so a body made again gets the same joint back.
    b3Transform frame_a{};
    b3Transform frame_b{};
    bool has_frames{false};
    /// Distance joints: the distance between the anchors when the joint was made.
    float length{0.0f};
    float previous_angle{0.0f};
    bool has_previous_angle{false};
};

/// One body of a ragdoll and its joint to the parent body.
struct ragdoll_part
{
    rigidbody body;
    b3JointId joint{};
    b3Transform frame_a{};
    b3Transform frame_b{};
    unravel::ragdoll_joint_type joint_type{unravel::ragdoll_joint_type::ball};
    /// World drive: a kinematic body on the animated pose and the motor joint that pulls the part to it.
    b3BodyId anchor{};
    b3JointId anchor_joint{};
    bool is_dynamic{false};
};

/// The Box3D bodies of a ragdoll component, on the ragdoll's entity.
struct ragdoll
{
    std::vector<ragdoll_part> parts;
    std::vector<b3JointId> filters;
    entt::entity controller{entt::null};
    /// Negative collision group of the ragdoll's bodies when they do not collide with each other.
    int group{0};
};

/**
 * @brief The entity a shape takes part in contacts as: its own, or for a ragdoll body the ragdoll's entity, so
 *        sensors and scripts see one character instead of fifteen bones. Queries still report the bone.
 */
auto contact_entity_from_shape(entt::registry& registry, b3ShapeId shape) -> entt::entity
{
    const entt::entity entity = entity_from_shape(shape);
    if(entity == entt::null)
    {
        return entity;
    }
    const entt::entity owner = decode_entity(b3Body_GetUserData(b3Shape_GetBody(shape)));
    if(owner != entity && registry.valid(owner) && registry.all_of<ragdoll>(owner))
    {
        return owner;
    }
    return entity;
}

// --- world ------------------------------------------------------------------------------

struct destructible_compound;

struct world
{
    b3WorldId id{};
    /// Static body at the origin that joints without a body A hang on.
    b3BodyId ground{};

    struct broken_joint
    {
        entt::entity entity{entt::null};
        math::vec3 force{};
        math::vec3 torque{};
    };
    /// Joints that broke since the last dispatch, reported to scripts with the contacts.
    std::vector<broken_joint> broken_joints;
    /// Last negative collision group handed to a ragdoll.
    int ragdoll_groups{0};
    /// Length of the last step, for joint speeds.
    float last_step_seconds{0.0f};
    /// Bodies whose sleep is off for one step, so the step restarts their count towards sleep; restore_sleep turns it
    /// back on after the step.
    std::vector<b3BodyId> sleep_restores;

    /// A terrain's static bodies, one a tile, and the data whose height fields they read: Box3D keeps a reference to
    /// a height field, so the data lives as long as they do.
    struct terrain_colliders
    {
        std::shared_ptr<const unravel::terrain_data> data;
        std::vector<b3BodyId> bodies;
    };
    std::unordered_map<entt::entity, terrain_colliders> terrains;

    /// A Foliage component's plant colliders (update_foliage_colliders): a static body a plant, by its id.
    std::unordered_map<entt::entity, std::unordered_map<uint32_t, b3BodyId>> foliage;
    /// The convex hull of a mesh plants collide by, and the loaded mesh it was built from: a mesh loaded again is
    /// built again. A null hull for a mesh too flat to collide.
    struct foliage_hull
    {
        std::weak_ptr<unravel::mesh> source;
        b3HullData* hull = nullptr;
    };
    /// The hulls plants collide by, by mesh key. Each plant's shape takes a copy.
    std::unordered_map<std::string, foliage_hull> foliage_hulls;
    /// The whole-object compounds of destructibles, by asset and scale, while a shape uses them.
    std::vector<std::weak_ptr<destructible_compound>> destructible_compounds;

    unravel::contact_events contacts;
    std::vector<b3ContactData> contact_scratch;
    std::vector<b3ShapeId> visitor_scratch;

    bool in_simulate{};

    auto is_valid() const -> bool
    {
        return b3World_IsValid(id);
    }

    /// Calls @p visit with each contact of a body that touches.
    template<typename Visit>
    void each_contact(b3BodyId body, Visit&& visit)
    {
        const int capacity = b3Body_GetContactCapacity(body);
        if(capacity <= 0)
        {
            return;
        }
        contact_scratch.resize(size_t(capacity));
        const int count = b3Body_GetContactData(body, contact_scratch.data(), capacity);
        for(int i = 0; i < count; ++i)
        {
            visit(contact_scratch[size_t(i)]);
        }
    }

    // --- queries ---------------------------------------------------------------------

    struct cast_hit
    {
        b3ShapeId shape{};
        math::vec3 point{};
        math::vec3 normal{};
        float fraction{1.0f};
        /// The surface's user material id, which names a destructible's piece.
        uint64_t material{0};
    };

    struct closest_cast_context
    {
        bool query_sensors{};
        bool has_hit{};
        cast_hit hit{};
    };

    struct all_casts_context
    {
        bool query_sensors{};
        unravel::physics_vector<cast_hit> hits;
    };

    static auto closest_cast_callback(b3ShapeId shape,
                                      b3Pos point,
                                      b3Vec3 normal,
                                      float fraction,
                                      uint64_t material,
                                      int /*triangle*/,
                                      int /*child*/,
                                      void* context) -> float
    {
        auto& ctx = *static_cast<closest_cast_context*>(context);
        if(!ctx.query_sensors && b3Shape_IsSensor(shape))
        {
            return -1.0f;
        }
        ctx.has_hit = true;
        ctx.hit.shape = shape;
        ctx.hit.point = from_b3_pos(point);
        ctx.hit.normal = from_b3(normal);
        ctx.hit.fraction = fraction;
        ctx.hit.material = material;
        return fraction;
    }

    static auto all_casts_callback(b3ShapeId shape,
                                   b3Pos point,
                                   b3Vec3 normal,
                                   float fraction,
                                   uint64_t material,
                                   int /*triangle*/,
                                   int /*child*/,
                                   void* context) -> float
    {
        auto& ctx = *static_cast<all_casts_context*>(context);
        if(!ctx.query_sensors && b3Shape_IsSensor(shape))
        {
            return -1.0f;
        }
        auto& hit = ctx.hits.emplace_back();
        hit.shape = shape;
        hit.point = from_b3_pos(point);
        hit.normal = from_b3(normal);
        hit.fraction = fraction;
        hit.material = material;
        return 1.0f;
    }

    /**
     * @brief What every cast reports: the contact point, the surface normal, and how far the cast travelled along
     *        @p direction (unit length) before it touched. A shape that starts inside another gets no normal from
     *        Box3D; it reports the way back against the cast.
     */
    static auto make_hit(const cast_hit& cast, entt::entity entity, const math::vec3& direction, float max_distance)
        -> unravel::raycast_hit
    {
        unravel::raycast_hit hit;
        hit.entity = entity;
        hit.point = cast.point;
        const float normal_length = math::length(cast.normal);
        hit.normal = normal_length > 0.0f ? cast.normal / normal_length : -direction;
        hit.distance = cast.fraction * max_distance;
        hit.part = decode_destructible_piece(cast.material);
        return hit;
    }

    static auto make_closest_hit(const closest_cast_context& ctx, const math::vec3& direction, float max_distance)
        -> hpp::optional<unravel::raycast_hit>
    {
        const entt::entity entity = ctx.has_hit ? entity_from_shape(ctx.hit.shape) : entt::null;
        if(entity == entt::null)
        {
            return {};
        }
        return make_hit(ctx.hit, entity, direction, max_distance);
    }

    /// The hits of a cast that reports all of them, nearest first.
    static auto make_sorted_hits(all_casts_context& ctx, const math::vec3& direction, float max_distance)
        -> unravel::physics_vector<unravel::raycast_hit>
    {
        std::sort(ctx.hits.begin(),
                  ctx.hits.end(),
                  [](const cast_hit& a, const cast_hit& b)
                  {
                      return a.fraction < b.fraction;
                  });
        unravel::physics_vector<unravel::raycast_hit> hits;
        hits.reserve(ctx.hits.size());
        for(const auto& cast : ctx.hits)
        {
            const entt::entity entity = entity_from_shape(cast.shape);
            if(entity != entt::null)
            {
                hits.push_back(make_hit(cast, entity, direction, max_distance));
            }
        }
        return hits;
    }

    auto ray_cast_closest(const math::vec3& origin,
                          const math::vec3& direction,
                          float max_distance,
                          int layer_mask,
                          bool query_sensors) -> hpp::optional<unravel::raycast_hit>
    {
        if(!is_valid())
        {
            return {};
        }

        closest_cast_context ctx;
        ctx.query_sensors = query_sensors;
        const math::vec3 translation = direction * max_distance;
        b3World_CastRay(id,
                        to_b3_pos(origin),
                        to_b3(translation),
                        make_query_filter(layer_mask),
                        &closest_cast_callback,
                        &ctx);
        return make_closest_hit(ctx, direction, max_distance);
    }

    auto ray_cast_all(const math::vec3& origin,
                      const math::vec3& direction,
                      float max_distance,
                      int layer_mask,
                      bool query_sensors) -> unravel::physics_vector<unravel::raycast_hit>
    {
        if(!is_valid())
        {
            return {};
        }

        all_casts_context ctx;
        ctx.query_sensors = query_sensors;
        const math::vec3 translation = direction * max_distance;
        b3World_CastRay(id,
                        to_b3_pos(origin),
                        to_b3(translation),
                        make_query_filter(layer_mask),
                        &all_casts_callback,
                        &ctx);
        return make_sorted_hits(ctx, direction, max_distance);
    }

    auto sphere_cast_closest(const math::vec3& origin,
                             const math::vec3& direction,
                             float radius,
                             float max_distance,
                             int layer_mask,
                             bool query_sensors) -> hpp::optional<unravel::raycast_hit>
    {
        if(!is_valid())
        {
            return {};
        }

        closest_cast_context ctx;
        ctx.query_sensors = query_sensors;
        const b3Vec3 center = b3Vec3_zero;
        const b3ShapeProxy proxy{&center, 1, radius};
        const math::vec3 translation = direction * max_distance;
        b3World_CastShape(id,
                          to_b3_pos(origin),
                          &proxy,
                          to_b3(translation),
                          make_query_filter(layer_mask),
                          &closest_cast_callback,
                          &ctx);
        return make_closest_hit(ctx, direction, max_distance);
    }

    auto sphere_cast_all(const math::vec3& origin,
                         const math::vec3& direction,
                         float radius,
                         float max_distance,
                         int layer_mask,
                         bool query_sensors) -> unravel::physics_vector<unravel::raycast_hit>
    {
        if(!is_valid())
        {
            return {};
        }

        all_casts_context ctx;
        ctx.query_sensors = query_sensors;
        const b3Vec3 center = b3Vec3_zero;
        const b3ShapeProxy proxy{&center, 1, radius};
        const math::vec3 translation = direction * max_distance;
        b3World_CastShape(id,
                          to_b3_pos(origin),
                          &proxy,
                          to_b3(translation),
                          make_query_filter(layer_mask),
                          &all_casts_callback,
                          &ctx);
        return make_sorted_hits(ctx, direction, max_distance);
    }

    struct overlap_context
    {
        bool query_sensors{};
        unravel::physics_vector<entt::entity> hits;
    };

    static auto overlap_callback(b3ShapeId shape, void* context) -> bool
    {
        auto& ctx = *static_cast<overlap_context*>(context);
        if(!ctx.query_sensors && b3Shape_IsSensor(shape))
        {
            return true;
        }
        const entt::entity entity = entity_from_shape(shape);
        if(entity == entt::null)
        {
            return true;
        }
        // A body with several shapes overlaps several times; report the entity once.
        if(std::find(ctx.hits.begin(), ctx.hits.end(), entity) == ctx.hits.end())
        {
            ctx.hits.push_back(entity);
        }
        return true;
    }

    auto sphere_overlap(const math::vec3& origin, float radius, int layer_mask, bool query_sensors)
        -> unravel::physics_vector<entt::entity>
    {
        if(!is_valid())
        {
            return {};
        }

        overlap_context ctx;
        ctx.query_sensors = query_sensors;
        const b3Vec3 center = b3Vec3_zero;
        const b3ShapeProxy proxy{&center, 1, radius};
        b3World_OverlapShape(id, to_b3_pos(origin), &proxy, make_query_filter(layer_mask), &overlap_callback, &ctx);
        return std::move(ctx.hits);
    }
};

auto create_world() -> world
{
    world result{};

    b3WorldDef def = b3DefaultWorldDef();
    def.gravity = box3d::to_b3(unravel::get_default_gravity());
    def.enableSleep = true;
    def.enableContinuous = true;
    def.frictionCallback = &combined_friction_callback;
    def.restitutionCallback = &combined_restitution_callback;

    // Box3D spins up its own scheduler when no task callbacks are provided. One worker is the calling thread
    // alone: the scheduler starts no threads, as the single-threaded mode needs.
    def.workerCount = static_cast<uint32_t>(std::clamp(unravel::get_physics_worker_count(), 1, B3_MAX_WORKERS));

    result.id = b3CreateWorld(&def);
    if(b3World_IsValid(result.id))
    {
        b3BodyDef ground = b3DefaultBodyDef();
        ground.type = b3_staticBody;
        result.ground = b3CreateBody(result.id, &ground);
    }
    return result;
}

void destroy_world(world& w)
{
    if(w.is_valid())
    {
        b3DestroyWorld(w.id);
    }
    w.id = {};
}

// --- debug draw ----------------------------------------------------------------------

void debug_draw_segment(b3Pos p1, b3Pos p2, b3HexColor color, void* context)
{
    auto& dd = *static_cast<gfx::dd_raii*>(context);
    dd.encoder.setColor(to_bx_color(color));
    dd.encoder.moveTo(to_bx(from_b3_pos(p1)));
    dd.encoder.lineTo(to_bx(from_b3_pos(p2)));
}

void debug_draw_point(b3Pos p, float /*size*/, b3HexColor color, void* context)
{
    auto& dd = *static_cast<gfx::dd_raii*>(context);
    const math::vec3 c = from_b3_pos(p);
    dd.encoder.setColor(to_bx_color(color));
    dd.encoder.moveTo(to_bx(c - math::vec3{debug_point_half_size, 0.0f, 0.0f}));
    dd.encoder.lineTo(to_bx(c + math::vec3{debug_point_half_size, 0.0f, 0.0f}));
    dd.encoder.moveTo(to_bx(c - math::vec3{0.0f, debug_point_half_size, 0.0f}));
    dd.encoder.lineTo(to_bx(c + math::vec3{0.0f, debug_point_half_size, 0.0f}));
    dd.encoder.moveTo(to_bx(c - math::vec3{0.0f, 0.0f, debug_point_half_size}));
    dd.encoder.lineTo(to_bx(c + math::vec3{0.0f, 0.0f, debug_point_half_size}));
}

void debug_draw_transform(b3WorldTransform transform, void* context)
{
    auto& dd = *static_cast<gfx::dd_raii*>(context);
    const math::vec3 p = from_b3_pos(transform.p);
    const math::quat q = from_b3(transform.q);
    const math::vec3 axes[3] = {q * math::vec3{1.0f, 0.0f, 0.0f},
                                q * math::vec3{0.0f, 1.0f, 0.0f},
                                q * math::vec3{0.0f, 0.0f, 1.0f}};
    const uint32_t colors[3] = {0xFF0000FFu, 0xFF00FF00u, 0xFFFF0000u};
    for(int i = 0; i < 3; ++i)
    {
        dd.encoder.setColor(colors[i]);
        dd.encoder.moveTo(to_bx(p));
        dd.encoder.lineTo(to_bx(p + axes[i] * debug_axis_length));
    }
}

void debug_draw_sphere(b3Pos p, float radius, b3HexColor color, float /*alpha*/, void* context)
{
    auto& dd = *static_cast<gfx::dd_raii*>(context);
    dd.encoder.setColor(to_bx_color(color));
    bx::Sphere sphere;
    sphere.center = to_bx(from_b3_pos(p));
    sphere.radius = radius;
    dd.encoder.draw(sphere);
}

void debug_draw_capsule(b3Pos p1, b3Pos p2, float radius, b3HexColor color, float /*alpha*/, void* context)
{
    auto& dd = *static_cast<gfx::dd_raii*>(context);
    dd.encoder.setColor(to_bx_color(color));
    dd.encoder.drawCapsule(to_bx(from_b3_pos(p1)), to_bx(from_b3_pos(p2)), radius);
}

void debug_draw_bounds(b3AABB aabb, b3HexColor color, void* context)
{
    auto& dd = *static_cast<gfx::dd_raii*>(context);
    dd.encoder.setColor(to_bx_color(color));
    dd.encoder.draw(bx::Aabb{to_bx(from_b3(aabb.lowerBound)), to_bx(from_b3(aabb.upperBound))});
}

void debug_draw_box(b3Vec3 extents, b3WorldTransform transform, b3HexColor color, void* context)
{
    auto& dd = *static_cast<gfx::dd_raii*>(context);
    dd.encoder.setColor(to_bx_color(color));
    math::transform local;
    local.set_position(from_b3_pos(transform.p));
    local.set_rotation(from_b3(transform.q));
    // The debug box spans -1..1: Box3D's extents are half widths already.
    local.set_scale(from_b3(extents));
    bx::Obb obb;
    std::copy_n(static_cast<const float*>(local), 16, obb.mtx);
    dd.encoder.draw(obb);
}

void debug_draw_string(b3Pos /*p*/, const char* /*s*/, b3HexColor /*color*/, void* /*context*/)
{
}

auto make_debug_draw(gfx::dd_raii& dd) -> b3DebugDraw
{
    b3DebugDraw draw = b3DefaultDebugDraw();
    draw.DrawSegmentFcn = &debug_draw_segment;
    draw.DrawPointFcn = &debug_draw_point;
    draw.DrawTransformFcn = &debug_draw_transform;
    draw.DrawSphereFcn = &debug_draw_sphere;
    draw.DrawCapsuleFcn = &debug_draw_capsule;
    draw.DrawBoundsFcn = &debug_draw_bounds;
    draw.DrawBoxFcn = &debug_draw_box;
    draw.DrawStringFcn = &debug_draw_string;
    // Shapes are drawn by the gizmos from the components; the world draw only
    // adds what the solver knows: the joints as they hold now.
    draw.drawShapes = false;
    draw.drawJoints = true;
    draw.drawContacts = false;
    draw.drawContactNormals = false;
    draw.drawSleep = false;
    draw.context = &dd;
    return draw;
}

} // namespace
} // namespace box3d

// Free helpers live in the backend namespace. Outside Debug the engine is a unity build:
// anonymous namespaces merge across the concatenated sources, so an unravel-level helper
// here could collide with one of the same name in another file.
namespace box3d
{
namespace
{
using namespace unravel;

const uint8_t system_id = dirty_ids::physics;

auto find_box3d_world() -> box3d::world*
{
    auto& registry = *engine::context().get_cached<ecs>().get_scene().registry;
    return registry.ctx().find<box3d::world>();
}

auto get_layer_bits(entt::handle entity) -> uint64_t
{
    if(const auto* layer = entity.try_get<layer_component>())
    {
        return box3d::to_filter_bits(layer->layers.mask);
    }
    return box3d::to_filter_bits(layer_reserved::default_layer);
}

/// Whether the speed @p entity meets others at is used: its collisions are heard, or it is a destructible that impacts
/// damage. Box3D measures it only where one of the two shapes has hit events on.
auto needs_contact_speed(entt::handle entity, bool is_heard) -> bool
{
    const auto* breaks = entity.try_get<destructible_component>();
    return is_heard || (breaks != nullptr && breaks->get_impact_damage());
}

/// What every shape of @p entity is made with, whatever body it goes on.
auto make_shape_def(entt::handle entity, const b3Filter& filter) -> b3ShapeDef
{
    b3ShapeDef def = b3DefaultShapeDef();
    def.userData = box3d::encode_entity(entity.entity());
    def.filter = filter;
    // Needed on sensors so they scan, and on everything else so sensors can see it.
    def.enableSensorEvents = true;
    // Contacts are folded from the touching set each step; the event buffers are unused.
    def.enableContactEvents = false;
    def.enableHitEvents = needs_contact_speed(entity, entity.all_of<unravel::hears_collisions>());
    // The backend applies the mass itself once a body has its shapes.
    def.updateBodyMass = false;
    return def;
}

void wake_up(box3d::rigidbody& body)
{
    if(b3Body_IsValid(body.body))
    {
        b3Body_SetAwake(body.body, true);
    }
}

auto max_abs_component(const math::vec3& v) -> float
{
    return std::max({std::abs(v.x), std::abs(v.y), std::abs(v.z)});
}

/// Box3D rejects mesh scale components that are very small; keep the sign, clamp the
/// magnitude.
auto safe_mesh_scale(const math::vec3& s) -> b3Vec3
{
    const auto fix = [](float v)
    {
        const float magnitude = std::max(std::abs(v), B3_MIN_SCALE);
        return v < 0.0f ? -magnitude : magnitude;
    };
    return {fix(s.x), fix(s.y), fix(s.z)};
}

// --- collision mesh extraction --------------------------------------------------------

struct submesh_geometry
{
    std::vector<b3Vec3> points;
    std::vector<int32_t> indices;
    bool clockwise{false};
};

/**
 * @brief Extracts one submesh as an indexed triangle list in body-local space (for_each_physics_mesh_geometry): the
 * submesh node transform and the shape center are baked in, mirroring what the renderer applies.
 */
template<typename Visitor>
void for_each_submesh_geometry(const physics_mesh_shape& shape, Visitor&& visitor)
{
    const auto mesh_ref = shape.mesh_asset.get();
    if(!mesh_ref)
    {
        return;
    }

    submesh_geometry geometry;
    for_each_physics_mesh_geometry(*mesh_ref,
                                   shape.center,
                                   [&](physics_mesh_geometry& source)
                                   {
                                       geometry.points.clear();
                                       geometry.points.reserve(source.points.size());
                                       for(const auto& point : source.points)
                                       {
                                           geometry.points.push_back(box3d::to_b3(point));
                                       }
                                       geometry.indices.swap(source.indices);
                                       geometry.clockwise = source.clockwise;
                                       visitor(geometry);
                                   });
}

// --- shape creation -----------------------------------------------------------------------

struct shape_build_context
{
    box3d::world& world;
    box3d::rigidbody& body;
    b3ShapeDef def;
    math::vec3 scale;
};

void add_shape(shape_build_context& ctx, b3ShapeId shape)
{
    if(B3_IS_NON_NULL(shape))
    {
        ctx.body.shapes.push_back(shape);
    }
}

/// Corner @p index (0..7) of a box with @p half widths: each bit of the index picks the far side of one axis.
auto get_box_corner(const math::vec3& half, int index) -> math::vec3
{
    return {(index & 1) ? half.x : -half.x, (index & 2) ? half.y : -half.y, (index & 4) ? half.z : -half.z};
}

/**
 * @brief Adds @p hull, which lies placed in the body's space, stretched by the body's scale.
 *
 * Box3D scales a hull along the shape's own axes, before turning it. The entity's scale applies after the shape's turn,
 * so a turned shape on a body scaled differently along its axes is sheared: the hull is placed first and stretched
 * after, which matches what the transform shows.
 */
void add_placed_hull(shape_build_context& ctx, const b3HullData* hull)
{
    // The stretched hull is a copy in the world's hull database.
    const b3Vec3 scale = box3d::to_b3(ctx.scale);
    add_shape(ctx,
              b3CreateTransformedHullShape(ctx.body.body, &ctx.def, hull, box3d::identity_transform(), scale));
}

/// A turned shape on a body scaled differently along its axes is sheared in the body's space, as it is drawn.
auto is_sheared_by(const math::vec3& rotation_degrees, const math::vec3& scale) -> bool
{
    const math::vec3 size = math::abs(scale);
    const bool is_uniform = size.x == size.y && size.y == size.z;
    return rotation_degrees != math::vec3{0.0f} && !is_uniform;
}

void create_box_shape(shape_build_context& ctx, const physics_box_shape& shape)
{
    const math::vec3 half_widths = math::max(shape.extends * 0.5f, math::vec3{box3d::min_half_extent});
    b3Transform local = box3d::identity_transform();
    local.p = box3d::to_b3(shape.center);
    local.q = box3d::to_b3(unravel::make_shape_rotation(shape.rotation));
    if(!is_sheared_by(shape.rotation, ctx.scale))
    {
        const b3BoxHull hull = b3MakeScaledBoxHull(box3d::to_b3(half_widths), local, box3d::to_b3(ctx.scale));
        add_shape(ctx, b3CreateHullShape(ctx.body.body, &ctx.def, &hull.base));
        return;
    }
    const b3BoxHull placed = b3MakeTransformedBoxHull(half_widths.x, half_widths.y, half_widths.z, local);
    add_placed_hull(ctx, &placed.base);
}

void create_sphere_shape(shape_build_context& ctx, const physics_sphere_shape& shape)
{
    b3Sphere sphere;
    sphere.center = box3d::to_b3(shape.center * ctx.scale);
    sphere.radius = std::max(shape.radius * max_abs_component(ctx.scale), box3d::min_half_extent);
    add_shape(ctx, b3CreateSphereShape(ctx.body.body, &ctx.def, &sphere));
}

/// How much a scale stretches the radius of a capsule or cylinder around @p axis: the larger stretch across it.
auto radial_scale(const math::vec3& axis, const math::vec3& scale) -> float
{
    const math::vec3 helper = std::abs(axis.y) < box3d::helper_axis_max_cosine ? math::vec3{0.0f, 1.0f, 0.0f}
                                                                                 : math::vec3{1.0f, 0.0f, 0.0f};
    const math::vec3 u = math::normalize(math::cross(axis, helper));
    const math::vec3 v = math::cross(axis, u);
    return std::max(math::length(u * scale), math::length(v * scale));
}

void create_capsule_shape(shape_build_context& ctx, const physics_capsule_shape& shape)
{
    const math::vec3 axis = unravel::make_shape_rotation(shape.rotation) * math::vec3{0.0f, 1.0f, 0.0f};
    const math::vec3 c1 = (shape.center - axis * (shape.length * 0.5f)) * ctx.scale;
    const math::vec3 c2 = (shape.center + axis * (shape.length * 0.5f)) * ctx.scale;
    const float radius = std::max(shape.radius * radial_scale(axis, ctx.scale), box3d::min_half_extent);
    if(math::distance(c1, c2) < B3_MIN_CAPSULE_LENGTH)
    {
        // Very short capsules are numerically unstable; Box3D asks for a sphere instead.
        b3Sphere sphere;
        sphere.center = box3d::to_b3((c1 + c2) * 0.5f);
        sphere.radius = radius;
        add_shape(ctx, b3CreateSphereShape(ctx.body.body, &ctx.def, &sphere));
        return;
    }
    b3Capsule capsule;
    capsule.center1 = box3d::to_b3(c1);
    capsule.center2 = box3d::to_b3(c2);
    capsule.radius = radius;
    add_shape(ctx, b3CreateCapsuleShape(ctx.body.body, &ctx.def, &capsule));
}

void create_cylinder_shape(shape_build_context& ctx, const physics_cylinder_shape& shape)
{
    const float longest_side = std::max(shape.length, 2.0f * shape.radius);
    const float least_side = std::max(2.0f * box3d::min_half_extent, longest_side * box3d::least_cylinder_thinness);
    const float length = std::max(shape.length, least_side);
    const float radius = std::max(shape.radius, 0.5f * least_side);
    b3HullData* hull = b3CreateCylinder(length, radius, -length * 0.5f, box3d::cylinder_hull_sides);
    if(hull == nullptr)
    {
        return;
    }
    b3Transform local = box3d::identity_transform();
    local.p = box3d::to_b3(shape.center);
    local.q = box3d::to_b3(unravel::make_shape_rotation(shape.rotation));
    b3HullData* placed = b3CloneAndTransformHull(hull, local, b3Vec3_one);
    add_placed_hull(ctx, placed);
    b3DestroyHull(placed);
    b3DestroyHull(hull);
}

void create_convex_mesh_shapes(shape_build_context& ctx, const physics_mesh_shape& shape)
{
    for_each_submesh_geometry(shape,
                              [&](const submesh_geometry& geometry)
                              {
                                  const int point_count = static_cast<int>(geometry.points.size());
                                  b3HullData* hull = create_hull_within_limits(geometry.points.data(), point_count);
                                  if(hull == nullptr)
                                  {
                                      APPLOG_WARNING("A convex mesh shape of {} was left out: it is too flat to "
                                                     "collide. Give the body a box shape, or a concave mesh shape on a "
                                                     "static body.",
                                                     shape.mesh_asset.id());
                                      return;
                                  }
                                  add_shape(ctx,
                                            b3CreateTransformedHullShape(ctx.body.body,
                                                                         &ctx.def,
                                                                         hull,
                                                                         box3d::identity_transform(),
                                                                         box3d::to_b3(ctx.scale)));
                                  b3DestroyHull(hull);
                              });
}

void create_concave_mesh_shapes(shape_build_context& ctx, const physics_mesh_shape& shape)
{
    for_each_submesh_geometry(shape,
                              [&](submesh_geometry& geometry)
                              {
                                  b3MeshDef def{};
                                  def.vertices = geometry.points.data();
                                  def.stride = 0;
                                  def.indices = geometry.indices.data();
                                  def.vertexCount = static_cast<int>(geometry.points.size());
                                  def.triangleCount = static_cast<int>(geometry.indices.size() / 3);
                                  def.identifyEdges = true;
                                  def.clockWiseWinding = geometry.clockwise;
                                  b3MeshData* mesh = b3CreateMesh(&def, nullptr, 0);
                                  if(mesh == nullptr)
                                  {
                                      return;
                                  }
                                  const b3ShapeId id =
                                      b3CreateMeshShape(ctx.body.body, &ctx.def, mesh, safe_mesh_scale(ctx.scale));
                                  if(B3_IS_NULL(id))
                                  {
                                      b3DestroyMesh(mesh);
                                      return;
                                  }
                                  ctx.body.shapes.push_back(id);
                                  ctx.body.meshes.push_back(mesh);
                              });
}

void create_mesh_shapes(shape_build_context& ctx, const physics_mesh_shape& shape, rigidbody_type body_type)
{
    // The build waits for a mesh still loading: a body without its collider lets whatever rests on it fall through.
    if(!shape.mesh_asset)
    {
        return;
    }
    if(shape.collision_type == mesh_collision_type::convex)
    {
        create_convex_mesh_shapes(ctx, shape);
        return;
    }
    if(body_type != rigidbody_type::static_body)
    {
        // Box3D makes no contacts there and is silent about it.
        APPLOG_WARNING("box3d: concave mesh collision only produces contacts on static bodies");
    }
    create_concave_mesh_shapes(ctx, shape);
}

auto resolve_material(physics_component& comp) -> physics_material
{
    if(const auto mat = comp.get_material().get())
    {
        return *mat;
    }
    return physics_material{};
}

auto make_surface_material(const physics_material& mat, const math::vec3& surface_velocity = math::vec3{0.0f})
    -> b3SurfaceMaterial
{
    b3SurfaceMaterial surface = b3DefaultSurfaceMaterial();
    surface.friction = mat.friction;
    surface.restitution = mat.restitution;
    surface.rollingResistance = mat.rolling_resistance;
    surface.tangentVelocity = box3d::to_b3(surface_velocity);
    surface.userMaterialId = box3d::encode_combine_modes(mat.friction_combine, mat.restitution_combine);
    return surface;
}

void destroy_shapes(box3d::rigidbody& body)
{
    for(const b3ShapeId shape : body.shapes)
    {
        if(b3Shape_IsValid(shape))
        {
            b3DestroyShape(shape, false);
        }
    }
    body.shapes.clear();
    for(b3MeshData* mesh : body.meshes)
    {
        b3DestroyMesh(mesh);
    }
    body.meshes.clear();
}

/**
 * @brief Gives a body the authored mass (1 kg when it is not positive).
 *
 * Box3D derives mass from shape density. The authored mass is kept by scaling the
 * computed inertia by the same ratio, so the body keeps its shape-derived inertia
 * distribution. A dynamic body must never end up massless: gravity and impulses would
 * silently become no-ops, so shapes that give no mass (meshes) get a unit sphere's inertia.
 */
void apply_body_mass(b3BodyId body, float mass)
{
    b3Body_ApplyMassFromShapes(body);
    mass = mass > 0.0f ? mass : 1.0f;
    b3MassData data = b3Body_GetMassData(body);
    if(data.mass > 0.0f)
    {
        const float ratio = mass / data.mass;
        data.inertia = b3MulSM(ratio, data.inertia);
    }
    else
    {
        data.center = b3Vec3_zero;
        const float inertia = box3d::fallback_unit_inertia * mass;
        data.inertia = {{inertia, 0.0f, 0.0f}, {0.0f, inertia, 0.0f}, {0.0f, 0.0f, inertia}};
    }
    data.mass = mass;
    b3Body_SetMassData(body, data);
}

/// @p v without what lies along the frozen world axes.
auto without_frozen_axes(const b3Vec3& v, const math::bvec3& frozen) -> b3Vec3
{
    return {frozen.x ? 0.0f : v.x, frozen.y ? 0.0f : v.y, frozen.z ? 0.0f : v.z};
}

void stop_frozen_turning(b3BodyId body, const math::bvec3& frozen)
{
    b3Body_SetAngularVelocity(body, without_frozen_axes(b3Body_GetAngularVelocity(body), frozen));
}

/// Has a position lock hold the body where it did, by a center of mass that moved in the body.
void follow_center_of_mass(const box3d::position_lock& lock, b3BodyId body)
{
    b3Transform held = b3Joint_GetLocalFrameA(lock.joint);
    b3Transform in_body = b3Joint_GetLocalFrameB(lock.joint);
    const b3Vec3 center = b3Body_GetLocalCenter(body);
    held.p = b3Add(held.p, b3RotateVector(b3Body_GetRotation(body), b3Sub(center, in_body.p)));
    in_body.p = center;
    b3Joint_SetLocalFrameA(lock.joint, held);
    b3Joint_SetLocalFrameB(lock.joint, in_body);
}

/// The world axis that is alone among the three in being frozen, or in being free.
auto get_lone_axis(const math::bvec3& frozen) -> b3Vec3
{
    const bool is_frozen = int(frozen.x) + int(frozen.y) + int(frozen.z) == 1;
    return {frozen.x == is_frozen ? 1.0f : 0.0f,
            frozen.y == is_frozen ? 1.0f : 0.0f,
            frozen.z == is_frozen ? 1.0f : 0.0f};
}

/// Makes a body too heavy to turn about its frozen axes, for the rotation it has now. What presses on it then meets a
/// body that does not give way there: were its turning only taken back after a step, the solver would count on it, and
/// the body would sink into what holds it.
void stiffen_frozen_turn(box3d::turn_lock& lock, b3BodyId body)
{
    const b3Quat rotation = b3Body_GetRotation(body);
    const b3Vec3 lone_axis = b3InvRotateVector(rotation, get_lone_axis(lock.frozen));
    // The inertia around a body's one free axis stays as it was made: the body turns about that axis alone.
    if(b3DistanceSquared(lone_axis, lock.stiff_axis) < frozen_turn_tolerance * frozen_turn_tolerance)
    {
        return;
    }
    lock.stiff_axis = lone_axis;
    b3MassData mass = lock.mass;
    const float added = frozen_turn_stiffness * (mass.inertia.cx.x + mass.inertia.cy.y + mass.inertia.cz.z);
    const b3Matrix3 added_in_world = {{lock.frozen.x ? added : 0.0f, 0.0f, 0.0f},
                                      {0.0f, lock.frozen.y ? added : 0.0f, 0.0f},
                                      {0.0f, 0.0f, lock.frozen.z ? added : 0.0f}};
    const b3Matrix3 to_world = b3MakeMatrixFromQuat(rotation);
    mass.inertia = b3AddMM(mass.inertia, b3MulMM(b3Transpose(to_world), b3MulMM(added_in_world, to_world)));
    b3Body_SetMassData(body, mass);
}

void release_position_lock(entt::handle owner)
{
    if(const auto* lock = owner.try_get<box3d::position_lock>())
    {
        if(b3Joint_IsValid(lock->joint))
        {
            b3DestroyJoint(lock->joint, false);
        }
        owner.remove<box3d::position_lock>();
    }
}

/// Gives a body that still stands its own mass back.
void release_turn_lock(entt::handle owner, b3BodyId body)
{
    if(const auto* lock = owner.try_get<box3d::turn_lock>())
    {
        if(b3Body_IsValid(body))
        {
            b3Body_SetMassData(body, lock->mass);
        }
        owner.remove<box3d::turn_lock>();
    }
}

/// Holds the center of mass of a dynamic body on the @p frozen axes: on one frozen from now on where it is, on the
/// others where it was held already. Held from where it is, it would take over what it gives way under a load.
void hold_frozen_position(box3d::world& world, entt::handle owner, b3BodyId body, const math::bvec3& frozen)
{
    if(!math::any(frozen))
    {
        release_position_lock(owner);
        return;
    }
    auto& lock = owner.get_or_emplace<box3d::position_lock>();
    if(B3_IS_NULL(lock.joint))
    {
        b3MotionLockJointDef def = b3DefaultMotionLockJointDef();
        def.base.bodyIdA = world.ground;
        def.base.bodyIdB = body;
        def.base.localFrameB = {b3Body_GetLocalCenter(body), box3d::identity_quat()};
        lock.joint = b3CreateMotionLockJoint(world.id, &def);
    }
    // The ground body lies at the origin: a place in its space is that place in the world.
    math::vec3 held = box3d::from_b3(b3Joint_GetLocalFrameA(lock.joint).p);
    const math::vec3 center = box3d::from_b3_pos(b3Body_GetWorldCenter(body));
    for(int axis = 0; axis < 3; ++axis)
    {
        if(frozen[axis] && !b3MotionLockJoint_IsLinearLockEnabled(lock.joint, axis))
        {
            held[axis] = center[axis];
        }
        b3MotionLockJoint_EnableLinearLock(lock.joint, axis, frozen[axis]);
    }
    b3Joint_SetLocalFrameA(lock.joint, {box3d::to_b3(held), box3d::identity_quat()});
}

/// Holds a dynamic body that may turn about some axes only from turning about the @p frozen ones.
void hold_frozen_turn(entt::handle owner, b3BodyId body, const math::bvec3& frozen)
{
    release_turn_lock(owner, body);
    if(!math::any(frozen) || math::all(frozen))
    {
        return;
    }
    auto& lock = owner.emplace<box3d::turn_lock>();
    lock.frozen = frozen;
    lock.mass = b3Body_GetMassData(body);
    stiffen_frozen_turn(lock, body);
}

/// Fits what holds an entity's body on its frozen axes to a mass or a center of mass that changed.
void refresh_frozen_axes(entt::handle owner, b3BodyId body)
{
    if(auto* lock = owner.try_get<box3d::turn_lock>())
    {
        lock->mass = b3Body_GetMassData(body);
        lock->stiff_axis = b3Vec3_zero;
        stiffen_frozen_turn(*lock, body);
    }
    if(const auto* lock = owner.try_get<box3d::position_lock>())
    {
        follow_center_of_mass(*lock, body);
    }
}

/// Places a dynamic body. What holds it on its frozen axes moves as far as the body does: made again from where the
/// body is, it would take over what the body gives way under a load each time any of its transform is written.
void place_dynamic_body(entt::handle owner, b3BodyId body, const b3WorldTransform& target)
{
    const b3Pos former_center = b3Body_GetWorldCenter(body);
    b3Body_SetTransform(body, target.p, target.q);
    if(auto* lock = owner.try_get<box3d::turn_lock>())
    {
        stiffen_frozen_turn(*lock, body);
    }
    if(const auto* lock = owner.try_get<box3d::position_lock>())
    {
        b3Transform held = b3Joint_GetLocalFrameA(lock->joint);
        held.p = b3Add(held.p, b3SubPos(b3Body_GetWorldCenter(body), former_center));
        b3Joint_SetLocalFrameA(lock->joint, held);
    }
}

void update_rigidbody_mass_and_inertia(box3d::rigidbody& body, physics_component& comp)
{
    if(!b3Body_IsValid(body.body))
    {
        return;
    }
    if(comp.get_body_type() == rigidbody_type::dynamic)
    {
        apply_body_mass(body.body, comp.get_mass());
    }
    else
    {
        b3Body_ApplyMassFromShapes(body.body);
    }
    refresh_frozen_axes(comp.get_owner(), body.body);
}

/**
 * @brief Rebuilds every shape from the component, baking scale and the sensor flag.
 *
 * Scale, sensor-ness and geometry are all creation-time properties in Box3D, so any of
 * them changing costs a rebuild. Mass is re-derived afterwards.
 */
/// Adds a box, sphere, capsule or cylinder; mesh shapes need the body type and are made by create_mesh_shapes.
void add_convex_shape(shape_build_context& ctx, const physics_compound_shape& shape)
{
    if(const auto* box = hpp::get_if<physics_box_shape>(&shape.shape))
    {
        create_box_shape(ctx, *box);
    }
    else if(const auto* sphere = hpp::get_if<physics_sphere_shape>(&shape.shape))
    {
        create_sphere_shape(ctx, *sphere);
    }
    else if(const auto* capsule = hpp::get_if<physics_capsule_shape>(&shape.shape))
    {
        create_capsule_shape(ctx, *capsule);
    }
    else if(const auto* cylinder = hpp::get_if<physics_cylinder_shape>(&shape.shape))
    {
        create_cylinder_shape(ctx, *cylinder);
    }
}

void rebuild_shapes(box3d::world& world, box3d::rigidbody& body, physics_component& comp)
{
    destroy_shapes(body);
    if(!b3Body_IsValid(body.body))
    {
        return;
    }

    auto owner = comp.get_owner();
    const physics_material mat = resolve_material(comp);
    const b3SurfaceMaterial surface = make_surface_material(mat, comp.get_surface_velocity());

    body.category_bits = get_layer_bits(owner);
    body.mask_bits = box3d::to_filter_bits(comp.get_collision_mask().mask);
    body.shapes_are_sensor = comp.is_sensor();
    body.applied_friction = surface.friction;
    body.applied_restitution = surface.restitution;
    body.applied_rolling_resistance = surface.rollingResistance;
    body.applied_surface_velocity = comp.get_surface_velocity();
    body.applied_material_id = surface.userMaterialId;

    const b3Filter filter = box3d::make_filter(body.category_bits, body.mask_bits);
    shape_build_context ctx{world, body, make_shape_def(owner, filter), body.shape_scale};
    ctx.def.baseMaterial = surface;
    ctx.def.isSensor = comp.is_sensor();

    for(const auto& s : comp.get_shapes())
    {
        if(const auto* mesh = hpp::get_if<physics_mesh_shape>(&s.shape))
        {
            create_mesh_shapes(ctx, *mesh, comp.get_body_type());
            continue;
        }
        add_convex_shape(ctx, s);
    }

    update_rigidbody_mass_and_inertia(body, comp);
}

/// Whether the contacts of a body may stay as they are while it moves and turns a little, which saves their update. On
/// a platform that turns, friction at places a step or more old leads what lies on it outward.
auto may_keep_contacts(const physics_component& comp) -> bool
{
    return comp.get_body_type() != rigidbody_type::kinematic;
}

void update_rigidbody_kind(box3d::rigidbody& body, physics_component& comp)
{
    if(!b3Body_IsValid(body.body))
    {
        return;
    }
    const b3BodyType type = box3d::to_b3_type(comp.get_body_type());
    if(b3Body_GetType(body.body) != type)
    {
        // Only a dynamic body is held on its frozen axes.
        release_position_lock(comp.get_owner());
        release_turn_lock(comp.get_owner(), body.body);
        // Resets the mass properties; callers re-apply them afterwards.
        b3Body_SetType(body.body, type);
        // A body made kinematic where it stands (an arrow that sticks) is placed, not moved, by the pose it is given.
        body.placed = false;
    }
    b3Body_EnableContactRecycling(body.body, may_keep_contacts(comp));
    switch(comp.get_body_type())
    {
        case rigidbody_type::static_body:
            break;
        case rigidbody_type::kinematic:
            // A kinematic body is driven by target transforms every step; letting it
            // sleep would make the target rejection threshold visible.
            b3Body_EnableSleep(body.body, false);
            break;
        case rigidbody_type::dynamic:
            // update_rigidbody_motion sets whether it may sleep.
            b3Body_SetAwake(body.body, true);
            break;
    }
}

void update_rigidbody_constraints(box3d::world& world, box3d::rigidbody& body, physics_component& comp)
{
    if(!b3Body_IsValid(body.body))
    {
        return;
    }
    const auto freeze_position = comp.get_freeze_position();
    const auto freeze_rotation = comp.get_freeze_rotation();
    // Only the simulation is held: a static or kinematic body goes where its transform says.
    const bool is_simulated = comp.get_body_type() == rigidbody_type::dynamic;
    b3Body_SetFixedRotation(body.body, is_simulated && math::all(freeze_rotation));
    if(is_simulated)
    {
        hold_frozen_position(world, comp.get_owner(), body.body, freeze_position);
        hold_frozen_turn(comp.get_owner(), body.body, freeze_rotation);
        b3Body_SetLinearVelocity(body.body,
                                 without_frozen_axes(b3Body_GetLinearVelocity(body.body), freeze_position));
        stop_frozen_turning(body.body, freeze_rotation);
    }

    wake_up(body);
}

void update_rigidbody_velocity(box3d::rigidbody& body, physics_component& comp)
{
    if(!b3Body_IsValid(body.body))
    {
        return;
    }
    b3Body_SetLinearVelocity(body.body, box3d::to_b3(comp.get_velocity()));
    wake_up(body);
}

void update_rigidbody_angular_velocity(box3d::rigidbody& body, physics_component& comp)
{
    if(!b3Body_IsValid(body.body))
    {
        return;
    }
    b3Body_SetAngularVelocity(body.body, box3d::to_b3(comp.get_angular_velocity()));
    wake_up(body);
}

void update_rigidbody_collision_layer(box3d::rigidbody& body, physics_component& comp)
{
    const uint64_t category = get_layer_bits(comp.get_owner());
    const uint64_t mask = box3d::to_filter_bits(comp.get_collision_mask().mask);
    if(category == body.category_bits && mask == body.mask_bits)
    {
        return;
    }
    body.category_bits = category;
    body.mask_bits = mask;
    const b3Filter filter = box3d::make_filter(category, mask);
    for(const b3ShapeId shape : body.shapes)
    {
        if(b3Shape_IsValid(shape))
        {
            b3Shape_SetFilter(shape, filter, true);
        }
    }
    wake_up(body);
}

auto get_gravity_scale(const physics_component& comp) -> float
{
    return comp.is_using_gravity() ? comp.get_gravity_scale() : 0.0f;
}

void update_rigidbody_gravity(box3d::rigidbody& body, physics_component& comp)
{
    if(!b3Body_IsValid(body.body))
    {
        return;
    }
    // Do not clear linear velocity here - that would wipe same-frame impulses.
    b3Body_SetGravityScale(body.body, get_gravity_scale(comp));
}

void update_rigidbody_damping(box3d::rigidbody& body, physics_component& comp)
{
    if(!b3Body_IsValid(body.body))
    {
        return;
    }
    b3Body_SetLinearDamping(body.body, comp.get_linear_damping());
    b3Body_SetAngularDamping(body.body, comp.get_angular_damping());
}

void update_rigidbody_motion(box3d::rigidbody& body, physics_component& comp)
{
    if(!b3Body_IsValid(body.body))
    {
        return;
    }
    const bool dynamic = comp.get_body_type() == rigidbody_type::dynamic;
    b3Body_SetBullet(body.body, dynamic && comp.is_continuous());
    if(dynamic)
    {
        b3Body_EnableSleep(body.body, comp.can_sleep());
    }
}

/// Friction, restitution, rolling resistance and the combine modes reach the shapes.
void update_rigidbody_material(box3d::rigidbody& body, physics_component& comp)
{
    const physics_material mat = resolve_material(comp);
    const b3SurfaceMaterial surface = make_surface_material(mat, comp.get_surface_velocity());
    const bool unchanged =
        surface.userMaterialId == body.applied_material_id &&
        math::epsilonEqual(surface.friction, body.applied_friction, math::epsilon<float>()) &&
        math::epsilonEqual(surface.restitution, body.applied_restitution, math::epsilon<float>()) &&
        math::epsilonEqual(surface.rollingResistance, body.applied_rolling_resistance, math::epsilon<float>()) &&
        body.applied_surface_velocity == comp.get_surface_velocity();
    if(unchanged)
    {
        return;
    }
    body.applied_friction = surface.friction;
    body.applied_restitution = surface.restitution;
    body.applied_rolling_resistance = surface.rollingResistance;
    body.applied_surface_velocity = comp.get_surface_velocity();
    body.applied_material_id = surface.userMaterialId;
    for(const b3ShapeId shape : body.shapes)
    {
        if(b3Shape_IsValid(shape))
        {
            b3Shape_SetSurfaceMaterial(shape, surface);
        }
    }
}

void set_rigidbody_active(box3d::rigidbody& body, bool enabled)
{
    if(!b3Body_IsValid(body.body))
    {
        return;
    }
    if(b3Body_IsEnabled(body.body) == enabled)
    {
        return;
    }
    if(enabled)
    {
        // A pooled entity is moved while it is out of the world: it comes back at its new place, not across.
        body.placed = false;
        b3Body_Enable(body.body);
    }
    else
    {
        b3Body_Disable(body.body);
    }
}

void update_rigidbody_full(box3d::world& world, box3d::rigidbody& body, physics_component& comp)
{
    update_rigidbody_kind(body, comp);
    // Rebuilding the shapes applies material, layer and mass.
    rebuild_shapes(world, body, comp);
    update_rigidbody_constraints(world, body, comp);
    update_rigidbody_gravity(body, comp);
    update_rigidbody_damping(body, comp);
    update_rigidbody_motion(body, comp);
    // Velocity last so explicit velocities / impulses are not overwritten by earlier setup.
    update_rigidbody_velocity(body, comp);
    update_rigidbody_angular_velocity(body, comp);
}

void make_rigidbody(box3d::world& world, entt::handle entity, physics_component& comp)
{
    auto& body = entity.emplace<box3d::rigidbody>();

    b3BodyDef def = b3DefaultBodyDef();
    def.type = box3d::to_b3_type(comp.get_body_type());
    def.userData = box3d::encode_entity(entity.entity());
    def.gravityScale = get_gravity_scale(comp);
    def.linearDamping = comp.get_linear_damping();
    def.angularDamping = comp.get_angular_damping();
    def.isBullet = comp.get_body_type() == rigidbody_type::dynamic && comp.is_continuous();
    def.enableSleep = comp.get_body_type() != rigidbody_type::kinematic && comp.can_sleep();
    def.enableContactRecycling = may_keep_contacts(comp);
    def.isAwake = true;
    def.isEnabled = entity.all_of<active_component>();
    def.position = b3ToPos(b3Vec3_zero);
    def.rotation = box3d::identity_quat();

    // Create at the ECS pose so same-frame ApplyForce / queries hit the correct transform.
    if(const auto* transform = entity.try_get<transform_component>())
    {
        def.position = box3d::to_b3_pos(transform->get_position_global());
        def.rotation = box3d::to_b3(transform->get_rotation_global());
        if(comp.is_autoscaled())
        {
            body.shape_scale = transform->get_scale_global();
        }
    }

    body.body = b3CreateBody(world.id, &def);
    if(B3_IS_NULL(body.body))
    {
        APPLOG_ERROR("box3d: failed to create body");
        return;
    }

    update_rigidbody_full(world, body, comp);
}

void release_rigidbody(box3d::rigidbody& body)
{
    if(b3Body_IsValid(body.body))
    {
        // Destroying the body destroys its shapes; the mesh data is ours to free after.
        b3DestroyBody(body.body);
    }
    body.body = {};
    body.shapes.clear();
    for(b3MeshData* mesh : body.meshes)
    {
        b3DestroyMesh(mesh);
    }
    body.meshes.clear();
}

void destroy_physics_body(box3d::world& world, entt::handle entity, bool from_physics_component)
{
    auto* body = entity.try_get<box3d::rigidbody>();

    if(body)
    {
        // Suppression is raised only for the span of entt::registry::destroy, where the
        // pre-destroy phase already reported these.
        const bool notify = !scene::is_destroy_suppressed();

        world.contacts.release(entity, unravel::contact_end_reason::other_disabled, notify);

        release_rigidbody(*body);
        release_position_lock(entity);
        release_turn_lock(entity, b3_nullBodyId);
    }

    if(from_physics_component)
    {
        entity.remove<box3d::rigidbody>();
    }
}

void sync_physics_body(box3d::world& world, physics_component& comp, bool force = false)
{
    auto owner = comp.get_owner();

    if(force)
    {
        destroy_physics_body(world, owner, true);
        make_rigidbody(world, owner, comp);
    }
    else
    {
        auto& body = owner.get<box3d::rigidbody>();

        if(comp.is_property_dirty(physics_property::kind))
        {
            update_rigidbody_full(world, body, comp);
        }
        else
        {
            bool rebuilt = false;
            const bool sensor_changed =
                comp.is_property_dirty(physics_property::sensor) && body.shapes_are_sensor != comp.is_sensor();
            if(comp.is_property_dirty(physics_property::shape) || sensor_changed)
            {
                rebuild_shapes(world, body, comp);
                rebuilt = true;
            }
            if(comp.is_property_dirty(physics_property::mass) && !rebuilt)
            {
                update_rigidbody_mass_and_inertia(body, comp);
            }

            if(comp.is_property_dirty(physics_property::contact_events))
            {
                world.contacts.refresh_policy(owner);
            }

            if(comp.is_property_dirty(physics_property::constraints))
            {
                update_rigidbody_constraints(world, body, comp);
            }
            if(comp.is_property_dirty(physics_property::gravity))
            {
                update_rigidbody_gravity(body, comp);
            }
            if(comp.is_property_dirty(physics_property::damping))
            {
                update_rigidbody_damping(body, comp);
            }
            if(comp.is_property_dirty(physics_property::motion))
            {
                update_rigidbody_motion(body, comp);
            }
            if(comp.is_property_dirty(physics_property::velocity))
            {
                update_rigidbody_velocity(body, comp);
            }
            if(comp.is_property_dirty(physics_property::angular_velocity))
            {
                update_rigidbody_angular_velocity(body, comp);
            }

            // These check internally for a change.
            update_rigidbody_material(body, comp);
            update_rigidbody_collision_layer(body, comp);
        }

        if(comp.get_body_type() == rigidbody_type::dynamic)
        {
            if(comp.are_any_properties_dirty())
            {
                wake_up(body);
            }
        }
    }

    comp.set_dirty(system_id, false);
}

auto make_world_transform(const body_pose& pose) -> b3WorldTransform
{
    b3WorldTransform result;
    result.p = box3d::to_b3_pos(pose.position);
    result.q = box3d::to_b3(pose.rotation);
    return result;
}

/**
 * @brief Starts a dynamic body's count towards sleep again, and wakes it.
 *
 * An awake body keeps counting from where it was. A body that lay still for almost long enough to sleep, or rested
 * against a moving kinematic body (the kinematic body kept the island awake), would be put to sleep where it hangs once
 * its support goes, before it has gathered speed. A body with sleep off has its count zeroed by the step; restore_sleep
 * turns sleep back on after it.
 */
void restart_sleep_count(world& w, b3BodyId body)
{
    b3Body_SetAwake(body, true);
    if(!b3Body_IsSleepEnabled(body))
    {
        return;
    }
    b3Body_EnableSleep(body, false);
    w.sleep_restores.push_back(body);
}

/// Wakes the dynamic bodies whose boxes meet @p body's and that collide with it; its shapes share one filter. A sensor
/// holds nothing and wakes nothing.
void wake_bodies_around(world& w, b3BodyId body)
{
    b3ShapeId shape;
    if(b3Body_GetShapes(body, &shape, 1) == 0 || b3Shape_IsSensor(shape))
    {
        return;
    }
    const auto wake = [](b3ShapeId other, void* context) -> bool
    {
        const b3BodyId other_body = b3Shape_GetBody(other);
        if(b3Body_GetType(other_body) == b3_dynamicBody)
        {
            restart_sleep_count(*static_cast<box3d::world*>(context), other_body);
        }
        return true;
    };
    const b3Filter collides = b3Shape_GetFilter(shape);
    const b3QueryFilter filter = box3d::make_query_filter(collides.categoryBits, collides.maskBits);
    b3World_OverlapAABB(w.id, b3Body_ComputeAABB(body), filter, wake, &w);
}

auto is_at(b3BodyId body, const b3WorldTransform& pose) -> bool
{
    const b3WorldTransform at = b3Body_GetTransform(body);
    return at.p.x == pose.p.x && at.p.y == pose.p.y && at.p.z == pose.p.z && at.q.v.x == pose.q.v.x &&
           at.q.v.y == pose.q.v.y && at.q.v.z == pose.q.v.z && at.q.s == pose.q.s;
}

/// Places a static body, waking the bodies it leaves and the ones it comes into: Box3D lets a sleeping body hang where
/// its support was, or stand in what was placed into it.
void place_static_body(world& w, b3BodyId body, const b3WorldTransform& target)
{
    if(is_at(body, target))
    {
        return;
    }
    wake_bodies_around(w, body);
    b3Body_SetTransform(body, target.p, target.q);
    wake_bodies_around(w, body);
}

/// Scale lives inside the shapes, so a scale change is a shape rebuild. Only paid when
/// the entity actually changed scale.
void apply_shape_scale_if_needed(box3d::world& world,
                                 box3d::rigidbody& body,
                                 physics_component& comp,
                                 const transform_component& transform)
{
    if(!comp.is_autoscaled())
    {
        return;
    }
    const math::vec3 scale = transform.get_scale_global();
    if(math::any(math::epsilonNotEqual(scale, body.shape_scale, box3d::scale_epsilon)))
    {
        body.shape_scale = scale;
        rebuild_shapes(world, body, comp);
    }
}

void set_static_transform(box3d::world& world,
                          box3d::rigidbody& body,
                          physics_component& comp,
                          const transform_component& transform)
{
    place_static_body(world, body.body, make_world_transform(comp.get_stepped_pose()));
    apply_shape_scale_if_needed(world, body, comp, transform);
}

/// Turns sleep back on for the bodies restart_sleep_count turned it off for, unless their component says not to sleep.
void restore_sleep(world& w, entt::registry& registry)
{
    for(const b3BodyId body : w.sleep_restores)
    {
        if(!b3Body_IsValid(body))
        {
            continue;
        }
        const entt::entity entity = decode_entity(b3Body_GetUserData(body));
        const auto* comp = registry.valid(entity) ? registry.try_get<physics_component>(entity) : nullptr;
        b3Body_EnableSleep(body, comp == nullptr || comp->can_sleep());
    }
    w.sleep_restores.clear();
}

/// Restarts the sleep count of the dynamic bodies a moving kinematic body touches, as PhysX does for kinematic targets.
void restart_sleep_of_touching_bodies(world& w, b3BodyId body)
{
    w.each_contact(body,
                   [&](const b3ContactData& contact)
                   {
                       const b3BodyId body_a = b3Shape_GetBody(contact.shapeIdA);
                       const b3BodyId other = B3_ID_EQUALS(body_a, body) ? b3Shape_GetBody(contact.shapeIdB) : body_a;
                       if(b3Body_GetType(other) == b3_dynamicBody)
                       {
                           restart_sleep_count(w, other);
                       }
                   });
}

/**
 * @brief The sleep restart for kinematic bodies the engine drives on its own (ragdoll hitboxes, character proxies):
 *        only while they move faster than their sleep threshold, so a character standing still beside a crate lets
 *        it sleep.
 */
void restart_sleep_while_moving(world& w, b3BodyId body)
{
    const float threshold = b3Body_GetSleepThreshold(body);
    const bool is_moving = b3Length(b3Body_GetLinearVelocity(body)) > threshold ||
                           b3Length(b3Body_GetAngularVelocity(body)) > threshold;
    if(is_moving)
    {
        restart_sleep_of_touching_bodies(w, body);
    }
}

/**
 * @brief Whether one step carries a kinematic body from its pose to the target.
 *
 * Box3D moves a kinematic body by velocity and caps it at the world's maximum linear speed and at B3_MAX_ROTATION a
 * step, both read here as b3Body_SetTargetTransform computes them. A longer move would end short of the target, and
 * the next step's hold would leave the body there.
 */
auto step_carries(const box3d::world& world, b3BodyId body, const b3WorldTransform& target, float step_dt) -> bool
{
    const b3Vec3 travel =
        b3SubPos(b3TransformWorldPoint(target, b3Body_GetLocalCenter(body)), b3Body_GetWorldCenter(body));
    const float max_travel = b3World_GetMaximumLinearSpeed(world.id) * step_dt;
    if(b3LengthSquared(travel) > max_travel * max_travel)
    {
        return false;
    }
    // The turn is twice the sine of half the angle between the two rotations.
    const float cos_half = std::abs(b3DotQuat(b3Body_GetRotation(body), target.q));
    const float turn = 2.0f * std::sqrt(std::max(0.0f, 1.0f - cos_half * cos_half));
    return turn <= B3_MAX_ROTATION;
}

/**
 * @brief Drives a kinematic body over the step to where the step takes it (physics_component::get_stepped_pose).
 *
 * Box3D moves kinematic bodies by velocity, so the target transform is what pushes
 * dynamic bodies out of the way. When that pose did not change the velocity has to
 * be cleared explicitly, otherwise the body keeps travelling. A body not placed yet, or
 * a move one step cannot carry, is placed at the pose at once, without sweeping through
 * what lies between.
 */
void move_kinematic_transform(box3d::world& world,
                              box3d::rigidbody& body,
                              physics_component& comp,
                              const transform_component& transform,
                              float step_dt)
{
    const b3WorldTransform target = make_world_transform(comp.get_stepped_pose());
    if(step_dt > 0.0f && body.placed && step_carries(world, body.body, target, step_dt))
    {
        b3Body_SetTargetTransform(body.body, target, step_dt, true);
        restart_sleep_of_touching_bodies(world, body.body);
    }
    else
    {
        // Placed, the body leaves no velocity to wake what rests on it: a sleeping crate would stay in the air.
        if(step_dt > 0.0f)
        {
            restart_sleep_of_touching_bodies(world, body.body);
        }
        b3Body_SetTransform(body.body, target.p, target.q);
        b3Body_SetLinearVelocity(body.body, b3Vec3_zero);
        b3Body_SetAngularVelocity(body.body, b3Vec3_zero);
    }
    body.placed = true;
    apply_shape_scale_if_needed(world, body, comp, transform);
}

void hold_kinematic_transform(box3d::rigidbody& body)
{
    b3Body_SetLinearVelocity(body.body, b3Vec3_zero);
    b3Body_SetAngularVelocity(body.body, b3Vec3_zero);
    body.placed = true;
}

void teleport_dynamic_transform(box3d::world& world,
                                box3d::rigidbody& body,
                                physics_component& comp,
                                const transform_component& transform)
{
    place_dynamic_body(comp.get_owner(), body.body, make_world_transform(comp.get_stepped_pose()));
    apply_shape_scale_if_needed(world, body, comp, transform);
    restart_sleep_count(world, body.body);
}

auto sync_transforms_to_physics(box3d::world& world,
                                physics_component& comp,
                                const transform_component& transform,
                                float step_dt) -> bool
{
    auto owner = comp.get_owner();
    auto& body = owner.get<box3d::rigidbody>();

    if(!b3Body_IsValid(body.body))
    {
        return false;
    }

    switch(comp.get_body_type())
    {
        case rigidbody_type::static_body:
            set_static_transform(world, body, comp, transform);
            break;
        case rigidbody_type::kinematic:
            move_kinematic_transform(world, body, comp, transform, step_dt);
            break;
        case rigidbody_type::dynamic:
            teleport_dynamic_transform(world, body, comp, transform);
            break;
    }

    return true;
}

auto sync_transforms_from_physics(physics_component& comp, transform_component& transform) -> bool
{
    if(comp.get_body_type() != rigidbody_type::dynamic)
    {
        return false;
    }

    auto owner = comp.get_owner();
    auto* body = owner.try_get<box3d::rigidbody>();

    if(!body || !b3Body_IsValid(body->body))
    {
        return false;
    }

    const bool awake = b3Body_IsAwake(body->body);
    comp.set_sleeping_internal(!awake);
    if(!awake)
    {
        comp.set_velocity_internal(math::vec3{0.0f});
        comp.set_angular_velocity_internal(math::vec3{0.0f});
        return false;
    }

    comp.set_velocity_internal(box3d::from_b3(b3Body_GetLinearVelocity(body->body)));
    comp.set_angular_velocity_internal(box3d::from_b3(b3Body_GetAngularVelocity(body->body)));

    const b3WorldTransform pose = b3Body_GetTransform(body->body);
    const math::vec3 p = box3d::from_b3_pos(pose.p);
    const math::quat q = box3d::from_b3(pose.q);

    // An interpolated body is shown between the poses written here, so any rounding would show as a stall.
    const float epsilon = comp.get_interpolate() ? 0.0f : box3d::transform_sync_epsilon;
    return transform.set_position_and_rotation_global(p, q, epsilon);
}

auto to_physics(box3d::world& world, transform_component& transform, physics_component& comp, float step_dt) -> bool
{
    const bool transform_dirty = transform.is_dirty(system_id);
    const bool rigidbody_dirty = comp.is_dirty(system_id);

    sync_physics_body(world, comp);

    // Dynamic bodies are simulation-authored: only push ECS transform on teleport/dirty pose.
    if(comp.get_body_type() == rigidbody_type::dynamic)
    {
        if(transform_dirty)
        {
            return sync_transforms_to_physics(world, comp, transform, step_dt);
        }
        return false;
    }

    // Static / kinematic: ECS is authoritative when transform or body setup changed.
    if(transform_dirty || rigidbody_dirty)
    {
        return sync_transforms_to_physics(world, comp, transform, step_dt);
    }

    if(comp.get_body_type() == rigidbody_type::kinematic)
    {
        if(auto* body = comp.get_owner().try_get<box3d::rigidbody>(); body && b3Body_IsValid(body->body))
        {
            hold_kinematic_transform(*body);
        }
    }

    return false;
}

auto from_physics(transform_component& transform, physics_component& comp) -> bool
{
    const bool result = sync_transforms_from_physics(comp, transform);
    // Resolved before the bit is cleared: the global's dirty flag raises the consumer bits only when it turns on,
    // so a local-space write later in the frame would otherwise reach no consumer and never teleport the body.
    transform.resolve_transform_global();
    transform.set_dirty(system_id, false);
    comp.set_dirty(system_id, false);
    return result;
}

// --- frozen turning ---------------------------------------------------------------------

/// Notes the rotation the bodies that may turn about some axes only begin the step with, and stops what turned them
/// about the others since the last one.
void begin_frozen_turns(entt::registry& registry)
{
    registry.view<turn_lock, rigidbody>().each(
        [](turn_lock& lock, const rigidbody& body)
        {
            if(!b3Body_IsValid(body.body))
            {
                return;
            }
            // Of a sleeping body as well: the step may wake it.
            lock.rotation = b3Body_GetRotation(body.body);
            if(b3Body_IsAwake(body.body))
            {
                stop_frozen_turning(body.body, lock.frozen);
            }
        });
}

/// Takes back the little the step still turned bodies about their frozen axes, so that it never adds up.
void take_back_frozen_turns(entt::registry& registry)
{
    registry.view<turn_lock, rigidbody>().each(
        [](turn_lock& lock, const rigidbody& body)
        {
            if(!b3Body_IsValid(body.body) || !b3Body_IsAwake(body.body))
            {
                return;
            }
            // The vector part of a turn lies along the axis it goes about.
            b3Quat turn = b3MulQuat(b3Body_GetRotation(body.body), b3Conjugate(lock.rotation));
            turn.v = without_frozen_axes(turn.v, lock.frozen);
            const b3Quat rotation = b3NormalizeQuat(b3MulQuat(b3NormalizeQuat(turn), lock.rotation));
            const b3Vec3 center = b3RotateVector(rotation, b3Body_GetLocalCenter(body.body));
            b3Body_SetTransform(body.body, b3OffsetPos(b3Body_GetWorldCenter(body.body), b3Neg(center)), rotation);
            stop_frozen_turning(body.body, lock.frozen);
            stiffen_frozen_turn(lock, body.body);
        });
}

// --- character controller ---------------------------------------------------------------

auto make_mover_capsule(const box3d::character_controller& cc) -> b3Capsule
{
    b3Capsule capsule;
    capsule.center1 = {0.0f, -cc.half_segment, 0.0f};
    capsule.center2 = {0.0f, cc.half_segment, 0.0f};
    capsule.radius = cc.radius;
    return capsule;
}

struct mover_query
{
    box3d::world* world{};
    box3d::character_controller* cc{};
    /// Current capsule origin in world space. The capsule and the planes are relative
    /// to it, which keeps the queries precise far from the world origin.
    math::vec3 origin{};
    b3Capsule capsule{};
    b3QueryFilter filter{};
    b3CollisionPlane planes[box3d::mover_plane_capacity]{};
    box3d::mover_contact contacts[box3d::mover_plane_capacity]{};
    int plane_count{0};
    /// Where the planes were collected; empty while they are not the surfaces as they are.
    hpp::optional<math::vec3> planes_origin{};
    /// The body that carries the mover, and how fast. While it does, that body and the ones that give way to it are not
    /// in the way.
    entt::entity carrier{entt::null};
    math::vec3 carry_velocity{};
};

auto make_mover_query(box3d::world& world, box3d::character_controller& cc) -> mover_query
{
    mover_query query;
    query.world = &world;
    query.cc = &cc;
    query.origin = cc.position;
    query.capsule = make_mover_capsule(cc);
    query.filter = box3d::make_query_filter(cc.category_bits, cc.mask_bits);
    return query;
}

/// The live body an entity owns, or the null id.
auto find_body_id(entt::const_handle entity) -> b3BodyId
{
    if(!entity)
    {
        return b3_nullBodyId;
    }
    if(const auto* body = entity.try_get<box3d::rigidbody>(); body && b3Body_IsValid(body->body))
    {
        return body->body;
    }
    return b3_nullBodyId;
}

/// Whether a body gets out of the way of what carries the mover, such as a wall or a load of the same platform.
auto gives_way(b3BodyId body, const mover_query& query) -> bool
{
    // Of the speed of the ride. Friction leaves a load on the platform a little behind while it speeds up.
    constexpr float smallest_share = 0.9f;
    if(b3Body_GetType(body) == b3_staticBody)
    {
        return false;
    }
    const math::vec3 velocity = box3d::get_point_velocity(body, query.origin);
    const float ride_square = math::dot(query.carry_velocity, query.carry_velocity);
    return math::dot(velocity, query.carry_velocity) >= smallest_share * ride_square;
}

/// The mover ignores its own proxy body and sensors; sensors are observed through the
/// proxy shape instead, and must never block movement.
auto mover_accepts_shape(b3ShapeId shape, const mover_query& query) -> bool
{
    if(B3_ID_EQUALS(shape, query.cc->shape))
    {
        return false;
    }
    if(query.cc->own_ragdoll != entt::null &&
       box3d::decode_entity(b3Body_GetUserData(b3Shape_GetBody(shape))) == query.cc->own_ragdoll)
    {
        return false;
    }
    if(query.carrier != entt::null &&
       (box3d::entity_from_shape(shape) == query.carrier || gives_way(b3Shape_GetBody(shape), query)))
    {
        return false;
    }
    return !b3Shape_IsSensor(shape);
}

auto mover_filter_fcn(b3ShapeId shape, void* context) -> bool
{
    return mover_accepts_shape(shape, *static_cast<mover_query*>(context));
}

auto mover_plane_fcn(b3ShapeId shape, const b3PlaneResult* results, int count, void* context) -> bool
{
    auto& query = *static_cast<mover_query*>(context);
    if(!mover_accepts_shape(shape, query))
    {
        return true;
    }
    const entt::entity entity = box3d::entity_from_shape(shape);
    for(int i = 0; i < count && query.plane_count < box3d::mover_plane_capacity; ++i)
    {
        const b3PlaneResult& result = results[i];
        auto& plane = query.planes[query.plane_count];
        plane.plane = result.plane;
        plane.pushLimit = FLT_MAX;
        plane.push = 0.0f;
        plane.clipVelocity = true;

        auto& contact = query.contacts[query.plane_count];
        contact.entity = entity;
        contact.shape = shape;
        contact.point = query.origin + box3d::from_b3(result.point);
        contact.normal = box3d::from_b3(result.plane.normal);
        // A mover plane's offset is how deep the capsule overlaps the surface.
        contact.separation = -result.plane.offset;
        ++query.plane_count;
    }
    return true;
}

/// Gathers the surfaces the mover touches where it is, unless it holds them already.
void collect_mover_planes(mover_query& query)
{
    if(query.planes_origin && *query.planes_origin == query.origin)
    {
        return;
    }
    query.planes_origin = query.origin;
    query.plane_count = 0;
    b3World_CollideMover(query.world->id,
                         box3d::to_b3_pos(query.origin),
                         &query.capsule,
                         query.filter,
                         &mover_plane_fcn,
                         &query);
}

/// @return The fraction of @p translation the mover can travel.
auto cast_mover(mover_query& query, const math::vec3& translation) -> float
{
    if(math::dot(translation, translation) <= 0.0f)
    {
        return 1.0f;
    }
    return b3World_CastMover(query.world->id,
                             box3d::to_b3_pos(query.origin),
                             &query.capsule,
                             box3d::to_b3(translation),
                             query.filter,
                             &mover_filter_fcn,
                             &query);
}

/// What the mover does with a surface over the slope limit while it slides.
enum class steep_planes
{
    /// It stands upright: a walk stops at it or goes along its foot, and never up it.
    are_walls,
    /// It keeps its slope: a fall slides down it.
    keep_their_slope,
};

/// Whether a surface of this normal carries a character, given the cosine of the slope limit.
auto is_walkable(const math::vec3& normal, float slope_cosine) -> bool
{
    return normal.y >= slope_cosine;
}

/// The flattest surface the slope limit lets the mover stand on, among those last collected; null without one.
auto find_walkable_contact(const mover_query& query, float slope_cosine) -> const box3d::mover_contact*
{
    const box3d::mover_contact* flattest = nullptr;
    for(int i = 0; i < query.plane_count; ++i)
    {
        const auto& contact = query.contacts[i];
        if(is_walkable(contact.normal, slope_cosine) && (flattest == nullptr || contact.normal.y > flattest->normal.y))
        {
            flattest = &contact;
        }
    }
    return flattest;
}

/// Whether the mover rests on a surface the slope limit lets it stand on, by the planes last collected.
auto touches_walkable_plane(const mover_query& query, float slope_cosine) -> bool
{
    return find_walkable_contact(query, slope_cosine) != nullptr;
}

/// What a grounded mover stands on: a surface it touches, or the one just below that stopped its way down, which it
/// takes @p query down to.
auto find_ground(entt::registry& registry, mover_query& query, float slope_cosine) -> character_ground
{
    const auto* contact = find_walkable_contact(query, slope_cosine);
    if(contact == nullptr)
    {
        query.origin.y -= box3d::mover_ground_reach;
        collect_mover_planes(query);
        contact = find_walkable_contact(query, slope_cosine);
    }
    return contact != nullptr ? character_ground{entt::handle{registry, contact->entity}, contact->normal}
                              : character_ground{};
}

/// Turns every collected plane that faces up but is over the slope limit into the wall the mover meets when it goes
/// straight towards it, as far away as the slope is.
void stand_steep_planes_upright(mover_query& query, float slope_cosine)
{
    constexpr float smallest_run = 1e-3f;
    for(int i = 0; i < query.plane_count; ++i)
    {
        b3Plane& plane = query.planes[i].plane;
        const math::vec3 normal = box3d::from_b3(plane.normal);
        const float run = std::sqrt(normal.x * normal.x + normal.z * normal.z);
        if(normal.y <= 0.0f || is_walkable(normal, slope_cosine) || run < smallest_run)
        {
            continue;
        }
        query.planes_origin.reset();
        plane.normal = {normal.x / run, 0.0f, normal.z / run};
        plane.offset /= run;
    }
}

/**
 * @brief Moves the mover towards origin + translation, sliding along whatever it hits.
 *
 * The collide / solve / cast loop from the Box3D mover sample: gather the planes at the
 * current position, ask the plane solver for the closest admissible delta, then sweep
 * that delta so nothing is tunnelled.
 */
void solve_mover_translation(mover_query& query, const math::vec3& translation, float slope_cosine, steep_planes steep)
{
    const math::vec3 target = query.origin + translation;
    for(int iteration = 0; iteration < box3d::mover_max_iterations; ++iteration)
    {
        collect_mover_planes(query);
        if(steep == steep_planes::are_walls)
        {
            stand_steep_planes_upright(query, slope_cosine);
        }
        const math::vec3 target_delta = target - query.origin;
        const b3PlaneSolverResult result = b3SolvePlanes(box3d::to_b3(target_delta), query.planes, query.plane_count);
        math::vec3 delta = box3d::from_b3(result.delta);
        const float fraction = cast_mover(query, delta);
        delta *= fraction;
        query.origin += delta;
        if(math::dot(delta, delta) < box3d::mover_tolerance * box3d::mover_tolerance)
        {
            break;
        }
    }
}

/// Spends what is left of a fall along the ground over the slope limit that stopped it.
void slide_down_steep_ground(mover_query& query, float remaining_fall, float slope_cosine)
{
    if(remaining_fall <= 0.0f)
    {
        return;
    }
    collect_mover_planes(query);
    if(query.plane_count > 0 && !touches_walkable_plane(query, slope_cosine))
    {
        solve_mover_translation(query,
                                math::vec3{0.0f, -remaining_fall, 0.0f},
                                slope_cosine,
                                steep_planes::keep_their_slope);
    }
}

/// Whether a contact is on a body the simulation moves.
auto is_dynamic_contact(const box3d::mover_contact& contact) -> bool
{
    return b3Shape_IsValid(contact.shape) && b3Body_GetType(b3Shape_GetBody(contact.shape)) == b3_dynamicBody;
}

/**
 * @brief Has the plane solver leave a gap to the dynamic bodies beside the mover.
 *
 * A walk ends a contact slop inside what stops it. The kinematic proxy there would shove a body of any mass out of
 * that overlap every step; with the gap, bodies move by push_dynamic_bodies alone. The gap is narrow, so a slow walk
 * touches the body again in the next step.
 */
void keep_off_dynamic_bodies(mover_query& query, float slope_cosine)
{
    constexpr float gap = 1e-3f;
    for(int i = 0; i < query.plane_count; ++i)
    {
        const auto& contact = query.contacts[i];
        if(!is_walkable(contact.normal, slope_cosine) && is_dynamic_contact(contact))
        {
            query.planes_origin.reset();
            // The solver lets a slop of overlap stay: that slop reaches the surface, the rest is the gap.
            query.planes[i].plane.offset += B3_LINEAR_SLOP + gap;
        }
    }
}

/// The impulse a walk has given a body in the running step.
struct walk_push
{
    b3BodyId body{};
    float impulse{0.0f};
};

using walk_pushes = physics_vector<walk_push, box3d::mover_plane_capacity>;

/// A body may touch the character with several shapes: they share what the walk may give it.
auto find_or_add_push(walk_pushes& pushes, b3BodyId body) -> walk_push&
{
    const auto is_same = [&](const walk_push& push)
    {
        return B3_ID_EQUALS(push.body, body);
    };
    const auto found = std::find_if(pushes.begin(), pushes.end(), is_same);
    if(found != pushes.end())
    {
        return *found;
    }
    pushes.push_back({body, 0.0f});
    return pushes.back();
}

/**
 * @brief Lets the character shove the dynamic bodies it touches in a step, one-sided: nothing pushes it back.
 * @param walk_velocity The walk it wants and the speed of the ground that carries it, in m/s: bodies in its way are
 *                      brought up to it, not the ground it walks on.
 * @param max_walk_impulse The most impulse the walk gives each body.
 * @param vertical_speed The rise or fall it met them with, in m/s, which nothing it lands on holds back.
 */
void push_dynamic_bodies(const mover_query& query,
                         const math::vec3& walk_velocity,
                         float max_walk_impulse,
                         float vertical_speed,
                         float slope_cosine)
{
    walk_pushes pushes;
    for(int i = 0; i < query.plane_count; ++i)
    {
        const auto& contact = query.contacts[i];
        if(!is_dynamic_contact(contact))
        {
            continue;
        }
        const b3BodyId body = b3Shape_GetBody(contact.shape);
        const b3Vec3 point = box3d::to_b3(contact.point);
        const b3Vec3 normal = b3Neg(query.planes[i].plane.normal);

        const float inv_mass = b3Body_GetInverseMass(body);
        const b3Matrix3 inv_inertia = b3Body_GetWorldInverseRotationalInertia(body);
        const b3Vec3 center = b3ToVec3(b3Body_GetWorldCenter(body));
        const b3Vec3 r = b3Sub(point, center);
        const b3Vec3 rn = b3Cross(r, normal);
        const float k = inv_mass + b3Dot(rn, b3MulMV(inv_inertia, rn));
        const float normal_mass = k > 0.0f ? 1.0f / k : 0.0f;

        const float body_speed = b3Dot(b3Body_GetWorldPointVelocity(body, b3ToPos(point)), normal);
        auto& push = find_or_add_push(pushes, body);
        float walk_impulse = 0.0f;
        if(!is_walkable(contact.normal, slope_cosine))
        {
            const float walk_speed = b3Dot(box3d::to_b3(walk_velocity), normal);
            walk_impulse = std::clamp(normal_mass * (walk_speed - body_speed), 0.0f, max_walk_impulse - push.impulse);
            push.impulse += walk_impulse;
        }
        // Only a rise or fall into the body counts: beside it, the walk alone pushes.
        const float met_speed = vertical_speed * normal.y;
        const float met_impulse = met_speed > 0.0f ? normal_mass * (met_speed - body_speed) : 0.0f;
        const float impulse = std::max(walk_impulse, met_impulse);
        if(impulse <= 0.0f)
        {
            continue;
        }
        b3Body_ApplyLinearImpulse(body, b3MulSV(impulse, normal), b3ToPos(point), true);
    }
}

/// Ends the part of a character's knockback that what it touches, and cannot stand on, stopped in this step. The
/// knockback is relative to the ground, which carries the character at @p ground_velocity.
void stop_knockback(const mover_query& query,
                    character_controller_component& comp,
                    const math::vec3& ground_velocity,
                    const math::vec3& blocked_velocity,
                    float slope_cosine)
{
    for(int i = 0; i < query.plane_count; ++i)
    {
        const auto& contact = query.contacts[i];
        if(is_walkable(contact.normal, slope_cosine) || !b3Shape_IsValid(contact.shape))
        {
            continue;
        }
        const b3BodyId body = b3Shape_GetBody(contact.shape);
        const math::vec3 velocity = box3d::get_point_velocity(body, contact.point) - ground_velocity;
        comp.set_knockback(stop_at_obstacle(comp.get_knockback(), contact.normal, velocity, blocked_velocity));
    }
}

/// What one step asks of the mover: the walk, the rise and the fall its velocity gives, and the limits it moves under.
struct mover_request
{
    math::vec3 walk{};
    float rise{0.0f};
    float fall{0.0f};
    float step_height{0.0f};
    float slope_cosine{0.0f};
};

struct mover_result
{
    /// The way down ended on something.
    bool landed{false};
    bool hit_ceiling{false};
    /// How far the mover ended above where its rise alone takes it.
    float stepped_up{0.0f};
};

/**
 * @brief Moves the mover up, along and down, by the rise, the walk and the fall of @p request.
 * @param step_allowance A lift for the walk alone, given back on the way down as far as the ground lets it.
 */
auto move_up_along_down(mover_query& query, const mover_request& request, float step_allowance) -> mover_result
{
    const math::vec3 up{0.0f, 1.0f, 0.0f};
    const float start_height = query.origin.y;
    mover_result result;

    float climbed = 0.0f;
    if(const float lift = step_allowance + request.rise; lift > 0.0f)
    {
        const float fraction = cast_mover(query, up * lift);
        climbed = lift * fraction;
        query.origin += up * climbed;
        result.hit_ceiling = fraction < 1.0f && request.rise > 0.0f;
    }

    solve_mover_translation(query, request.walk, request.slope_cosine, steep_planes::are_walls);

    const float way_down = std::max(0.0f, climbed - request.rise) + request.fall;
    if(way_down > 0.0f)
    {
        const float fraction = cast_mover(query, -up * way_down);
        query.origin -= up * (way_down * fraction);
        result.landed = fraction < 1.0f;
        slide_down_steep_ground(query, std::min(request.fall, way_down * (1.0f - fraction)), request.slope_cosine);
    }
    result.stepped_up = query.origin.y - (start_height + std::min(climbed, request.rise));
    return result;
}

/**
 * @brief Whether a step up leads onto ground the slope limit lets the character stand on.
 *
 * The capsule meets the edge of a stair with its round end, so the contact says nothing about the stair: the mover
 * tries places farther along the walk, up to a radius away, from the height the step may reach. A slope over the
 * limit is as steep at every one of them.
 * @param start Where the mover stood before the step.
 */
auto step_leads_to_walkable_ground(const mover_query& stepped, const math::vec3& start, const mover_request& request)
    -> bool
{
    constexpr int places = 4;
    const math::vec3 up{0.0f, 1.0f, 0.0f};
    const math::vec3 along{request.walk.x, 0.0f, request.walk.z};
    const float walked = math::length(along);
    if(walked <= 0.0f)
    {
        return false;
    }

    mover_query ahead = stepped;
    collect_mover_planes(ahead);
    if(touches_walkable_plane(ahead, request.slope_cosine))
    {
        return true;
    }

    const float lift = std::max(0.0f, start.y + request.rise + request.step_height - ahead.origin.y);
    ahead.origin += up * (lift * cast_mover(ahead, up * lift));
    const float lifted_height = ahead.origin.y;
    const math::vec3 stride = along * (ahead.cc->radius / (walked * float(places)));
    for(int place = 0; place < places; ++place)
    {
        ahead.origin.y = lifted_height;
        const float fraction = cast_mover(ahead, stride);
        ahead.origin += stride * fraction;
        const float way_down = lifted_height - start.y;
        ahead.origin -= up * (way_down * cast_mover(ahead, -up * way_down));
        collect_mover_planes(ahead);
        if(touches_walkable_plane(ahead, request.slope_cosine))
        {
            return true;
        }
        if(fraction < 1.0f)
        {
            return false;
        }
    }
    return false;
}

/// Moves the mover for one step, up steps no higher than the step height and never up ground over the slope limit.
auto walk_mover(mover_query& query, const mover_request& request) -> mover_result
{
    const math::vec3 start = query.origin;
    const mover_result stepped = move_up_along_down(query, request, request.step_height);
    if(stepped.stepped_up <= box3d::mover_tolerance || step_leads_to_walkable_ground(query, start, request))
    {
        return stepped;
    }
    query.origin = start;
    return move_up_along_down(query, request, 0.0f);
}

/// Pulls a character that walks down stairs or a slope onto the ground within one step below it.
/// @return Whether there was ground.
auto snap_to_ground_below(mover_query& query, float step_height) -> bool
{
    const math::vec3 down{0.0f, -step_height, 0.0f};
    const float fraction = cast_mover(query, down);
    if(fraction >= 1.0f)
    {
        return false;
    }
    query.origin += down * fraction;
    return true;
}

/// Whether the world step about to run moves the body an entity owns, rather than a sync that has placed it already.
auto is_moved_by_step(entt::handle entity) -> bool
{
    const b3BodyId body = find_body_id(entity);
    if(B3_IS_NULL(body) || b3Body_GetType(body) == b3_staticBody)
    {
        return false;
    }
    return b3LengthSquared(b3Body_GetLinearVelocity(body)) > 0.0f ||
           b3LengthSquared(b3Body_GetAngularVelocity(body)) > 0.0f;
}

/// Takes the mover along with the body it stands on, up to what stands in the way.
/// @return What of the move that stopped.
auto carry_mover(mover_query& query, const math::vec3& ride, entt::entity carrier, float slope_cosine, float dt)
    -> math::vec3
{
    if(ride == math::vec3{0.0f})
    {
        return ride;
    }
    const math::vec3 start = query.origin;
    query.carrier = carrier;
    query.carry_velocity = ride / dt;
    query.planes_origin.reset();
    const math::vec3 sideways{ride.x, 0.0f, ride.z};
    if(sideways != math::vec3{0.0f})
    {
        solve_mover_translation(query, sideways, slope_cosine, steep_planes::are_walls);
    }
    const math::vec3 lift{0.0f, ride.y, 0.0f};
    query.origin += lift * cast_mover(query, lift);
    query.carrier = entt::null;
    query.planes_origin.reset();
    const math::vec3 stopped = ride - (query.origin - start);
    return math::length(stopped) > box3d::mover_tolerance ? stopped : math::vec3{0.0f};
}

/// Keeps what the mover touches, and how fast it met it, for the contact events.
void keep_touched_surfaces(const box3d::world& world,
                           character_controller_component& comp,
                           box3d::character_controller& cc,
                           const mover_query& query)
{
    cc.touching.clear();
    if(!world.contacts.may_anyone_hear(contact_kind::collision))
    {
        return;
    }
    for(int i = 0; i < query.plane_count; ++i)
    {
        cc.touching.push_back(query.contacts[i]);
        auto& contact = cc.touching.back();
        if(b3Shape_IsValid(contact.shape))
        {
            const math::vec3 velocity = box3d::get_point_velocity(b3Shape_GetBody(contact.shape), contact.point);
            contact.speed =
                get_closing_speed(comp.get_approach(contact.normal), {velocity, velocity}, contact.normal);
            comp.meet_surface(contact.normal, velocity);
        }
    }
}

/// Adds the step's gravity to the free velocity, under the terminal speed and the damping of the character.
void integrate_free_velocity(const box3d::world& world,
                             const character_controller_component& comp,
                             box3d::character_controller& cc,
                             float dt)
{
    const math::vec3 gravity = box3d::from_b3(b3World_GetGravity(world.id)) * comp.get_gravity_scale();
    cc.velocity += gravity * dt;
    const float terminal = std::abs(comp.get_terminal_velocity());
    if(cc.velocity.y < -terminal)
    {
        cc.velocity.y = -terminal;
    }
    cc.velocity *= comp.get_damping_factor(dt);
}

/**
 * @brief One fixed step of the geometric character mover.
 *
 * A step-up / slide / step-down mover built on Box3D's mover queries: the free velocity takes
 * gravity, the mover goes up by the step height, along and back down (walk_mover), stays on
 * stairs and slopes it walks down, and what it then touches decides whether it stands on the
 * ground and clips its velocity. Ground over the slope limit holds nothing: it is a wall to
 * the walk, no step leads up it, and a fall slides down it.
 * What the ground moves by is no walk: it is added while the mover and the ground are at the same end of the step,
 * after the walk for a ground the world step moves and before it for one placed already.
 * Runs before the world step; the kinematic proxy is then driven to the new pose so it
 * pushes dynamic bodies and is seen by sensors at the end of the step.
 */
void step_character(box3d::world& world,
                    character_controller_component& comp,
                    box3d::character_controller& cc,
                    float dt)
{
    if(!b3Body_IsValid(cc.body) || !b3Body_IsEnabled(cc.body) || dt <= 0.0f)
    {
        cc.pending_displacement = math::vec3{0.0f};
        cc.touching.clear();
        return;
    }

    const bool was_grounded = cc.grounded;
    integrate_free_velocity(world, comp, cc, dt);

    // A move down is a fall: it slides down ground over the slope limit, which stops a walk.
    const math::vec3 moved_by = cc.pending_displacement;
    const math::vec3 drift = math::vec3{cc.velocity.x, 0.0f, cc.velocity.z} + comp.get_knockback();
    mover_request request;
    request.walk = math::vec3{moved_by.x, std::max(0.0f, moved_by.y), moved_by.z} + drift * dt;
    request.rise = std::max(0.0f, cc.velocity.y * dt);
    request.fall = std::max(0.0f, -cc.velocity.y * dt) + std::max(0.0f, -moved_by.y);
    request.step_height = std::max(comp.get_step_height(), 0.0f);
    request.slope_cosine = std::cos(math::radians(comp.get_slope_limit()));
    cc.pending_displacement = math::vec3{0.0f};

    mover_query query = make_mover_query(world, cc);

    const entt::handle carrier = comp.get_ground_entity();
    const auto carry = [&]
    {
        auto& ride = comp.get_ride();
        ride.stopped_move = carry_mover(query, ride.step_move, carrier.entity(), request.slope_cosine, dt);
    };
    const bool is_ground_ahead = !is_moved_by_step(carrier);
    if(is_ground_ahead)
    {
        carry();
    }
    const math::vec3 start = query.origin;

    const mover_result moved = walk_mover(query, request);
    if(moved.hit_ceiling)
    {
        cc.velocity.y = 0.0f;
    }
    bool landed = moved.landed;
    if(!landed && cc.velocity.y <= 0.0f && was_grounded && !cc.jumping && request.step_height > 0.0f)
    {
        landed = snap_to_ground_below(query, request.step_height);
    }

    // Resolve residual overlap and read the supporting planes.
    collect_mover_planes(query);
    keep_off_dynamic_bodies(query, request.slope_cosine);
    const b3PlaneSolverResult resolve = b3SolvePlanes(b3Vec3_zero, query.planes, query.plane_count);
    query.origin += box3d::from_b3(resolve.delta);

    // A landing that registered no planes stopped within the contact slop; treat it as
    // ground. A landing on nothing but steep planes is a slide, not ground.
    cc.grounded = touches_walkable_plane(query, request.slope_cosine) || (landed && query.plane_count == 0);
    if(cc.grounded)
    {
        cc.jumping = false;
        if(cc.velocity.y < 0.0f)
        {
            cc.velocity.y = 0.0f;
        }
    }

    cc.velocity = box3d::from_b3(b3ClipVector(box3d::to_b3(cc.velocity), query.planes, query.plane_count));

    const math::vec3 ground_velocity = comp.get_ride().step_move / dt;
    const math::vec3 own_velocity = math::vec3{request.walk.x, 0.0f, request.walk.z} / dt;
    const math::vec3 walk_velocity = own_velocity + ground_velocity;
    // Ground that carries the character already holds its fall.
    const float vertical_speed = was_grounded ? 0.0f : (request.rise - request.fall) / dt;
    // Before it pushes them, while they still move as it met them.
    comp.add_approach(own_velocity, ground_velocity + math::vec3{0.0f, vertical_speed, 0.0f});
    keep_touched_surfaces(world, comp, cc, query);
    push_dynamic_bodies(query, walk_velocity, comp.get_push_strength() * dt, vertical_speed, request.slope_cosine);
    const math::vec3 blocked_velocity = (request.walk - (query.origin - start)) / dt;
    stop_knockback(query, comp, ground_velocity, blocked_velocity, request.slope_cosine);
    comp.slow_knockback(cc.grounded, dt);

    cc.position = query.origin;

    cc.velocity += comp.get_kept_velocity(cc.grounded);
    comp.set_ground(cc.grounded,
                    cc.grounded ? find_ground(*comp.get_owner().registry(), query, request.slope_cosine)
                                : character_ground{});
    if(cc.grounded)
    {
        // On the ground only move(), a knockback and the ground itself carry the character along.
        cc.velocity.x = 0.0f;
        cc.velocity.z = 0.0f;
    }
    if(!is_ground_ahead)
    {
        // The search for the ground moved the query.
        query.origin = cc.position;
        carry();
        cc.position = query.origin;
    }

    b3WorldTransform target;
    target.p = box3d::to_b3_pos(cc.position);
    target.q = box3d::identity_quat();
    b3Body_SetTargetTransform(cc.body, target, dt, true);
    restart_sleep_while_moving(world, cc.body);
}

/// Lets a character down onto a body that went down under it in the world step.
void follow_ground_down(box3d::world& world,
                        character_controller_component& comp,
                        box3d::character_controller& cc,
                        float dt)
{
    const b3BodyId ground = find_body_id(comp.get_ground_entity());
    if(B3_IS_NULL(ground) || b3Body_GetType(ground) != b3_dynamicBody || !b3Body_IsValid(cc.body))
    {
        return;
    }
    const float rise = box3d::get_point_velocity(ground, cc.position).y * dt;
    if(rise > -box3d::mover_tolerance)
    {
        return;
    }
    mover_query query = make_mover_query(world, cc);
    if(snap_to_ground_below(query, math::max(comp.get_step_height(), 0.0f)))
    {
        cc.position = query.origin;
    }
}

void make_character_controller_body(box3d::world& world, entt::handle entity, character_controller_component& comp)
{
    auto& cc = entity.emplace<box3d::character_controller>();
    cc.radius = std::max(comp.get_radius(), box3d::min_half_extent);
    cc.half_segment = std::max((comp.get_height() - 2.0f * comp.get_radius()) * 0.5f, 0.0f);
    cc.category_bits = get_layer_bits(entity);
    cc.mask_bits = box3d::to_filter_bits(comp.get_collision_mask().mask);
    cc.velocity = math::vec3{0.0f};
    cc.pending_displacement = math::vec3{0.0f};
    cc.grounded = false;
    cc.jumping = false;

    if(const auto* transform = entity.try_get<transform_component>())
    {
        cc.position = transform->get_position_global() + comp.get_center();
        cc.rotation = transform->get_rotation_global();
    }

    b3BodyDef def = b3DefaultBodyDef();
    def.type = b3_kinematicBody;
    def.position = box3d::to_b3_pos(cc.position);
    def.rotation = box3d::identity_quat();
    def.userData = box3d::encode_entity(entity.entity());
    def.enableSleep = false;
    def.isEnabled = entity.all_of<active_component>();
    // Recycled manifolds cause ghost collisions on characters.
    def.enableContactRecycling = false;
    cc.body = b3CreateBody(world.id, &def);
    if(B3_IS_NULL(cc.body))
    {
        APPLOG_ERROR("box3d: failed to create character proxy body");
        return;
    }

    b3ShapeDef shape_def = make_shape_def(entity, box3d::make_filter(cc.category_bits, cc.mask_bits));
    shape_def.baseMaterial.userMaterialId = box3d::character_material;
    // Nothing else gives this body its mass.
    shape_def.updateBodyMass = true;

    if(2.0f * cc.half_segment < B3_MIN_CAPSULE_LENGTH)
    {
        b3Sphere sphere;
        sphere.center = b3Vec3_zero;
        sphere.radius = cc.radius;
        cc.shape = b3CreateSphereShape(cc.body, &shape_def, &sphere);
    }
    else
    {
        const b3Capsule capsule = make_mover_capsule(cc);
        cc.shape = b3CreateCapsuleShape(cc.body, &shape_def, &capsule);
    }
}

void release_character_controller(box3d::character_controller& cc)
{
    if(b3Body_IsValid(cc.body))
    {
        b3DestroyBody(cc.body);
    }
    cc.body = {};
    cc.shape = {};
    cc.touching.clear();
    cc.pending_displacement = math::vec3{0.0f};
}

void destroy_character_controller_body(box3d::world& world, entt::handle entity, bool from_cc_component)
{
    auto* cc = entity.try_get<box3d::character_controller>();
    if(cc)
    {
        // Same contract as rigid bodies: the tracked pairs leave the graph with it, and
        // are reported unless we are inside an entity teardown that already reported them.
        const bool notify = !scene::is_destroy_suppressed();

        world.contacts.release(entity, unravel::contact_end_reason::other_disabled, notify);

        release_character_controller(*cc);
    }
    if(from_cc_component)
    {
        entity.remove<box3d::character_controller>();
    }
}

void connect_ragdoll_controller(box3d::world& world, entt::handle owner, box3d::ragdoll& ragdoll);

/// A proxy body made again lost the filter joints that kept it apart from the character's own ragdoll.
void reconnect_own_ragdoll(box3d::world& world, entt::handle controller, entt::entity ragdoll_entity)
{
    auto& registry = *controller.registry();
    auto* ragdoll = registry.valid(ragdoll_entity) ? registry.try_get<box3d::ragdoll>(ragdoll_entity) : nullptr;
    if(ragdoll == nullptr)
    {
        return;
    }
    const auto is_gone = [](b3JointId id)
    {
        return !b3Joint_IsValid(id);
    };
    ragdoll->filters.erase(std::remove_if(ragdoll->filters.begin(), ragdoll->filters.end(), is_gone),
                           ragdoll->filters.end());
    connect_ragdoll_controller(world, entt::handle(registry, ragdoll_entity), *ragdoll);
}

void sync_character_controller_body(box3d::world& world, character_controller_component& comp, bool force = false)
{
    auto owner = comp.get_owner();
    if(force)
    {
        destroy_character_controller_body(world, owner, true);
        make_character_controller_body(world, owner, comp);
    }
    else
    {
        auto* cc = owner.try_get<box3d::character_controller>();
        if(!cc || !b3Body_IsValid(cc->body))
        {
            return;
        }
        // Geometry and filtering are baked into the proxy shape; everything else is read
        // from the component when the mover steps.
        if(comp.is_property_dirty(character_controller_property::shape) ||
           comp.is_property_dirty(character_controller_property::skin_width) ||
           comp.is_property_dirty(character_controller_property::layer))
        {
            const math::vec3 velocity = cc->velocity;
            const math::vec3 pending = cc->pending_displacement;
            const bool grounded = cc->grounded;
            const entt::entity own_ragdoll = cc->own_ragdoll;
            destroy_character_controller_body(world, owner, true);
            make_character_controller_body(world, owner, comp);
            if(auto* rebuilt = owner.try_get<box3d::character_controller>())
            {
                rebuilt->velocity = velocity;
                rebuilt->pending_displacement = pending;
                rebuilt->grounded = grounded;
                reconnect_own_ragdoll(world, owner, own_ragdoll);
            }
        }
    }
    comp.set_dirty(system_id, false);
}

void set_character_pose(box3d::character_controller& cc, const math::vec3& position, const math::quat& rotation)
{
    cc.position = position;
    cc.rotation = rotation;
    if(b3Body_IsValid(cc.body))
    {
        b3Body_SetTransform(cc.body, box3d::to_b3_pos(position), box3d::identity_quat());
    }
}

auto to_physics_cc(box3d::world& world, transform_component& transform, character_controller_component& comp) -> bool
{
    const bool transform_dirty = transform.is_dirty(system_id);
    const bool cc_dirty = comp.is_dirty(system_id);
    sync_character_controller_body(world, comp);
    auto owner = comp.get_owner();
    auto* cc = owner.try_get<box3d::character_controller>();
    if(!cc || !b3Body_IsValid(cc->body))
    {
        return false;
    }
    if(transform_dirty || cc_dirty)
    {
        set_character_pose(*cc, transform.get_position_global() + comp.get_center(), transform.get_rotation_global());
        return true;
    }
    return false;
}

auto from_physics_cc(box3d::world& /*world*/, transform_component& transform, character_controller_component& comp)
    -> bool
{
    auto owner = comp.get_owner();
    auto* cc = owner.try_get<box3d::character_controller>();
    if(!cc || !b3Body_IsValid(cc->body))
    {
        return false;
    }
    // The mover never rotates; the ECS rotation stays authoritative.
    const bool changed = transform.set_position_and_rotation_global(cc->position - comp.get_center(),
                                                                    transform.get_rotation_global(),
                                                                    box3d::character_sync_epsilon);

    comp.set_velocity_internal(cc->velocity + comp.get_knockback());
    // Resolved before the bit is cleared, as for bodies: a later local-space write must still raise it.
    transform.resolve_transform_global();
    transform.set_dirty(system_id, false);
    comp.set_dirty(system_id, false);
    return changed;
}

// --- forces ------------------------------------------------------------------------------

auto add_force(b3BodyId body, const b3Vec3& force, force_mode mode) -> bool
{
    if(b3LengthSquared(force) <= 0.0f)
    {
        return false;
    }
    switch(mode)
    {
        case force_mode::force:
            b3Body_ApplyForceToCenter(body, force, true);
            break;
        case force_mode::acceleration:
            b3Body_ApplyForceToCenter(body, b3MulSV(b3Body_GetMass(body), force), true);
            break;
        case force_mode::impulse:
            b3Body_ApplyLinearImpulseToCenter(body, force, true);
            break;
        case force_mode::velocity_change:
            b3Body_SetLinearVelocity(body, b3Add(b3Body_GetLinearVelocity(body), force));
            b3Body_SetAwake(body, true);
            break;
    }
    return true;
}

auto add_torque(b3BodyId body, const b3Vec3& torque, force_mode mode) -> bool
{
    if(b3LengthSquared(torque) <= 0.0f)
    {
        return false;
    }
    switch(mode)
    {
        case force_mode::force:
            b3Body_ApplyTorque(body, torque, true);
            break;
        case force_mode::acceleration:
        {
            // Angular acceleration: torque = I * alpha, with I in world space.
            const b3Matrix3 inv_inertia = b3Body_GetWorldInverseRotationalInertia(body);
            const b3Matrix3 inertia = b3InvertMatrix(inv_inertia);
            b3Body_ApplyTorque(body, b3MulMV(inertia, torque), true);
            break;
        }
        case force_mode::impulse:
            b3Body_ApplyAngularImpulse(body, torque, true);
            break;
        case force_mode::velocity_change:
            b3Body_SetAngularVelocity(body, b3Add(b3Body_GetAngularVelocity(body), torque));
            b3Body_SetAwake(body, true);
            break;
    }
    return true;
}

/// Flushes pending prefab/spawn dirty state so an impulse hits a correct dynamic body.
auto prepare_dynamic_body(box3d::world& world, physics_component& comp) -> box3d::rigidbody*
{
    auto owner = comp.get_owner();
    const bool force_recreate = !owner.all_of<box3d::rigidbody>();
    sync_physics_body(world, comp, force_recreate);

    auto* body = owner.try_get<box3d::rigidbody>();
    if(!body || !b3Body_IsValid(body->body) || b3Body_GetInverseMass(body->body) <= 0.0f)
    {
        return nullptr;
    }
    return body;
}

// --- joints ------------------------------------------------------------------------------

/// Box3D turns revolute and spherical joints about the frame's z axis; the engine's joint axis is X.
auto get_z_to_x_rotation() -> math::quat
{
    return math::angleAxis(math::half_pi<float>(), math::vec3{0.0f, 1.0f, 0.0f});
}

/// Box3D wheels spin about z and travel along x; the engine spins about X and travels along Y.
auto get_wheel_frame_rotation() -> math::quat
{
    const math::mat3 axes(math::vec3{0.0f, 1.0f, 0.0f}, math::vec3{0.0f, 0.0f, 1.0f}, math::vec3{1.0f, 0.0f, 0.0f});
    return math::normalize(math::quat_cast(axes));
}

/// Turns an engine joint frame into the Box3D frame of a joint type.
auto get_joint_axis_rotation(joint_type type) -> math::quat
{
    switch(type)
    {
        case joint_type::hinge:
        case joint_type::ball:
            return get_z_to_x_rotation();
        case joint_type::wheel:
            return get_wheel_frame_rotation();
        case joint_type::fixed:
        case joint_type::slider:
        case joint_type::distance:
        default:
            return math::identity<math::quat>();
    }
}

/// Whether a dynamic body goes along with one that moves, as a crate on a platform does.
auto is_carried_by(b3BodyId body, b3BodyId carrier) -> bool
{
    if(b3Body_GetType(body) != b3_dynamicBody)
    {
        return false;
    }
    const b3Vec3 speed = b3Body_GetWorldPointVelocity(carrier, b3Body_GetWorldCenter(body));
    return b3Distance(b3Body_GetLinearVelocity(body), speed) < 0.5f * b3Length(speed);
}

/// Where a body stands for what is attached to it: at its transform when it follows that, which a kinematic body may
/// still be on its way to. What it carries is on the same way, so for that it stands where its body is.
auto get_attachment_pose(entt::const_handle entity, b3BodyId body, b3BodyId other) -> b3WorldTransform
{
    const auto* comp = entity ? entity.try_get<physics_component>() : nullptr;
    if(comp != nullptr && comp->get_body_type() != rigidbody_type::dynamic && !is_carried_by(other, body))
    {
        return make_world_transform(read_pose(entity.get<transform_component>()));
    }
    return b3Body_GetTransform(body);
}

/// A world frame in the space of a body at @p pose.
auto make_local_frame(const b3WorldTransform& pose, const math::vec3& position, const math::quat& rotation)
    -> b3Transform
{
    b3Transform frame = b3InvMulWorldTransforms(pose, make_world_transform(body_pose{position, rotation}));
    frame.q = b3NormalizeQuat(frame.q);
    return frame;
}

auto to_threshold(float value) -> float
{
    return value > 0.0f ? value : FLT_MAX;
}

auto clamp_cone_angle(float degrees) -> float
{
    return math::radians(math::clamp(degrees, 0.0f, MAX_CONE_ANGLE));
}

auto clamp_joint_angle(float degrees) -> float
{
    // Box3D keeps revolute and twist limits inside +-0.99 pi.
    const float max_radians = 0.99f * math::pi<float>();
    return math::clamp(math::radians(degrees), -max_radians, max_radians);
}

void destroy_joint_id(b3JointId& id)
{
    if(B3_IS_NON_NULL(id) && b3Joint_IsValid(id))
    {
        b3DestroyJoint(id, true);
    }
    id = b3_nullJointId;
}

void fill_joint_base(b3JointDef& base, const box3d::joint& joint, const joint_component& comp)
{
    base.bodyIdA = joint.body_a;
    base.bodyIdB = joint.body_b;
    base.localFrameA = joint.frame_a;
    base.localFrameB = joint.frame_b;
    base.collideConnected = comp.get_collide_connected();
    base.forceThreshold = to_threshold(comp.get_break_force());
    base.torqueThreshold = to_threshold(comp.get_break_torque());
    base.userData = box3d::encode_entity(comp.get_owner().entity());
}

/// Motor settings for a joint whose motor is off: a motor at rest with the friction as its torque.
auto get_motor_speed(const joint_component& comp) -> float
{
    return comp.get_motor().enabled ? comp.get_motor().speed : 0.0f;
}

auto get_motor_force(const joint_component& comp) -> float
{
    return comp.get_motor().enabled ? comp.get_motor().max_force : comp.get_friction();
}

auto is_motor_on(const joint_component& comp) -> bool
{
    return comp.get_motor().enabled || comp.get_friction() > 0.0f;
}

void tune_hinge(b3JointId id, const joint_component& comp)
{
    const auto& limits = comp.get_limits();
    const auto& spring = comp.get_spring();
    b3RevoluteJoint_EnableLimit(id, limits.enabled);
    b3RevoluteJoint_SetLimits(id,
                              clamp_joint_angle(std::min(limits.lower, limits.upper)),
                              clamp_joint_angle(std::max(limits.lower, limits.upper)));
    b3RevoluteJoint_EnableSpring(id, spring.enabled);
    b3RevoluteJoint_SetSpringHertz(id, spring.frequency);
    b3RevoluteJoint_SetSpringDampingRatio(id, spring.damping_ratio);
    b3RevoluteJoint_SetTargetAngle(id, clamp_joint_angle(spring.target));
    b3RevoluteJoint_EnableMotor(id, is_motor_on(comp));
    b3RevoluteJoint_SetMotorSpeed(id, math::radians(get_motor_speed(comp)));
    b3RevoluteJoint_SetMaxMotorTorque(id, get_motor_force(comp));
}

void tune_slider(b3JointId id, const joint_component& comp)
{
    const auto& limits = comp.get_limits();
    const auto& spring = comp.get_spring();
    b3PrismaticJoint_EnableLimit(id, limits.enabled);
    b3PrismaticJoint_SetLimits(id, std::min(limits.lower, limits.upper), std::max(limits.lower, limits.upper));
    b3PrismaticJoint_EnableSpring(id, spring.enabled);
    b3PrismaticJoint_SetSpringHertz(id, spring.frequency);
    b3PrismaticJoint_SetSpringDampingRatio(id, spring.damping_ratio);
    b3PrismaticJoint_SetTargetTranslation(id, spring.target);
    b3PrismaticJoint_EnableMotor(id, is_motor_on(comp));
    b3PrismaticJoint_SetMotorSpeed(id, get_motor_speed(comp));
    b3PrismaticJoint_SetMaxMotorForce(id, get_motor_force(comp));
}

void tune_ball(b3JointId id, const joint_component& comp)
{
    const auto& limits = comp.get_limits();
    const auto& spring = comp.get_spring();
    b3SphericalJoint_EnableConeLimit(id, limits.enabled);
    b3SphericalJoint_SetConeLimit(id, clamp_cone_angle(limits.cone_angle));
    b3SphericalJoint_EnableTwistLimit(id, limits.enabled);
    b3SphericalJoint_SetTwistLimits(id,
                                    clamp_joint_angle(std::min(limits.lower, limits.upper)),
                                    clamp_joint_angle(std::max(limits.lower, limits.upper)));
    b3SphericalJoint_EnableSpring(id, spring.enabled);
    b3SphericalJoint_SetSpringHertz(id, spring.frequency);
    b3SphericalJoint_SetSpringDampingRatio(id, spring.damping_ratio);
    // The target is in the engine's joint frame, where X twists; Box3D's frame is that one turned so Z twists.
    const math::quat to_box3d_frame = get_z_to_x_rotation();
    const math::quat target = math::quat(math::radians(spring.target_rotation));
    b3SphericalJoint_SetTargetRotation(id,
                                       box3d::to_b3(math::normalize(glm::inverse(to_box3d_frame) * target *
                                                                    to_box3d_frame)));
    // A ball joint has no motor speed to drive: its motor is its friction.
    b3SphericalJoint_EnableMotor(id, comp.get_friction() > 0.0f);
    b3SphericalJoint_SetMotorVelocity(id, b3Vec3_zero);
    b3SphericalJoint_SetMaxMotorTorque(id, comp.get_friction());
}

void tune_distance(b3JointId id, const box3d::joint& joint, const joint_component& comp)
{
    const auto& limits = comp.get_limits();
    const auto& spring = comp.get_spring();
    // A distance joint without a spring is a rigid rod; a rope is a spring of no stiffness inside its limits.
    const bool soft = spring.enabled || limits.enabled;
    b3DistanceJoint_SetLength(id, comp.get_distance() > 0.0f ? comp.get_distance() : joint.length);
    b3DistanceJoint_EnableSpring(id, soft);
    b3DistanceJoint_SetSpringHertz(id, spring.enabled ? spring.frequency : 0.0f);
    b3DistanceJoint_SetSpringDampingRatio(id, spring.damping_ratio);
    b3DistanceJoint_EnableLimit(id, limits.enabled);
    b3DistanceJoint_SetLengthRange(id,
                                   std::max(std::min(limits.lower, limits.upper), 0.0f),
                                   std::max(std::max(limits.lower, limits.upper), 0.0f));
    b3DistanceJoint_EnableMotor(id, is_motor_on(comp));
    b3DistanceJoint_SetMotorSpeed(id, get_motor_speed(comp));
    b3DistanceJoint_SetMaxMotorForce(id, get_motor_force(comp));
}

void tune_wheel(b3JointId id, const joint_component& comp)
{
    const auto& limits = comp.get_limits();
    const auto& spring = comp.get_spring();
    const auto& steering = comp.get_steering();
    b3WheelJoint_EnableSuspension(id, spring.enabled);
    b3WheelJoint_SetSuspensionHertz(id, spring.frequency);
    b3WheelJoint_SetSuspensionDampingRatio(id, spring.damping_ratio);
    b3WheelJoint_EnableSuspensionLimit(id, limits.enabled);
    b3WheelJoint_SetSuspensionLimits(id, std::min(limits.lower, limits.upper), std::max(limits.lower, limits.upper));
    b3WheelJoint_EnableSpinMotor(id, is_motor_on(comp));
    b3WheelJoint_SetSpinMotorSpeed(id, math::radians(get_motor_speed(comp)));
    b3WheelJoint_SetMaxSpinTorque(id, get_motor_force(comp));
    b3WheelJoint_SetSteeringHertz(id, wheel_steering_hertz);
    b3WheelJoint_SetSteeringDampingRatio(id, wheel_steering_damping_ratio);
    b3WheelJoint_SetMaxSteeringTorque(id, steering.max_torque);
    const float limit = math::radians(math::clamp(std::abs(steering.limit), 0.0f, box3d::max_steering_degrees));
    b3WheelJoint_SetSteeringLimits(id, -limit, limit);
    b3WheelJoint_SetTargetSteeringAngle(id, math::clamp(math::radians(steering.angle), -limit, limit));
}

auto is_wheel_square_to_suspension(const box3d::joint& joint) -> bool
{
    const b3Quat frame_a = b3MulQuat(b3Body_GetRotation(joint.body_a), joint.frame_a.q);
    const b3Quat frame_b = b3MulQuat(b3Body_GetRotation(joint.body_b), joint.frame_b.q);
    const b3Vec3 suspension_axis = b3RotateVector(frame_a, b3Vec3_axisX);
    const b3Vec3 spin_axis = b3RotateVector(frame_b, b3Vec3_axisZ);
    return std::abs(b3Dot(suspension_axis, spin_axis)) < wheel_steering_max_axis_cosine;
}

/// Checked before every step: a wheel knocked far off square stops steering until its joint has turned it back.
void apply_wheel_steering(const box3d::joint& joint, const joint_component& comp)
{
    const bool steers = comp.get_steering().enabled && is_wheel_square_to_suspension(joint);
    b3WheelJoint_EnableSteering(joint.id, steers);
    b3WheelJoint_EnableSteeringLimit(joint.id, steers);
}

void tune_fixed(b3JointId id, const joint_component& comp)
{
    const auto& spring = comp.get_spring();
    const float hertz = spring.enabled ? spring.frequency : 0.0f;
    b3WeldJoint_SetLinearHertz(id, hertz);
    b3WeldJoint_SetAngularHertz(id, hertz);
    b3WeldJoint_SetLinearDampingRatio(id, spring.damping_ratio);
    b3WeldJoint_SetAngularDampingRatio(id, spring.damping_ratio);
}

void tune_joint(box3d::joint& joint, const joint_component& comp)
{
    if(B3_IS_NULL(joint.id) || !b3Joint_IsValid(joint.id))
    {
        return;
    }
    b3Joint_SetCollideConnected(joint.id, comp.get_collide_connected());
    b3Joint_SetForceThreshold(joint.id, to_threshold(comp.get_break_force()));
    b3Joint_SetTorqueThreshold(joint.id, to_threshold(comp.get_break_torque()));
    switch(comp.get_type())
    {
        case joint_type::fixed:
            tune_fixed(joint.id, comp);
            break;
        case joint_type::hinge:
            tune_hinge(joint.id, comp);
            break;
        case joint_type::slider:
            tune_slider(joint.id, comp);
            break;
        case joint_type::ball:
            tune_ball(joint.id, comp);
            break;
        case joint_type::distance:
            tune_distance(joint.id, joint, comp);
            break;
        case joint_type::wheel:
            tune_wheel(joint.id, comp);
            break;
    }
    b3Joint_WakeBodies(joint.id);
}

auto create_joint_id(box3d::world& world, const box3d::joint& joint, const joint_component& comp) -> b3JointId
{
    switch(comp.get_type())
    {
        case joint_type::fixed:
        {
            b3WeldJointDef def = b3DefaultWeldJointDef();
            fill_joint_base(def.base, joint, comp);
            return b3CreateWeldJoint(world.id, &def);
        }
        case joint_type::hinge:
        {
            b3RevoluteJointDef def = b3DefaultRevoluteJointDef();
            fill_joint_base(def.base, joint, comp);
            return b3CreateRevoluteJoint(world.id, &def);
        }
        case joint_type::slider:
        {
            b3PrismaticJointDef def = b3DefaultPrismaticJointDef();
            fill_joint_base(def.base, joint, comp);
            return b3CreatePrismaticJoint(world.id, &def);
        }
        case joint_type::ball:
        {
            b3SphericalJointDef def = b3DefaultSphericalJointDef();
            fill_joint_base(def.base, joint, comp);
            return b3CreateSphericalJoint(world.id, &def);
        }
        case joint_type::distance:
        {
            b3DistanceJointDef def = b3DefaultDistanceJointDef();
            fill_joint_base(def.base, joint, comp);
            def.length = std::max(comp.get_distance() > 0.0f ? comp.get_distance() : joint.length, B3_LINEAR_SLOP);
            return b3CreateDistanceJoint(world.id, &def);
        }
        case joint_type::wheel:
        {
            b3WheelJointDef def = b3DefaultWheelJointDef();
            fill_joint_base(def.base, joint, comp);
            return b3CreateWheelJoint(world.id, &def);
        }
    }
    return b3_nullJointId;
}

/// Reads the frames from where the joint entity and both bodies stand now.
void place_joint_frames(box3d::joint& joint, joint_component& comp)
{
    const math::transform frame = comp.get_frame_global();
    const math::quat rotation = math::normalize(frame.get_rotation() * get_joint_axis_rotation(comp.get_type()));
    const b3WorldTransform pose_a = get_attachment_pose(comp.get_body_a(), joint.body_a, joint.body_b);
    const b3WorldTransform pose_b = get_attachment_pose(comp.get_resolved_body_b(), joint.body_b, joint.body_a);
    joint.frame_a = make_local_frame(pose_a, frame.get_position(), rotation);
    if(comp.get_type() == joint_type::distance)
    {
        // The distance joint holds a point of body B: its origin moved by the connected anchor.
        const math::vec3 point_b =
            box3d::from_b3_pos(b3TransformWorldPoint(pose_b, box3d::to_b3(comp.get_connected_anchor())));
        joint.frame_b = make_local_frame(pose_b, point_b, rotation);
        joint.length = math::distance(frame.get_position(), point_b);
    }
    else
    {
        joint.frame_b = make_local_frame(pose_b, frame.get_position(), rotation);
    }
    joint.has_frames = true;
}

void break_joint(box3d::world& world, entt::handle owner, box3d::joint& joint, joint_component& comp)
{
    if(comp.get_state().is_broken)
    {
        return;
    }
    const math::vec3 force = B3_IS_NON_NULL(joint.id) && b3Joint_IsValid(joint.id)
                                 ? box3d::from_b3(b3Joint_GetConstraintForce(joint.id))
                                 : math::vec3{0.0f};
    const math::vec3 torque = B3_IS_NON_NULL(joint.id) && b3Joint_IsValid(joint.id)
                                  ? box3d::from_b3(b3Joint_GetConstraintTorque(joint.id))
                                  : math::vec3{0.0f};
    destroy_joint_id(joint.id);
    auto& state = comp.get_state();
    state.is_broken = true;
    state.is_active = false;
    state.force = force;
    state.torque = torque;
    world.broken_joints.push_back({owner.entity(), force, torque});
}

void sync_joint(box3d::world& world, joint_component& comp)
{
    auto owner = comp.get_owner();
    auto& joint = owner.get_or_emplace<box3d::joint>();
    auto& state = comp.get_state();
    if(comp.take_requested_repair() && state.is_broken)
    {
        state.is_broken = false;
        comp.set_needs_rebuild(true);
    }
    // A destroyed body lets the joint go: falling back to the world or to the joint's own entity would hold the
    // other body by frames measured on the body that is gone.
    if(comp.take_requested_break() || comp.is_body_missing())
    {
        break_joint(world, owner, joint, comp);
    }
    if(state.is_broken)
    {
        comp.set_dirty(system_id, false);
        return;
    }
    const b3BodyId body_a = comp.get_body_a() ? find_body_id(comp.get_body_a()) : world.ground;
    const b3BodyId body_b = find_body_id(comp.get_resolved_body_b());
    if(B3_IS_NULL(body_a) || B3_IS_NULL(body_b) || B3_ID_EQUALS(body_a, body_b))
    {
        // A body still loading or gone: the joint waits for it.
        destroy_joint_id(joint.id);
        state.is_active = false;
        return;
    }
    const bool is_alive = B3_IS_NON_NULL(joint.id) && b3Joint_IsValid(joint.id);
    const bool bodies_changed = !B3_ID_EQUALS(joint.body_a, body_a) || !B3_ID_EQUALS(joint.body_b, body_b);
    joint.body_a = body_a;
    joint.body_b = body_b;
    // A body made again (a reload, a type change) keeps its place on the entity, so the frames stay valid.
    if(comp.needs_rebuild() || !joint.has_frames)
    {
        place_joint_frames(joint, comp);
    }
    if(comp.needs_rebuild() || !is_alive || bodies_changed)
    {
        destroy_joint_id(joint.id);
        joint.id = create_joint_id(world, joint, comp);
        joint.has_previous_angle = false;
        comp.set_needs_rebuild(false);
        tune_joint(joint, comp);
    }
    else if(comp.is_dirty(system_id))
    {
        tune_joint(joint, comp);
    }
    comp.set_dirty(system_id, false);
    state.is_active = B3_IS_NON_NULL(joint.id);
    if(state.is_active && comp.get_type() == joint_type::wheel)
    {
        apply_wheel_steering(joint, comp);
    }
}

void read_joint_state(box3d::joint& joint, joint_component& comp, float dt)
{
    auto& state = comp.get_state();
    if(B3_IS_NULL(joint.id) || !b3Joint_IsValid(joint.id))
    {
        return;
    }
    state.force = box3d::from_b3(b3Joint_GetConstraintForce(joint.id));
    state.torque = box3d::from_b3(b3Joint_GetConstraintTorque(joint.id));
    float angle = state.angle;
    switch(comp.get_type())
    {
        case joint_type::hinge:
            angle = math::degrees(b3RevoluteJoint_GetAngle(joint.id));
            break;
        case joint_type::ball:
            angle = math::degrees(b3SphericalJoint_GetTwistAngle(joint.id));
            break;
        case joint_type::slider:
            state.position = b3PrismaticJoint_GetTranslation(joint.id);
            state.speed = b3PrismaticJoint_GetSpeed(joint.id);
            break;
        case joint_type::distance:
            state.position = b3DistanceJoint_GetCurrentLength(joint.id);
            break;
        case joint_type::wheel:
            angle = math::degrees(b3WheelJoint_GetSteeringAngle(joint.id));
            state.speed = math::degrees(b3WheelJoint_GetSpinSpeed(joint.id));
            break;
        case joint_type::fixed:
            break;
    }
    if(comp.get_type() == joint_type::hinge || comp.get_type() == joint_type::ball)
    {
        float delta = angle - joint.previous_angle;
        // The angle wraps at +-180 degrees.
        delta = std::remainder(delta, box3d::full_turn_degrees);
        state.speed = joint.has_previous_angle && dt > 0.0f ? delta / dt : 0.0f;
        joint.previous_angle = angle;
        joint.has_previous_angle = true;
    }
    state.angle = angle;
}

void destroy_joint(entt::handle entity)
{
    if(auto* joint = entity.try_get<box3d::joint>())
    {
        destroy_joint_id(joint->id);
        joint->has_frames = false;
    }
    if(auto* comp = entity.try_get<joint_component>())
    {
        comp->get_state().is_active = false;
        comp->set_needs_rebuild(true);
    }
}

/**
 * @brief Box3D tests the break thresholds only for the joints its constraint graph colours; a joint on a body with
 *        more constraints than the colours hold is solved in the overflow, which never reports. The same test
 *        (constraint force or torque at or above the threshold) runs here for every joint after the step.
 */
void break_overloaded_joints(box3d::world& world, entt::registry& registry)
{
    registry.view<joint_component, box3d::joint>().each(
        [&](auto /*entity*/, joint_component& comp, box3d::joint& joint)
        {
            if(comp.get_state().is_broken || B3_IS_NULL(joint.id) || !b3Joint_IsValid(joint.id))
            {
                return;
            }
            const float force = b3Length(b3Joint_GetConstraintForce(joint.id));
            const float torque = b3Length(b3Joint_GetConstraintTorque(joint.id));
            if(force >= to_threshold(comp.get_break_force()) || torque >= to_threshold(comp.get_break_torque()))
            {
                break_joint(world, comp.get_owner(), joint, comp);
            }
        });
}

/// Joints whose force passed their threshold in the last step break.
void collect_broken_joints(box3d::world& world, unravel::scene& scn)
{
    const b3JointEvents events = b3World_GetJointEvents(world.id);
    for(int i = 0; i < events.count; ++i)
    {
        const entt::entity entity = box3d::decode_entity(events.jointEvents[i].userData);
        auto owner = scn.create_handle(entity);
        if(!owner)
        {
            continue;
        }
        auto* comp = owner.try_get<joint_component>();
        auto* joint = owner.try_get<box3d::joint>();
        if(comp == nullptr || joint == nullptr || !B3_ID_EQUALS(joint->id, events.jointEvents[i].jointId))
        {
            continue;
        }
        break_joint(world, owner, *joint, *comp);
    }
    break_overloaded_joints(world, *scn.registry);
}

// --- ragdolls -----------------------------------------------------------------------------

auto rigid_pose(const math::transform& transform) -> b3WorldTransform
{
    b3WorldTransform pose;
    pose.p = box3d::to_b3_pos(transform.get_position());
    pose.q = box3d::to_b3(math::normalize(transform.get_rotation()));
    return pose;
}

auto make_pose(const b3WorldTransform& pose) -> math::transform
{
    math::transform result;
    result.set_position(box3d::from_b3_pos(pose.p));
    result.set_rotation(box3d::from_b3(pose.q));
    return result;
}

auto get_ragdoll_joint_rotation(ragdoll_joint_type type) -> math::quat
{
    return type == ragdoll_joint_type::fixed ? math::identity<math::quat>() : get_z_to_x_rotation();
}


auto make_ragdoll_filter(const ragdoll_component& comp, const box3d::ragdoll& ragdoll, entt::handle owner) -> b3Filter
{
    b3Filter filter = box3d::make_filter(get_layer_bits(owner), box3d::to_filter_bits(comp.get_collision_mask().mask));
    filter.groupIndex = comp.get_self_collision() ? 0 : -ragdoll.group;
    return filter;
}

/// Destroys a ragdoll's Box3D bodies and joints and lets its character go; the component stays on the entity.
void release_ragdoll(entt::handle owner, box3d::ragdoll& ragdoll)
{
    for(auto& filter : ragdoll.filters)
    {
        destroy_joint_id(filter);
    }
    ragdoll.filters.clear();
    for(auto& part : ragdoll.parts)
    {
        destroy_joint_id(part.joint);
        destroy_joint_id(part.anchor_joint);
        if(B3_IS_NON_NULL(part.anchor) && b3Body_IsValid(part.anchor))
        {
            b3DestroyBody(part.anchor);
        }
        part.anchor = b3_nullBodyId;
        release_rigidbody(part.body);
    }
    ragdoll.parts.clear();
    if(auto controller = owner.registry()->valid(ragdoll.controller) ? entt::handle(*owner.registry(), ragdoll.controller)
                                                                      : entt::handle{})
    {
        if(auto* cc = controller.try_get<box3d::character_controller>(); cc && cc->own_ragdoll == owner.entity())
        {
            cc->own_ragdoll = entt::null;
        }
    }
    if(auto* comp = owner.try_get<ragdoll_component>())
    {
        comp->get_runtime().is_built = false;
    }
}

void destroy_ragdoll(entt::handle owner)
{
    if(auto* ragdoll = owner.try_get<box3d::ragdoll>())
    {
        release_ragdoll(owner, *ragdoll);
        owner.remove<box3d::ragdoll>();
    }
}

/// The character the ragdoll belongs to, if it walks on a character controller: the entity or an ancestor.
auto find_ragdoll_controller(entt::handle owner) -> entt::handle
{
    for(entt::handle current = owner; current;)
    {
        if(current.all_of<box3d::character_controller>())
        {
            return current;
        }
        const auto* transform = current.try_get<transform_component>();
        current = transform ? transform->get_parent() : entt::handle{};
    }
    return {};
}

void create_ragdoll_part(box3d::world& world,
                         entt::handle owner,
                         ragdoll_component& comp,
                         box3d::ragdoll& ragdoll,
                         size_t index)
{
    const auto& definition = comp.get_bodies()[index];
    auto& runtime = comp.get_runtime().bodies[index];
    auto& part = ragdoll.parts[index];
    const auto& bone_transform = runtime.bone.get<transform_component>();
    // A ragdoll made again during play (its definition changed) carries on from where its simulated bodies are.
    const bool keeps_physics = runtime.simulated && runtime.has_physics_pose;
    const math::transform anim_pose = runtime.has_anim_pose ? runtime.anim_world : bone_transform.get_transform_global();
    const math::transform pose = keeps_physics ? runtime.world : anim_pose;
    const math::vec3 linear_velocity = keeps_physics ? runtime.linear_velocity : runtime.anim_linear_velocity;
    const math::vec3 angular_velocity = keeps_physics ? runtime.angular_velocity : runtime.anim_angular_velocity;

    b3BodyDef def = b3DefaultBodyDef();
    def.type = runtime.simulated ? b3_dynamicBody : b3_kinematicBody;
    def.position = box3d::to_b3_pos(pose.get_position());
    def.rotation = box3d::to_b3(math::normalize(pose.get_rotation()));
    def.userData = box3d::encode_entity(owner.entity());
    def.linearDamping = comp.get_linear_damping();
    def.angularDamping = comp.get_angular_damping();
    def.isBullet = comp.is_continuous();
    def.enableSleep = runtime.simulated;
    def.isAwake = true;
    part.body.body = b3CreateBody(world.id, &def);
    part.is_dynamic = runtime.simulated;
    if(B3_IS_NULL(part.body.body))
    {
        return;
    }
    part.body.shape_scale = math::abs(bone_transform.get_scale_global());
    const b3ShapeDef shape_def = make_shape_def(owner, make_ragdoll_filter(comp, ragdoll, owner));
    shape_build_context ctx{world, part.body, shape_def, part.body.shape_scale};
    ctx.def.userData = box3d::encode_entity(runtime.bone.entity());
    ctx.def.baseMaterial.friction = ragdoll_friction;
    ctx.def.baseMaterial.rollingResistance = ragdoll_rolling_resistance;
    add_convex_shape(ctx, definition.shape);
    apply_body_mass(part.body.body, definition.mass);
    if(runtime.simulated)
    {
        b3Body_SetLinearVelocity(part.body.body, box3d::to_b3(linear_velocity));
        b3Body_SetAngularVelocity(part.body.body, box3d::to_b3(angular_velocity));
    }
    runtime.world = pose;
    runtime.world_previous = pose;
    runtime.has_physics_pose = runtime.simulated;
}

/// The rest relation of a body to its parent body, in the world's units: what the joint frames hold.
auto get_rest_relative(const math::transform& owner_world,
                       const ragdoll_body_runtime& parent,
                       const ragdoll_body_runtime& child) -> std::pair<math::vec3, math::quat>
{
    const math::vec3 parent_position = owner_world.transform_coord(parent.bind_model.get_position());
    const math::vec3 child_position = owner_world.transform_coord(child.bind_model.get_position());
    const math::quat owner_rotation = math::normalize(owner_world.get_rotation());
    const math::quat parent_rotation = math::normalize(owner_rotation * parent.bind_model.get_rotation());
    const math::quat child_rotation = math::normalize(owner_rotation * child.bind_model.get_rotation());
    const math::quat inverse_parent = glm::inverse(parent_rotation);
    return {inverse_parent * (child_position - parent_position), math::normalize(inverse_parent * child_rotation)};
}

/// A joint's friction is a motor held at zero speed with at most this torque; it follows the setting during play.
void apply_part_friction(const ragdoll_component& comp, const ragdoll_body& definition, box3d::ragdoll_part& part)
{
    if(B3_IS_NULL(part.joint) || !b3Joint_IsValid(part.joint))
    {
        return;
    }
    const float friction = comp.get_joint_friction() * definition.friction_scale;
    switch(part.joint_type)
    {
        case ragdoll_joint_type::ball:
            b3SphericalJoint_EnableMotor(part.joint, friction > 0.0f);
            b3SphericalJoint_SetMotorVelocity(part.joint, b3Vec3_zero);
            b3SphericalJoint_SetMaxMotorTorque(part.joint, friction);
            break;
        case ragdoll_joint_type::hinge:
            b3RevoluteJoint_EnableMotor(part.joint, friction > 0.0f);
            b3RevoluteJoint_SetMotorSpeed(part.joint, 0.0f);
            b3RevoluteJoint_SetMaxMotorTorque(part.joint, friction);
            break;
        case ragdoll_joint_type::fixed:
            break;
    }
}

void create_ragdoll_joint(box3d::world& world,
                          entt::handle owner,
                          ragdoll_component& comp,
                          box3d::ragdoll& ragdoll,
                          size_t index)
{
    const auto& definition = comp.get_bodies()[index];
    const auto& runtime = comp.get_runtime().bodies[index];
    auto& part = ragdoll.parts[index];
    if(runtime.parent < 0 || B3_IS_NULL(part.body.body))
    {
        return;
    }
    auto& parent = ragdoll.parts[size_t(runtime.parent)];
    if(B3_IS_NULL(parent.body.body))
    {
        return;
    }
    const auto [relative_position, relative_rotation] =
        get_rest_relative(owner.get<transform_component>().get_transform_global(),
                          comp.get_runtime().bodies[size_t(runtime.parent)],
                          runtime);
    const math::quat joint_rotation = math::quat(math::radians(definition.joint_rotation));
    const math::quat to_box3d_frame = get_ragdoll_joint_rotation(definition.joint);
    // The parent's side carries the swing offset, turned in the engine's joint frame (X twists), so the cone's
    // centre turns away from the rest pose.
    const math::quat swing_offset = math::quat(math::radians(definition.swing_offset));
    part.frame_b.p = b3Vec3_zero;
    part.frame_b.q = box3d::to_b3(math::normalize(joint_rotation * to_box3d_frame));
    part.frame_a.p = box3d::to_b3(relative_position);
    part.frame_a.q = box3d::to_b3(math::normalize(relative_rotation * joint_rotation * swing_offset * to_box3d_frame));
    part.joint_type = definition.joint;
    const auto fill_base = [&](b3JointDef& base)
    {
        base.bodyIdA = parent.body.body;
        base.bodyIdB = part.body.body;
        base.localFrameA = part.frame_a;
        base.localFrameB = part.frame_b;
        base.collideConnected = false;
    };
    switch(definition.joint)
    {
        case ragdoll_joint_type::ball:
        {
            b3SphericalJointDef def = b3DefaultSphericalJointDef();
            fill_base(def.base);
            def.enableConeLimit = true;
            def.coneAngle = clamp_cone_angle(definition.swing_limit);
            def.enableTwistLimit = true;
            def.lowerTwistAngle = clamp_joint_angle(std::min(definition.twist_lower, definition.twist_upper));
            def.upperTwistAngle = clamp_joint_angle(std::max(definition.twist_lower, definition.twist_upper));
            part.joint = b3CreateSphericalJoint(world.id, &def);
            break;
        }
        case ragdoll_joint_type::hinge:
        {
            b3RevoluteJointDef def = b3DefaultRevoluteJointDef();
            fill_base(def.base);
            def.enableLimit = true;
            def.lowerAngle = clamp_joint_angle(std::min(definition.twist_lower, definition.twist_upper));
            def.upperAngle = clamp_joint_angle(std::max(definition.twist_lower, definition.twist_upper));
            part.joint = b3CreateRevoluteJoint(world.id, &def);
            break;
        }
        case ragdoll_joint_type::fixed:
        {
            b3WeldJointDef def = b3DefaultWeldJointDef();
            fill_base(def.base);
            part.joint = b3CreateWeldJoint(world.id, &def);
            break;
        }
    }
    apply_part_friction(comp, definition, part);
}

void create_ragdoll_filters(box3d::world& world, ragdoll_component& comp, box3d::ragdoll& ragdoll)
{
    if(!comp.get_self_collision())
    {
        // The negative group keeps every pair apart already.
        return;
    }
    for(const auto& pair : comp.get_disabled_collisions())
    {
        const int a = comp.find_body(pair.bone_a);
        const int b = comp.find_body(pair.bone_b);
        if(a < 0 || b < 0 || a == b)
        {
            continue;
        }
        const b3BodyId body_a = ragdoll.parts[size_t(a)].body.body;
        const b3BodyId body_b = ragdoll.parts[size_t(b)].body.body;
        if(B3_IS_NULL(body_a) || B3_IS_NULL(body_b))
        {
            continue;
        }
        b3FilterJointDef def = b3DefaultFilterJointDef();
        def.base.bodyIdA = body_a;
        def.base.bodyIdB = body_b;
        ragdoll.filters.push_back(b3CreateFilterJoint(world.id, &def));
    }
}

/// The character's own controller and ragdoll ignore each other: the mover walks through its hitboxes and the proxy
/// never pushes the limbs.
void connect_ragdoll_controller(box3d::world& world, entt::handle owner, box3d::ragdoll& ragdoll)
{
    const auto controller = find_ragdoll_controller(owner);
    if(!controller)
    {
        return;
    }
    auto& cc = controller.get<box3d::character_controller>();
    cc.own_ragdoll = owner.entity();
    ragdoll.controller = controller.entity();
    if(B3_IS_NULL(cc.body) || !b3Body_IsValid(cc.body))
    {
        return;
    }
    for(const auto& part : ragdoll.parts)
    {
        if(B3_IS_NULL(part.body.body))
        {
            continue;
        }
        b3FilterJointDef def = b3DefaultFilterJointDef();
        def.base.bodyIdA = cc.body;
        def.base.bodyIdB = part.body.body;
        ragdoll.filters.push_back(b3CreateFilterJoint(world.id, &def));
    }
}

void build_ragdoll(box3d::world& world, entt::handle owner, ragdoll_component& comp)
{
    destroy_ragdoll(owner);
    auto& runtime = comp.get_runtime();
    if(!runtime.is_prepared || runtime.bodies.size() != comp.get_bodies().size())
    {
        return;
    }
    auto& ragdoll = owner.emplace<box3d::ragdoll>();
    ragdoll.group = ++world.ragdoll_groups;
    ragdoll.parts.resize(comp.get_bodies().size());
    for(const int index : runtime.write_order)
    {
        create_ragdoll_part(world, owner, comp, ragdoll, size_t(index));
    }
    for(const int index : runtime.write_order)
    {
        create_ragdoll_joint(world, owner, comp, ragdoll, size_t(index));
    }
    create_ragdoll_filters(world, comp, ragdoll);
    connect_ragdoll_controller(world, owner, ragdoll);
    runtime.is_built = true;
    runtime.bodies_changed = true;
    comp.set_needs_rebuild(false);
    comp.set_settings_dirty(false);
}

void apply_ragdoll_settings(ragdoll_component& comp, box3d::ragdoll& ragdoll, entt::handle owner)
{
    const b3Filter filter = make_ragdoll_filter(comp, ragdoll, owner);
    for(size_t i = 0; i < ragdoll.parts.size(); ++i)
    {
        auto& part = ragdoll.parts[i];
        if(B3_IS_NULL(part.body.body))
        {
            continue;
        }
        b3Body_SetLinearDamping(part.body.body, comp.get_linear_damping());
        b3Body_SetAngularDamping(part.body.body, comp.get_angular_damping());
        b3Body_SetBullet(part.body.body, comp.is_continuous());
        if(i < comp.get_bodies().size())
        {
            apply_part_friction(comp, comp.get_bodies()[i], part);
        }
        for(const b3ShapeId shape : part.body.shapes)
        {
            if(b3Shape_IsValid(shape))
            {
                b3Shape_SetFilter(shape, filter, true);
            }
        }
    }
    comp.set_settings_dirty(false);
    comp.get_runtime().bodies_changed = true;
}

/// Whether a simulating body follows the animation through its joint spring.
auto has_local_drive(const ragdoll_component& comp, const ragdoll_body_runtime& body) -> bool
{
    const auto& drive = comp.get_drive();
    const bool is_driven = comp.get_state() == ragdoll_state::powered || comp.get_state() == ragdoll_state::animated;
    return is_driven && body.simulated && body.parent >= 0 && drive.local_frequency > 0.0f &&
           comp.get_runtime().drive_strength > 0.0f;
}

auto has_world_drive(const ragdoll_component& comp, const ragdoll_body_runtime& body) -> bool
{
    const auto& drive = comp.get_drive();
    return comp.get_state() == ragdoll_state::powered && body.simulated && drive.world_frequency > 0.0f &&
           comp.get_runtime().drive_strength > 0.0f;
}

void set_part_dynamic(ragdoll_component& comp, box3d::ragdoll_part& part, ragdoll_body_runtime& body, size_t index)
{
    const bool dynamic = body.simulated;
    if(part.is_dynamic == dynamic || B3_IS_NULL(part.body.body))
    {
        return;
    }
    part.is_dynamic = dynamic;
    if(dynamic)
    {
        b3Body_SetType(part.body.body, b3_dynamicBody);
        // A type change recomputes the mass from the shape densities.
        apply_body_mass(part.body.body, comp.get_bodies()[index].mass);
        b3Body_EnableSleep(part.body.body, true);
        b3Body_SetLinearVelocity(part.body.body, box3d::to_b3(body.anim_linear_velocity));
        b3Body_SetAngularVelocity(part.body.body, box3d::to_b3(body.anim_angular_velocity));
        b3Body_SetAwake(part.body.body, true);
        const math::transform pose = make_pose(b3Body_GetTransform(part.body.body));
        body.world = pose;
        body.world_previous = pose;
        body.has_physics_pose = true;
    }
    else
    {
        b3Body_SetType(part.body.body, b3_kinematicBody);
        b3Body_EnableSleep(part.body.body, false);
        body.has_physics_pose = false;
    }
}

void set_part_local_drive(const ragdoll_component& comp, box3d::ragdoll_part& part, const ragdoll_body_runtime& body, size_t index)
{
    if(B3_IS_NULL(part.joint) || !b3Joint_IsValid(part.joint))
    {
        return;
    }
    const auto& drive = comp.get_drive();
    const bool enabled = has_local_drive(comp, body);
    // Stiffness grows with the square of the frequency, so the root of the strength scales it evenly.
    const float hertz = drive.local_frequency * comp.get_bodies()[index].drive_scale *
                        std::sqrt(comp.get_runtime().drive_strength);
    switch(part.joint_type)
    {
        case ragdoll_joint_type::ball:
            b3SphericalJoint_EnableSpring(part.joint, enabled);
            b3SphericalJoint_SetSpringHertz(part.joint, hertz);
            b3SphericalJoint_SetSpringDampingRatio(part.joint, drive.local_damping_ratio);
            break;
        case ragdoll_joint_type::hinge:
            b3RevoluteJoint_EnableSpring(part.joint, enabled);
            b3RevoluteJoint_SetSpringHertz(part.joint, hertz);
            b3RevoluteJoint_SetSpringDampingRatio(part.joint, drive.local_damping_ratio);
            break;
        case ragdoll_joint_type::fixed:
            break;
    }
}

void set_part_world_drive(box3d::world& world,
                          const ragdoll_component& comp,
                          box3d::ragdoll_part& part,
                          const ragdoll_body_runtime& body,
                          size_t index)
{
    const bool enabled = has_world_drive(comp, body) && B3_IS_NON_NULL(part.body.body);
    if(!enabled)
    {
        destroy_joint_id(part.anchor_joint);
        if(B3_IS_NON_NULL(part.anchor) && b3Body_IsValid(part.anchor))
        {
            b3DestroyBody(part.anchor);
        }
        part.anchor = b3_nullBodyId;
        return;
    }
    if(B3_IS_NULL(part.anchor))
    {
        b3BodyDef def = b3DefaultBodyDef();
        def.type = b3_kinematicBody;
        const b3WorldTransform pose = rigid_pose(body.anim_world);
        def.position = pose.p;
        def.rotation = pose.q;
        def.enableSleep = false;
        part.anchor = b3CreateBody(world.id, &def);
        b3MotorJointDef motor = b3DefaultMotorJointDef();
        motor.base.bodyIdA = part.anchor;
        motor.base.bodyIdB = part.body.body;
        motor.base.collideConnected = false;
        part.anchor_joint = b3CreateMotorJoint(world.id, &motor);
    }
    const auto& drive = comp.get_drive();
    const float strength = comp.get_runtime().drive_strength * comp.get_bodies()[index].drive_scale;
    const float hertz = drive.world_frequency * std::sqrt(strength);
    b3MotorJoint_SetLinearHertz(part.anchor_joint, hertz);
    b3MotorJoint_SetAngularHertz(part.anchor_joint, hertz);
    b3MotorJoint_SetLinearDampingRatio(part.anchor_joint, drive.world_damping_ratio);
    b3MotorJoint_SetAngularDampingRatio(part.anchor_joint, drive.world_damping_ratio);
    b3MotorJoint_SetMaxSpringForce(part.anchor_joint, drive.world_max_force * strength);
    b3MotorJoint_SetMaxSpringTorque(part.anchor_joint, drive.world_max_torque * strength);
}

void apply_ragdoll_bodies(box3d::world& world, ragdoll_component& comp, box3d::ragdoll& ragdoll)
{
    auto& runtime = comp.get_runtime();
    for(size_t i = 0; i < ragdoll.parts.size() && i < runtime.bodies.size(); ++i)
    {
        set_part_dynamic(comp, ragdoll.parts[i], runtime.bodies[i], i);
    }
    for(size_t i = 0; i < ragdoll.parts.size() && i < runtime.bodies.size(); ++i)
    {
        set_part_local_drive(comp, ragdoll.parts[i], runtime.bodies[i], i);
        set_part_world_drive(world, comp, ragdoll.parts[i], runtime.bodies[i], i);
    }
    runtime.bodies_changed = false;
}

/// The rotation of a body against its parent that the animation shows, in Box3D's joint terms.
auto get_drive_target(const box3d::ragdoll_part& part, const ragdoll_body_runtime& parent, const ragdoll_body_runtime& body)
    -> math::quat
{
    const math::quat frame_a = math::normalize(parent.anim_world.get_rotation()) * box3d::from_b3(part.frame_a.q);
    const math::quat frame_b = math::normalize(body.anim_world.get_rotation()) * box3d::from_b3(part.frame_b.q);
    return math::normalize(glm::inverse(frame_a) * frame_b);
}

/**
 * @brief Where a kinematic body goes: the animated pose, or, while its bone blends back from where the body stopped
 *        simulating, the blend that is shown, so the hitbox follows what is drawn instead of sweeping to the
 *        animation in one step (and knocking what it passes through).
 */
auto get_kinematic_target(const ragdoll_body_runtime& body) -> math::transform
{
    if(body.weight <= 0.0f)
    {
        return body.anim_world;
    }
    math::transform target = body.anim_world;
    target.set_position(math::mix(body.anim_world.get_position(), body.snapshot_world.get_position(), body.weight));
    target.set_rotation(math::normalize(
        math::slerp(body.anim_world.get_rotation(), body.snapshot_world.get_rotation(), body.weight)));
    return target;
}

void follow_ragdoll_animation(box3d::world& world, ragdoll_component& comp, box3d::ragdoll& ragdoll, float dt)
{
    auto& runtime = comp.get_runtime();
    for(size_t i = 0; i < ragdoll.parts.size() && i < runtime.bodies.size(); ++i)
    {
        auto& part = ragdoll.parts[i];
        const auto& body = runtime.bodies[i];
        if(B3_IS_NULL(part.body.body) || !body.has_anim_pose)
        {
            continue;
        }
        if(!part.is_dynamic)
        {
            b3Body_SetTargetTransform(part.body.body, rigid_pose(get_kinematic_target(body)), dt, true);
            restart_sleep_while_moving(world, part.body.body);
            continue;
        }
        if(B3_IS_NON_NULL(part.anchor))
        {
            b3Body_SetTargetTransform(part.anchor, rigid_pose(body.anim_world), dt, true);
        }
        if(body.parent < 0 || !has_local_drive(comp, body) || B3_IS_NULL(part.joint))
        {
            continue;
        }
        const math::quat target = get_drive_target(part, runtime.bodies[size_t(body.parent)], body);
        if(part.joint_type == ragdoll_joint_type::ball)
        {
            b3SphericalJoint_SetTargetRotation(part.joint, box3d::to_b3(target));
        }
        else if(part.joint_type == ragdoll_joint_type::hinge)
        {
            const float angle = 2.0f * std::atan2(target.z, target.w);
            const float wrapped = std::remainder(angle, math::two_pi<float>());
            b3RevoluteJoint_SetTargetAngle(part.joint, math::clamp(wrapped, b3RevoluteJoint_GetLowerLimit(part.joint),
                                                                   b3RevoluteJoint_GetUpperLimit(part.joint)));
        }
    }
}

void apply_ragdoll_impulses(ragdoll_component& comp, box3d::ragdoll& ragdoll)
{
    auto& runtime = comp.get_runtime();
    for(const auto& impulse : runtime.impulses)
    {
        if(impulse.body < 0 || size_t(impulse.body) >= ragdoll.parts.size())
        {
            continue;
        }
        const auto& part = ragdoll.parts[size_t(impulse.body)];
        if(!part.is_dynamic || B3_IS_NULL(part.body.body))
        {
            continue;
        }
        if(impulse.is_velocity_change)
        {
            b3Body_SetLinearVelocity(part.body.body,
                                     b3Add(b3Body_GetLinearVelocity(part.body.body), box3d::to_b3(impulse.impulse)));
            b3Body_SetAngularVelocity(part.body.body,
                                      b3Add(b3Body_GetAngularVelocity(part.body.body),
                                            box3d::to_b3(impulse.angular_velocity_change)));
            b3Body_SetAwake(part.body.body, true);
        }
        else if(impulse.at_point)
        {
            b3Body_ApplyLinearImpulse(part.body.body, box3d::to_b3(impulse.impulse), box3d::to_b3_pos(impulse.point), true);
        }
        else
        {
            b3Body_ApplyLinearImpulseToCenter(part.body.body, box3d::to_b3(impulse.impulse), true);
        }
    }
    runtime.impulses.clear();
}

void teleport_ragdoll(ragdoll_component& comp, box3d::ragdoll& ragdoll)
{
    auto& runtime = comp.get_runtime();
    for(size_t i = 0; i < ragdoll.parts.size() && i < runtime.bodies.size(); ++i)
    {
        auto& part = ragdoll.parts[i];
        auto& body = runtime.bodies[i];
        if(B3_IS_NULL(part.body.body) || !body.has_anim_pose)
        {
            continue;
        }
        const b3WorldTransform pose = rigid_pose(body.anim_world);
        b3Body_SetTransform(part.body.body, pose.p, pose.q);
        b3Body_SetLinearVelocity(part.body.body, b3Vec3_zero);
        b3Body_SetAngularVelocity(part.body.body, b3Vec3_zero);
        if(B3_IS_NON_NULL(part.anchor))
        {
            b3Body_SetTransform(part.anchor, pose.p, pose.q);
        }
        body.world = body.anim_world;
        body.world_previous = body.anim_world;
    }
    runtime.teleport = false;
}

void sync_ragdoll(box3d::world& world, entt::handle owner, ragdoll_component& comp, float dt)
{
    auto& runtime = comp.get_runtime();
    if(!runtime.is_prepared)
    {
        // The model or its armature went: bodies left in the world would drift on with nothing to show them.
        destroy_ragdoll(owner);
        runtime.impulses.clear();
        return;
    }
    if(comp.needs_rebuild() || !runtime.is_built || !owner.all_of<box3d::ragdoll>())
    {
        build_ragdoll(world, owner, comp);
    }
    auto* ragdoll = owner.try_get<box3d::ragdoll>();
    if(ragdoll == nullptr)
    {
        return;
    }
    if(comp.are_settings_dirty())
    {
        apply_ragdoll_settings(comp, *ragdoll, owner);
    }
    if(runtime.bodies_changed)
    {
        apply_ragdoll_bodies(world, comp, *ragdoll);
    }
    if(runtime.teleport)
    {
        teleport_ragdoll(comp, *ragdoll);
    }
    follow_ragdoll_animation(world, comp, *ragdoll, dt);
    apply_ragdoll_impulses(comp, *ragdoll);
    comp.set_dirty(system_id, false);
}

void read_ragdoll(ragdoll_component& comp, box3d::ragdoll& ragdoll)
{
    auto& runtime = comp.get_runtime();
    for(size_t i = 0; i < ragdoll.parts.size() && i < runtime.bodies.size(); ++i)
    {
        const auto& part = ragdoll.parts[i];
        auto& body = runtime.bodies[i];
        if(B3_IS_NULL(part.body.body))
        {
            continue;
        }
        const math::transform pose = make_pose(b3Body_GetTransform(part.body.body));
        if(!part.is_dynamic)
        {
            // Where the hitbox is, for tools; the shown pose comes from the animation or the snapshot.
            body.world = pose;
            body.world_previous = pose;
            body.has_physics_pose = false;
            body.linear_velocity = body.anim_linear_velocity;
            body.angular_velocity = body.anim_angular_velocity;
            continue;
        }
        body.world_previous = body.has_physics_pose ? body.world : pose;
        body.world = pose;
        body.has_physics_pose = true;
        body.linear_velocity = box3d::from_b3(b3Body_GetLinearVelocity(part.body.body));
        body.angular_velocity = box3d::from_b3(b3Body_GetAngularVelocity(part.body.body));
    }
}

// --- shape queries -------------------------------------------------------------------------

/// The points and radius of a box, capsule or sphere placed at a pose, relative to @p origin.
struct query_proxy
{
    std::array<b3Vec3, 8> points{};
    int count{0};
    float radius{0.0f};

    auto get() const -> b3ShapeProxy
    {
        return {points.data(), count, radius};
    }
};

auto make_query_proxy(const physics_compound_shape& shape, const math::quat& rotation, query_proxy& proxy) -> bool
{
    const auto place = [&](const math::vec3& center, const math::vec3& shape_rotation, const math::vec3& point)
    {
        return box3d::to_b3(rotation * (center + unravel::make_shape_rotation(shape_rotation) * point));
    };
    if(const auto* box = hpp::get_if<physics_box_shape>(&shape.shape))
    {
        const math::vec3 half = math::max(box->extends * 0.5f, math::vec3{box3d::min_half_extent});
        for(int i = 0; i < box3d::box_corner_count; ++i)
        {
            proxy.points[size_t(i)] = place(box->center, box->rotation, get_box_corner(half, i));
        }
        proxy.count = box3d::box_corner_count;
        return true;
    }
    if(const auto* capsule = hpp::get_if<physics_capsule_shape>(&shape.shape))
    {
        const math::vec3 half{0.0f, capsule->length * 0.5f, 0.0f};
        proxy.points[0] = place(capsule->center, capsule->rotation, -half);
        proxy.points[1] = place(capsule->center, capsule->rotation, half);
        proxy.count = 2;
        proxy.radius = std::max(capsule->radius, box3d::min_half_extent);
        return true;
    }
    if(const auto* sphere = hpp::get_if<physics_sphere_shape>(&shape.shape))
    {
        proxy.points[0] = box3d::to_b3(rotation * sphere->center);
        proxy.count = 1;
        proxy.radius = std::max(sphere->radius, box3d::min_half_extent);
        return true;
    }
    return false;
}

auto shape_cast_closest(box3d::world& world,
                        const physics_compound_shape& shape,
                        const math::vec3& origin,
                        const math::quat& rotation,
                        const math::vec3& direction,
                        float max_distance,
                        int layer_mask,
                        bool query_sensors) -> hpp::optional<raycast_hit>
{
    query_proxy proxy;
    if(!world.is_valid() || !make_query_proxy(shape, rotation, proxy))
    {
        return {};
    }
    box3d::world::closest_cast_context ctx;
    ctx.query_sensors = query_sensors;
    const b3ShapeProxy shape_proxy = proxy.get();
    const math::vec3 translation = direction * max_distance;
    b3World_CastShape(world.id,
                      box3d::to_b3_pos(origin),
                      &shape_proxy,
                      box3d::to_b3(translation),
                      box3d::make_query_filter(layer_mask),
                      &box3d::world::closest_cast_callback,
                      &ctx);
    return box3d::world::make_closest_hit(ctx, direction, max_distance);
}

auto shape_cast_all(box3d::world& world,
                    const physics_compound_shape& shape,
                    const math::vec3& origin,
                    const math::quat& rotation,
                    const math::vec3& direction,
                    float max_distance,
                    int layer_mask,
                    bool query_sensors) -> physics_vector<raycast_hit>
{
    query_proxy proxy;
    if(!world.is_valid() || !make_query_proxy(shape, rotation, proxy))
    {
        return {};
    }
    box3d::world::all_casts_context ctx;
    ctx.query_sensors = query_sensors;
    const b3ShapeProxy shape_proxy = proxy.get();
    const math::vec3 translation = direction * max_distance;
    b3World_CastShape(world.id,
                      box3d::to_b3_pos(origin),
                      &shape_proxy,
                      box3d::to_b3(translation),
                      box3d::make_query_filter(layer_mask),
                      &box3d::world::all_casts_callback,
                      &ctx);
    return box3d::world::make_sorted_hits(ctx, direction, max_distance);
}

auto shape_overlap(box3d::world& world,
                   const physics_compound_shape& shape,
                   const math::vec3& origin,
                   const math::quat& rotation,
                   int layer_mask,
                   bool query_sensors) -> physics_vector<entt::entity>
{
    query_proxy proxy;
    if(!world.is_valid() || !make_query_proxy(shape, rotation, proxy))
    {
        return {};
    }
    box3d::world::overlap_context ctx;
    ctx.query_sensors = query_sensors;
    const b3ShapeProxy shape_proxy = proxy.get();
    b3World_OverlapShape(world.id,
                         box3d::to_b3_pos(origin),
                         &shape_proxy,
                         box3d::make_query_filter(layer_mask),
                         &box3d::world::overlap_callback,
                         &ctx);
    return std::move(ctx.hits);
}

// --- destructibles ------------------------------------------------------------------

/// The whole object's collision as Box3D reads it: one block, kept while a compound shape uses it.
struct destructible_compound
{
    unravel::aligned_bytes bytes;
    b3CompoundData* data{nullptr};
    std::weak_ptr<const unravel::destructible> asset;
    math::vec3 scale{1.0f};
    /// The surface every child has, each keeping the piece it is.
    b3SurfaceMaterial surface{};
};

/// The Box3D bodies of a destructible component, on its entity.
struct destructible
{
    std::shared_ptr<const unravel::destructible> asset;
    /// The whole object's collision while it has not broken: one shape on a static body. Once the object broke it is
    /// kept as the owner of the piece hulls its pieces' shapes take (piece_hulls).
    std::shared_ptr<destructible_compound> compound;
    b3ShapeId compound_shape{};
    /// The body of each island of the run-time state; body 0 is the whole object's.
    std::vector<b3BodyId> bodies;
    /// The island version each body's shapes were built for.
    std::vector<uint32_t> versions;
    /// Per piece, its own shape and the island whose body holds it. A piece a chunk shape covers has an owner and no
    /// shape of its own.
    std::vector<b3ShapeId> piece_shapes;
    std::vector<uint32_t> piece_owners;
    /// Per chunk, the one hull shape that stands in for its pieces on the island that holds them all, and that island.
    std::vector<b3ShapeId> chunk_shapes;
    std::vector<uint32_t> chunk_owners;
    /// Per piece, its hull at the object's scale in a compound made already (find_scaled_piece_hulls): what stands
    /// takes it as it is. Empty at scale 1, where the asset's own hulls fit, and where only a stretched copy fits.
    std::vector<const b3HullData*> piece_hulls;
    bool has_looked_for_piece_hulls{false};
    /// The scale the shapes were built at.
    math::vec3 scale{1.0f};
    /// Negative collision group of the object's small debris, which do not collide with each other.
    int group{0};
    /// How far an impact on the object reaches, in meters.
    float impact_radius{0.1f};
    /// Where the static body was placed: an entity moved elsewhere moves it.
    math::vec3 placed_position{0.0f};
    math::quat placed_rotation{1.0f, 0.0f, 0.0f, 0.0f};
    /// The run-time state the island bodies were built for: another one (a repair) builds the object again.
    std::weak_ptr<destructible_runtime> runtime;
    bool has_runtime{false};
};

constexpr uint32_t no_destructible_island = UINT32_MAX;

auto get_destructible_surface(const destructible_component& comp) -> b3SurfaceMaterial
{
    const auto material = comp.get_material() ? comp.get_material().get() : nullptr;
    return make_surface_material(material ? *material : physics_material{});
}

auto make_destructible_filter(const destructible_component& comp, entt::handle owner, bool is_small, int group) -> b3Filter
{
    b3Filter filter = box3d::make_filter(get_layer_bits(owner), box3d::to_filter_bits(comp.get_collision_mask().mask));
    filter.groupIndex = is_small ? -group : 0;
    return filter;
}

auto make_destructible_shape_def(const destructible_component& comp, entt::handle owner, bool is_small, int group)
    -> b3ShapeDef
{
    b3ShapeDef def = make_shape_def(owner, make_destructible_filter(comp, owner, is_small, group));
    def.baseMaterial = get_destructible_surface(comp);
    return def;
}

/// The two shapes a destructible's pieces are made with, the small debris one and the other, made once for a sync.
struct destructible_shape_defs
{
    destructible_shape_defs(const destructible_component& comp, entt::handle owner, int group)
        : part(make_destructible_shape_def(comp, owner, false, group))
        , small_debris(make_destructible_shape_def(comp, owner, true, group))
    {
    }

    auto get(bool is_small) const -> const b3ShapeDef&
    {
        return is_small ? small_debris : part;
    }

    b3ShapeDef part;
    b3ShapeDef small_debris;
};

/// Writes @p surface into every child of @p compound, each keeping the piece it is.
void write_compound_surface(destructible_compound& compound, const b3SurfaceMaterial& surface)
{
    compound.surface = surface;
    if(compound.data == nullptr || compound.data->materialOffset == 0)
    {
        return;
    }
    auto* materials = reinterpret_cast<b3SurfaceMaterial*>(reinterpret_cast<intptr_t>(compound.data) +
                                                           compound.data->materialOffset);
    for(int i = 0; i < compound.data->materialCount; ++i)
    {
        const uint64_t id = materials[i].userMaterialId;
        materials[i] = surface;
        materials[i].userMaterialId = encode_destructible_piece(
            surface.userMaterialId,
            static_cast<uint32_t>(std::max(decode_destructible_piece(id), 0)));
    }
}

/// Whether two surfaces collide alike.
auto is_same_surface(const b3SurfaceMaterial& a, const b3SurfaceMaterial& b) -> bool
{
    return a.friction == b.friction && a.restitution == b.restitution && a.rollingResistance == b.rollingResistance &&
           a.tangentVelocity.x == b.tangentVelocity.x && a.tangentVelocity.y == b.tangentVelocity.y &&
           a.tangentVelocity.z == b.tangentVelocity.z && a.userMaterialId == b.userMaterialId &&
           a.customColor == b.customColor;
}

/// Whether a compound or a shape made at scale @p a fits an object at scale @p b.
auto is_same_destructible_scale(const math::vec3& a, const math::vec3& b) -> bool
{
    return math::all(math::epsilonEqual(a, b, 1e-4f));
}

/// Whether @p scale is the one @p asset was cut at, which its compiled compound has.
auto is_compiled_destructible_scale(const unravel::destructible& asset, const math::vec3& scale) -> bool
{
    return is_same_destructible_scale(scale, asset.recipe.get_cut_scale());
}

/// Builds the compound of @p asset's piece hulls at @p scale with @p surface: the compiled one when the scale is the
/// one the asset was compiled for.
auto make_destructible_compound(const std::shared_ptr<const unravel::destructible>& asset,
                                const math::vec3& scale,
                                const b3SurfaceMaterial& surface) -> std::shared_ptr<destructible_compound>
{
    APP_SCOPE_PERF("Physics/Box3D/Destructible Compound");
    auto made = std::make_shared<destructible_compound>();
    made->asset = asset;
    made->scale = scale;
    if(is_compiled_destructible_scale(*asset, scale) && !asset->compound_bytes.empty())
    {
        made->bytes.assign(asset->compound_bytes.data(), asset->compound_bytes.size());
    }
    else
    {
        std::vector<const b3HullData*> hulls(asset->pieces.size());
        for(uint32_t p = 0; p < asset->pieces.size(); ++p)
        {
            hulls[p] = reinterpret_cast<const b3HullData*>(asset->get_piece_hull(p));
        }
        const auto bytes = make_piece_compound_bytes(hulls.data(), static_cast<uint32_t>(hulls.size()), box3d::to_b3(scale));
        made->bytes.assign(bytes.data(), bytes.size());
    }
    if(made->bytes.empty())
    {
        return nullptr;
    }
    if(b3ValidateCompound(made->bytes.data(), static_cast<int>(made->bytes.size())) == nullptr)
    {
        return nullptr;
    }
    made->data = reinterpret_cast<b3CompoundData*>(made->bytes.data());
    write_compound_surface(*made, surface);
    return made;
}

/// The compound of @p asset at @p scale with @p surface, shared by every destructible that uses the same.
auto find_destructible_compound(world& w,
                                const std::shared_ptr<const unravel::destructible>& asset,
                                const math::vec3& scale,
                                const b3SurfaceMaterial& surface) -> std::shared_ptr<destructible_compound>
{
    auto& cache = w.destructible_compounds;
    cache.erase(std::remove_if(cache.begin(),
                               cache.end(),
                               [](const std::weak_ptr<destructible_compound>& entry)
                               {
                                   return entry.expired();
                               }),
                cache.end());
    for(const auto& entry : cache)
    {
        auto compound = entry.lock();
        if(compound && compound->asset.lock() == asset &&
           is_same_destructible_scale(compound->scale, scale) && is_same_surface(compound->surface, surface))
        {
            return compound;
        }
    }
    auto made = make_destructible_compound(asset, scale, surface);
    if(made)
    {
        cache.push_back(made);
    }
    return made;
}

/// Destroys every body of a destructible; the component stays on the entity.
void release_destructible(destructible& parts)
{
    for(auto& body : parts.bodies)
    {
        if(B3_IS_NON_NULL(body) && b3Body_IsValid(body))
        {
            b3DestroyBody(body);
        }
        body = b3_nullBodyId;
    }
    parts.bodies.clear();
    parts.versions.clear();
    parts.piece_shapes.clear();
    parts.piece_owners.clear();
    parts.chunk_shapes.clear();
    parts.chunk_owners.clear();
    parts.compound_shape = b3_nullShapeId;
    parts.compound.reset();
    parts.piece_hulls.clear();
    parts.has_looked_for_piece_hulls = false;
}

void destroy_destructible(entt::handle owner)
{
    if(auto* parts = owner.try_get<destructible>())
    {
        release_destructible(*parts);
        owner.remove<destructible>();
    }
}

auto get_entity_pose(entt::handle owner, math::vec3& position, math::quat& rotation, math::vec3& scale) -> bool
{
    const auto* transform = owner.try_get<transform_component>();
    if(transform == nullptr)
    {
        return false;
    }
    const auto& global = transform->get_transform_global();
    position = global.get_position();
    rotation = math::normalize(global.get_rotation());
    scale = get_destructible_scale(global.get_scale());
    return true;
}

auto make_destructible_body(world& w, entt::handle owner, b3BodyType type, const math::vec3& position, const math::quat& rotation)
    -> b3BodyId
{
    b3BodyDef def = b3DefaultBodyDef();
    def.type = type;
    def.position = box3d::to_b3_pos(position);
    def.rotation = box3d::to_b3(rotation);
    def.userData = box3d::encode_entity(owner.entity());
    def.enableSleep = true;
    def.isAwake = true;
    return b3CreateBody(w.id, &def);
}

/**
 * @brief Finds, once, the piece hulls a compound made already holds at the object's scale: the object's own compound,
 *        kept from before it broke, or the asset's compiled one at the scale it was cut at. A shape made from one skips
 *        the stretched copy Box3D makes of a hull at another scale. At scale 1 the asset's own hulls fit as they are.
 */
void find_scaled_piece_hulls(destructible& parts)
{
    if(parts.has_looked_for_piece_hulls)
    {
        return;
    }
    parts.has_looked_for_piece_hulls = true;
    if(parts.scale == math::vec3(1.0f))
    {
        return;
    }
    const auto& asset = *parts.asset;
    const auto piece_count = static_cast<uint32_t>(asset.pieces.size());
    if(parts.compound)
    {
        parts.piece_hulls =
            box3d::find_compound_piece_hulls(parts.compound->bytes.data(), parts.compound->bytes.size(), piece_count);
    }
    else if(is_compiled_destructible_scale(asset, parts.scale))
    {
        parts.piece_hulls =
            box3d::find_compound_piece_hulls(asset.compound_bytes.data(), asset.compound_bytes.size(), piece_count);
    }
}

/// A shape of a destructible's @p hull stretched by @p scale. A loose part's is smaller by its gap; what still stands
/// keeps the size it is drawn at, so that no ray passes between two pieces.
auto create_part_shape(b3BodyId body, const b3ShapeDef& def, const b3HullData* hull, const math::vec3& scale)
    -> b3ShapeId
{
    if(b3Body_GetType(body) == b3_dynamicBody)
    {
        const math::vec3 center = box3d::from_b3(b3AABB_Center(hull->aabb)) * scale;
        const math::vec3 half_size = box3d::from_b3(b3AABB_Extents(hull->aabb)) * math::abs(scale);
        const math::vec3 kept = math::max(1.0f - loose_part_gap / half_size, math::vec3(loose_part_min_size));
        b3Transform placed = box3d::identity_transform();
        placed.p = box3d::to_b3(center * (1.0f - kept));
        return b3CreateTransformedHullShape(body, &def, hull, placed, box3d::to_b3(scale * kept));
    }
    if(scale == math::vec3(1.0f))
    {
        return b3CreateHullShape(body, &def, hull);
    }
    return b3CreateTransformedHullShape(body, &def, hull, box3d::identity_transform(), box3d::to_b3(scale));
}

/// Gives @p piece a hull shape on @p body, at the object's scale.
auto add_destructible_piece_shape(const destructible& parts, b3BodyId body, b3ShapeDef def, uint32_t piece) -> b3ShapeId
{
    const auto* bytes = parts.asset->get_piece_hull(piece);
    if(bytes == nullptr)
    {
        return b3_nullShapeId;
    }
    def.baseMaterial.userMaterialId = encode_destructible_piece(def.baseMaterial.userMaterialId, piece);
    if(piece < parts.piece_hulls.size() && parts.piece_hulls[piece] != nullptr)
    {
        return create_part_shape(body, def, parts.piece_hulls[piece], math::vec3(1.0f));
    }
    return create_part_shape(body, def, reinterpret_cast<const b3HullData*>(bytes), parts.scale);
}

/**
 * @brief Makes the whole object's collision: a static body with one compound shape of every piece. An object with run-time
 *        state is built island by island instead (sync_destructible_islands).
 */
void build_destructible(world& w, entt::handle owner, destructible_component& comp, const std::shared_ptr<const unravel::destructible>& asset)
{
    math::vec3 position;
    math::quat rotation;
    math::vec3 scale;
    if(!get_entity_pose(owner, position, rotation, scale))
    {
        return;
    }
    auto& parts = owner.emplace_or_replace<destructible>();
    parts.asset = asset;
    parts.scale = scale;
    parts.group = ++w.ragdoll_groups;
    parts.impact_radius = asset->get_piece_size(scale);
    parts.piece_shapes.assign(asset->pieces.size(), b3_nullShapeId);
    parts.piece_owners.assign(asset->pieces.size(), no_destructible_island);
    parts.chunk_shapes.assign(asset->chunks.size(), b3_nullShapeId);
    parts.chunk_owners.assign(asset->chunks.size(), no_destructible_island);
    parts.placed_position = position;
    parts.placed_rotation = rotation;
    if(comp.get_runtime())
    {
        // Island bodies come from the run-time state.
        return;
    }

    b3ShapeDef def = make_destructible_shape_def(comp, owner, false, parts.group);
    parts.compound = find_destructible_compound(w, asset, scale, def.baseMaterial);
    if(!parts.compound)
    {
        APPLOG_WARNING("The destructible {} has no collision: none of its pieces makes a shape.", comp.get_asset().id());
        return;
    }
    const b3BodyId body = make_destructible_body(w, owner, b3_staticBody, position, rotation);
    parts.bodies.assign(1, body);
    parts.versions.assign(1, 0);
    parts.compound_shape = b3CreateBakedCompoundShape(body, &def, parts.compound->data);
}

/// Whether island @p index of @p runtime wants a body: it holds pieces that are not being cleared away.
auto is_island_simulated(const destructible_runtime& runtime, uint32_t index) -> bool
{
    return runtime.is_live(index) && index < runtime.islands.size();
}

/// Takes the whole object's compound shape off once the object broke: its chunks and pieces get shapes of their own.
/// The compound stays, as the owner of the hulls those shapes take.
void drop_destructible_compound(const destructible_runtime& runtime, destructible& parts)
{
    if(B3_IS_NULL(parts.compound_shape))
    {
        return;
    }
    const auto& islands = runtime.graph.get_islands();
    const bool is_whole = islands.size() == 1 && islands.front().anchored && is_island_simulated(runtime, 0) &&
                          islands.front().pieces.size() == parts.asset->pieces.size();
    if(is_whole)
    {
        return;
    }
    if(b3Shape_IsValid(parts.compound_shape))
    {
        b3DestroyShape(parts.compound_shape, false);
    }
    parts.compound_shape = b3_nullShapeId;
    std::fill(parts.piece_owners.begin(), parts.piece_owners.end(), no_destructible_island);
}

/// Whether every piece of chunk @p chunk is in island @p island.
auto is_chunk_in_island(const destructible_runtime& runtime, const destructible& parts, uint32_t chunk, uint32_t island)
    -> bool
{
    const auto& item = parts.asset->chunks[chunk];
    for(uint32_t p = item.first_piece; p < item.first_piece + item.piece_count; ++p)
    {
        if(runtime.graph.get_island_of(p) != island)
        {
            return false;
        }
    }
    return true;
}

/// Whether chunk @p c has a shape that leaves its body: its island split or is cleared.
auto is_chunk_shape_leaving(const destructible_runtime& runtime, const destructible& parts, uint32_t c) -> bool
{
    const uint32_t owner = parts.chunk_owners[c];
    return owner != no_destructible_island &&
           !(is_island_simulated(runtime, owner) && is_chunk_in_island(runtime, parts, c, owner));
}

/// The island whose body piece @p p's shape belongs on: its own while it is simulated, none once it is cleared.
auto get_wanted_piece_owner(const destructible_runtime& runtime, uint32_t p) -> uint32_t
{
    const uint32_t island = runtime.graph.get_island_of(p);
    return is_island_simulated(runtime, island) ? island : no_destructible_island;
}

/// Takes away the chunk shapes whose chunk lost a piece or whose island is cleared: their pieces get shapes of their
/// own where they are still simulated.
void release_split_chunk_shapes(const destructible_runtime& runtime, destructible& parts)
{
    for(uint32_t c = 0; c < parts.chunk_owners.size(); ++c)
    {
        if(!is_chunk_shape_leaving(runtime, parts, c))
        {
            continue;
        }
        if(B3_IS_NON_NULL(parts.chunk_shapes[c]) && b3Shape_IsValid(parts.chunk_shapes[c]))
        {
            b3DestroyShape(parts.chunk_shapes[c], false);
        }
        parts.chunk_shapes[c] = b3_nullShapeId;
        parts.chunk_owners[c] = no_destructible_island;
        const auto& item = parts.asset->chunks[c];
        for(uint32_t p = item.first_piece; p < item.first_piece + item.piece_count; ++p)
        {
            parts.piece_owners[p] = no_destructible_island;
        }
    }
}

/// Gives each island that holds a whole chunk, none of whose pieces has a shape yet, the chunk's one hull in place of
/// a hull per piece: the part that stands keeps a shape per chunk it did not lose a piece of, as a part that broke off
/// does. Marks the islands it gave shapes in @p touched.
void add_chunk_shapes(const destructible_runtime& runtime,
                      destructible& parts,
                      const destructible_shape_defs& defs,
                      std::vector<uint8_t>& touched)
{
    for(uint32_t c = 0; c < parts.chunk_owners.size(); ++c)
    {
        const auto& item = parts.asset->chunks[c];
        const auto* bytes = parts.asset->get_chunk_hull(c);
        if(parts.chunk_owners[c] != no_destructible_island || bytes == nullptr || item.piece_count < 2)
        {
            continue;
        }
        const uint32_t island = runtime.graph.get_island_of(item.first_piece);
        const bool is_whole_chunk = is_island_simulated(runtime, island) && island < parts.bodies.size() &&
                                    B3_IS_NON_NULL(parts.bodies[island]) && is_chunk_in_island(runtime, parts, c, island);
        if(!is_whole_chunk)
        {
            continue;
        }
        const auto first = parts.piece_owners.begin() + item.first_piece;
        const bool has_piece_shapes = std::any_of(first,
                                                  first + item.piece_count,
                                                  [](uint32_t piece_owner)
                                                  {
                                                      return piece_owner != no_destructible_island;
                                                  });
        if(has_piece_shapes)
        {
            continue;
        }
        // The chunk's hull names no piece: a hit on it lands on the piece nearest the point.
        const b3ShapeDef& def = defs.get(runtime.islands[island].is_small);
        const auto* hull = reinterpret_cast<const b3HullData*>(bytes);
        parts.chunk_shapes[c] = create_part_shape(parts.bodies[island], def, hull, parts.scale);
        parts.chunk_owners[c] = island;
        std::fill(first, first + item.piece_count, island);
        touched[island] = 1;
    }
}

/// Takes away the shapes of pieces whose island changed or is cleared, while their bodies still stand.
void release_moved_piece_shapes(const destructible_runtime& runtime, destructible& parts)
{
    for(uint32_t p = 0; p < parts.piece_owners.size(); ++p)
    {
        if(parts.piece_owners[p] == get_wanted_piece_owner(runtime, p))
        {
            continue;
        }
        if(B3_IS_NON_NULL(parts.piece_shapes[p]) && b3Shape_IsValid(parts.piece_shapes[p]))
        {
            b3DestroyShape(parts.piece_shapes[p], false);
        }
        parts.piece_shapes[p] = b3_nullShapeId;
        parts.piece_owners[p] = no_destructible_island;
    }
}

/// A body taken out of the world while most of its shapes come off, with the velocities it goes on with.
struct emptied_body
{
    b3BodyId body{};
    b3Vec3 linear_velocity{};
    b3Vec3 angular_velocity{};
};

/// Takes out of the world the bodies that lose more shapes than they keep. Taking a shape off a body in the world walks
/// all of the body's contacts; out of the world it has none, so they go in one sweep however many shapes leave.
void take_out_emptied_bodies(const destructible_runtime& runtime,
                             const destructible& parts,
                             std::vector<emptied_body>& emptied)
{
    thread_local std::vector<uint32_t> leaving;
    leaving.assign(parts.bodies.size(), 0);
    for(uint32_t p = 0; p < parts.piece_owners.size(); ++p)
    {
        const uint32_t owner = parts.piece_owners[p];
        if(owner < leaving.size() && B3_IS_NON_NULL(parts.piece_shapes[p]) && owner != get_wanted_piece_owner(runtime, p))
        {
            ++leaving[owner];
        }
    }
    for(uint32_t c = 0; c < parts.chunk_owners.size(); ++c)
    {
        if(parts.chunk_owners[c] < leaving.size() && is_chunk_shape_leaving(runtime, parts, c))
        {
            ++leaving[parts.chunk_owners[c]];
        }
    }
    for(uint32_t i = 0; i < leaving.size(); ++i)
    {
        const b3BodyId body = parts.bodies[i];
        if(leaving[i] == 0 || B3_IS_NULL(body) || !b3Body_IsValid(body) ||
           2 * leaving[i] <= static_cast<uint32_t>(b3Body_GetShapeCount(body)))
        {
            continue;
        }
        emptied.push_back({body, b3Body_GetLinearVelocity(body), b3Body_GetAngularVelocity(body)});
        b3Body_Disable(body);
    }
}

/// Puts the bodies take_out_emptied_bodies took out back into the world, moving as they did.
void put_back_emptied_bodies(const std::vector<emptied_body>& emptied)
{
    for(const auto& item : emptied)
    {
        b3Body_Enable(item.body);
        if(b3Body_GetType(item.body) == b3_dynamicBody)
        {
            b3Body_SetLinearVelocity(item.body, item.linear_velocity);
            b3Body_SetAngularVelocity(item.body, item.angular_velocity);
        }
    }
}

/// Takes the shapes of pieces whose island changed off the bodies that still stand.
void release_left_shapes(const destructible_runtime& runtime, destructible& parts)
{
    thread_local std::vector<emptied_body> emptied;
    emptied.clear();
    take_out_emptied_bodies(runtime, parts, emptied);
    release_split_chunk_shapes(runtime, parts);
    release_moved_piece_shapes(runtime, parts);
    put_back_emptied_bodies(emptied);
}

/// Destroys the bodies of the islands being cleared, their shapes with them: one sweep of a body's contacts, where
/// taking its shapes off one by one walks them for each shape.
void destroy_cleared_island_bodies(destructible_runtime& runtime, destructible& parts)
{
    for(uint32_t i = 0; i < parts.bodies.size(); ++i)
    {
        if(is_island_simulated(runtime, i))
        {
            continue;
        }
        auto& body = parts.bodies[i];
        if(B3_IS_NON_NULL(body) && b3Body_IsValid(body))
        {
            b3DestroyBody(body);
        }
        body = b3_nullBodyId;
        runtime.islands[i].has_body = false;
    }
}

/// Makes the body of a new island where the part it broke off is now, moving as that part's point there moves.
auto make_island_body(world& w, entt::handle owner, destructible_runtime& runtime, destructible& parts, uint32_t index)
    -> b3BodyId
{
    const auto& island = runtime.graph.get_islands()[index];
    math::vec3 position = parts.placed_position;
    math::quat rotation = parts.placed_rotation;
    b3Vec3 linear_velocity = b3Vec3_zero;
    b3Vec3 angular_velocity = b3Vec3_zero;
    const uint32_t parent = island.parent;
    if(parent < parts.bodies.size() && B3_IS_NON_NULL(parts.bodies[parent]) && b3Body_IsValid(parts.bodies[parent]))
    {
        const b3BodyId parent_body = parts.bodies[parent];
        const b3Transform frame = b3Body_GetTransform(parent_body);
        position = box3d::from_b3_pos(frame.p);
        rotation = box3d::from_b3(frame.q);
        if(b3Body_GetType(parent_body) == b3_dynamicBody)
        {
            const math::vec3 center = position + rotation * (island.center_of_mass * runtime.scale);
            linear_velocity = b3Body_GetWorldPointVelocity(parent_body, box3d::to_b3_pos(center));
            angular_velocity = b3Body_GetAngularVelocity(parent_body);
        }
    }
    auto& state = runtime.islands[index];
    linear_velocity = b3Add(linear_velocity, box3d::to_b3(state.launch_velocity));
    state.launch_velocity = math::vec3(0.0f);
    const b3BodyType type = island.anchored ? b3_staticBody : b3_dynamicBody;
    const b3BodyId body = make_destructible_body(w, owner, type, position, rotation);
    if(type == b3_dynamicBody)
    {
        b3Body_SetLinearVelocity(body, linear_velocity);
        b3Body_SetAngularVelocity(body, angular_velocity);
    }
    state.place(position, rotation);
    state.velocity = box3d::from_b3(linear_velocity);
    state.has_body = true;
    return body;
}

/// Gives each simulated island that has no body one, moving as the part it broke off.
void make_new_island_bodies(world& w, entt::handle owner, destructible_runtime& runtime, destructible& parts)
{
    for(uint32_t i = 0; i < parts.bodies.size(); ++i)
    {
        auto& body = parts.bodies[i];
        if(is_island_simulated(runtime, i) && (B3_IS_NULL(body) || !b3Body_IsValid(body)))
        {
            body = make_island_body(w, owner, runtime, parts, i);
            parts.versions[i] = UINT32_MAX;
        }
    }
}

/// Makes the body of each simulated island static where the island is held and dynamic where nothing holds it: an
/// object without a hold still has the whole object's static body when it starts to fall.
void set_island_body_types(destructible_runtime& runtime, destructible& parts)
{
    const auto& islands = runtime.graph.get_islands();
    for(uint32_t i = 0; i < parts.bodies.size(); ++i)
    {
        const b3BodyId body = parts.bodies[i];
        if(!is_island_simulated(runtime, i) || B3_IS_NULL(body))
        {
            continue;
        }
        runtime.islands[i].has_body = true;
        const b3BodyType wanted = islands[i].anchored ? b3_staticBody : b3_dynamicBody;
        if(b3Body_GetType(body) != wanted)
        {
            b3Body_SetType(body, wanted);
            parts.versions[i] = UINT32_MAX;
        }
    }
}

/**
 * @brief Makes the bodies of a destructible match the islands of its run-time state: new islands get bodies moving as
 *        the part they broke off, islands that lost pieces lose their shapes, cleared ones lose their bodies.
 */
void sync_destructible_islands(world& w, entt::handle owner, destructible_component& comp, destructible& parts)
{
    auto& runtime = *comp.get_runtime();
    const auto& islands = runtime.graph.get_islands();
    const auto island_count = static_cast<uint32_t>(islands.size());
    runtime.islands.resize(island_count);
    parts.bodies.resize(island_count, b3_nullBodyId);
    parts.versions.resize(island_count, UINT32_MAX);

    parts.runtime = comp.get_runtime();
    parts.has_runtime = true;
    drop_destructible_compound(runtime, parts);
    if(B3_IS_NON_NULL(parts.compound_shape))
    {
        // Whole and held where it stands: the compound stays the collision of every piece.
        runtime.islands.front().has_body = true;
        runtime.built_version = runtime.version;
        return;
    }
    // New islands get their bodies first: one moves as the part it broke off, whose body may go with it being cleared.
    make_new_island_bodies(w, owner, runtime, parts);
    // Shapes whose body went with a cleared island are gone already: the release passes over them.
    destroy_cleared_island_bodies(runtime, parts);
    release_left_shapes(runtime, parts);
    set_island_body_types(runtime, parts);
    find_scaled_piece_hulls(parts);

    // The run-time state keeps the component's mass, which may have changed while playing.
    runtime.density = comp.get_mass() / parts.asset->get_total_volume();
    const destructible_shape_defs defs(comp, owner, parts.group);
    thread_local std::vector<uint8_t> touched;
    touched.assign(island_count, 0);
    add_chunk_shapes(runtime, parts, defs, touched);
    for(uint32_t p = 0; p < parts.piece_owners.size(); ++p)
    {
        const uint32_t island = runtime.graph.get_island_of(p);
        if(parts.piece_owners[p] != no_destructible_island || !is_island_simulated(runtime, island))
        {
            continue;
        }
        const b3BodyId body = parts.bodies[island];
        if(B3_IS_NULL(body))
        {
            continue;
        }
        parts.piece_shapes[p] = add_destructible_piece_shape(parts, body, defs.get(runtime.islands[island].is_small), p);
        parts.piece_owners[p] = island;
        touched[island] = 1;
    }

    for(uint32_t i = 0; i < island_count; ++i)
    {
        const b3BodyId body = parts.bodies[i];
        if(B3_IS_NULL(body) || (touched[i] == 0 && parts.versions[i] == islands[i].version))
        {
            continue;
        }
        if(b3Body_GetType(body) == b3_dynamicBody)
        {
            apply_body_mass(body, runtime.get_island_mass(i));
        }
        parts.versions[i] = islands[i].version;
    }
    runtime.built_version = runtime.version;
}

/// Moves the bodies that stand with the object to where its entity was moved, as for any static body.
void place_anchored_destructible(world& w, destructible_component& comp, entt::handle owner, destructible& parts)
{
    math::vec3 position;
    math::quat rotation;
    math::vec3 scale;
    if(!get_entity_pose(owner, position, rotation, scale))
    {
        return;
    }
    const body_pose stepped = get_pose_with_kinematic_parent(owner.get<transform_component>());
    if(is_same_destructible_pose(stepped.position, stepped.rotation, parts.placed_position, parts.placed_rotation))
    {
        return;
    }
    parts.placed_position = stepped.position;
    parts.placed_rotation = stepped.rotation;
    const b3WorldTransform target = make_world_transform(stepped);
    const auto& runtime = comp.get_runtime();
    for(uint32_t i = 0; i < parts.bodies.size(); ++i)
    {
        const b3BodyId body = parts.bodies[i];
        const bool is_anchored = !runtime || (i < runtime->graph.get_islands().size() &&
                                              runtime->graph.get_islands()[i].anchored);
        if(!is_anchored || B3_IS_NULL(body) || !b3Body_IsValid(body))
        {
            continue;
        }
        place_static_body(w, body, target);
        // Drawn with the entity, which its bodies may trail.
        if(runtime && i < runtime->islands.size())
        {
            runtime->islands[i].place(position, rotation);
        }
    }
}

/// A whole object that falls as one body follows its entity when a script moves it.
void place_whole_destructible(world& w, destructible_component& comp, entt::handle owner, destructible& parts)
{
    const auto& runtime = comp.get_runtime();
    if(!runtime || runtime->islands.empty() || parts.bodies.empty() || !runtime->graph.is_intact())
    {
        return;
    }
    const auto& islands = runtime->graph.get_islands();
    const b3BodyId body = parts.bodies.front();
    if(islands.front().anchored || B3_IS_NULL(body) || !b3Body_IsValid(body))
    {
        return;
    }
    math::vec3 position;
    math::quat rotation;
    math::vec3 scale;
    if(!get_entity_pose(owner, position, rotation, scale))
    {
        return;
    }
    auto& state = runtime->islands.front();
    if(is_same_destructible_pose(position, rotation, runtime->shown_position, runtime->shown_rotation))
    {
        return;
    }
    b3Body_SetTransform(body, box3d::to_b3_pos(position), box3d::to_b3(rotation));
    restart_sleep_count(w, body);
    state.place(position, rotation);
    runtime->shown_position = position;
    runtime->shown_rotation = rotation;
}

/// Makes the shapes of an object with run-time state again with the component's settings, which changed while it
/// played: the whole object's compound at once, the islands' shapes and masses at the next island sync.
void refresh_destructible_shapes(world& w, destructible_component& comp, entt::handle owner, destructible& parts)
{
    if(B3_IS_NON_NULL(parts.compound_shape) && b3Shape_IsValid(parts.compound_shape) && parts.compound &&
       !parts.bodies.empty())
    {
        b3ShapeDef def = make_destructible_shape_def(comp, owner, false, parts.group);
        auto compound = find_destructible_compound(w, parts.asset, parts.scale, def.baseMaterial);
        if(!compound)
        {
            return;
        }
        b3DestroyShape(parts.compound_shape, false);
        parts.compound = std::move(compound);
        parts.compound_shape = b3CreateBakedCompoundShape(parts.bodies.front(), &def, parts.compound->data);
        return;
    }
    const auto release = [](std::vector<b3ShapeId>& shapes, std::vector<uint32_t>& owners)
    {
        for(auto& shape : shapes)
        {
            if(B3_IS_NON_NULL(shape) && b3Shape_IsValid(shape))
            {
                b3DestroyShape(shape, false);
            }
            shape = b3_nullShapeId;
        }
        std::fill(owners.begin(), owners.end(), no_destructible_island);
    };
    release(parts.piece_shapes, parts.piece_owners);
    release(parts.chunk_shapes, parts.chunk_owners);
    std::fill(parts.versions.begin(), parts.versions.end(), UINT32_MAX);
}

/// Builds, rebuilds or updates a destructible's bodies before a step.
void sync_destructible_component(world& w, destructible_component& comp)
{
    auto owner = comp.get_owner();
    const auto& handle = comp.get_asset();
    auto asset = handle ? handle.try_get() : nullptr;
    auto* parts = owner.try_get<destructible>();
    const bool is_loaded = asset && asset->has_pieces();
    if(!is_loaded)
    {
        if(parts != nullptr)
        {
            destroy_destructible(owner);
        }
        return;
    }
    const auto& runtime = comp.get_runtime();
    const bool is_runtime_replaced = parts != nullptr && parts->has_runtime && parts->runtime.lock() != runtime;
    const bool needs_build =
        parts == nullptr || parts->asset != asset || is_runtime_replaced || (comp.are_settings_dirty() && !runtime);
    const bool needs_refresh = comp.are_settings_dirty() && runtime && !needs_build;
    comp.set_settings_dirty(false);
    if(needs_build)
    {
        if(parts != nullptr)
        {
            release_destructible(*parts);
        }
        build_destructible(w, owner, comp, asset);
        parts = owner.try_get<destructible>();
        if(parts == nullptr)
        {
            return;
        }
    }
    if(needs_refresh)
    {
        refresh_destructible_shapes(w, comp, owner, *parts);
    }
    place_anchored_destructible(w, comp, owner, *parts);
    place_whole_destructible(w, comp, owner, *parts);
    const bool is_changed = runtime && (runtime->version != runtime->built_version ||
                                        parts->bodies.size() < runtime->islands.size());
    if(is_changed || (needs_refresh && B3_IS_NULL(parts->compound_shape)))
    {
        sync_destructible_islands(w, owner, comp, *parts);
    }
}

/// Reads where every island's body is after a step.
void read_destructible(destructible_component& comp, destructible& parts)
{
    const auto& runtime = comp.get_runtime();
    if(!runtime)
    {
        return;
    }
    const auto count = std::min(parts.bodies.size(), runtime->islands.size());
    for(size_t i = 0; i < count; ++i)
    {
        const b3BodyId body = parts.bodies[i];
        auto& state = runtime->islands[i];
        if(B3_IS_NULL(body) || !b3Body_IsValid(body))
        {
            continue;
        }
        state.previous_position = state.position;
        state.previous_rotation = state.rotation;
        const b3Transform frame = b3Body_GetTransform(body);
        state.position = box3d::from_b3_pos(frame.p);
        state.rotation = box3d::from_b3(frame.q);
        if(b3Body_GetType(body) == b3_dynamicBody)
        {
            state.velocity = box3d::from_b3(b3Body_GetLinearVelocity(body));
            state.asleep = !b3Body_IsAwake(body);
        }
        else
        {
            state.velocity = math::vec3(0.0f);
            state.asleep = true;
        }
    }
}

/// One body of a hit: the shape it met the other with.
struct destructible_hit_side
{
    b3BodyId body{};
    b3ShapeId shape{};
    uint64_t material{0};
    /// Kilograms, 0 for a static or kinematic body.
    float mass{0.0f};
    /// The destructible the body is a part of. Null for any other body.
    entt::entity destructible{entt::null};
};

/// A hit of a step between two bodies, one of them a destructible's.
struct destructible_hit
{
    destructible_hit_side a;
    destructible_hit_side b;
    math::vec3 point{0.0f};
    /// Points from A to B.
    math::vec3 normal{0.0f};
    float impulse{0.0f};
};

/// One body of @p shape's hit, with its user material @p material.
auto make_hit_side(const entt::registry& registry, b3ShapeId shape, uint64_t material) -> destructible_hit_side
{
    destructible_hit_side side;
    side.body = b3Shape_GetBody(shape);
    side.shape = shape;
    side.material = material;
    side.mass = b3Body_GetType(side.body) == b3_dynamicBody ? b3Body_GetMass(side.body) : 0.0f;
    const entt::entity entity = decode_entity(b3Body_GetUserData(side.body));
    if(entity != entt::null && registry.valid(entity) && registry.all_of<destructible>(entity))
    {
        side.destructible = entity;
    }
    return side;
}

/// Half the narrowest side of @p side's shape bounds, for a moving body: the meters around a hit's point it presses
/// on. A static or kinematic body presses on no more than a piece: a floor is wider than what lands on it.
auto get_pressing_radius(const destructible_hit_side& side) -> float
{
    if(!(side.mass > 0.0f) || !b3Shape_IsValid(side.shape))
    {
        return 0.0f;
    }
    const b3AABB bounds = b3Shape_GetAABB(side.shape);
    const b3Vec3 size = b3Sub(bounds.upperBound, bounds.lowerBound);
    return 0.5f * std::min({size.x, size.y, size.z});
}

/// Queues the damage the hit of @p other did on the destructible that @p target belongs to, if it is one, pushing
/// along @p push_direction. The damage is full within the meters around the point the other body pressed on, and fades
/// over about a piece beyond.
void damage_destructible_by_hit(entt::registry& registry,
                                const destructible_hit_side& target,
                                const destructible_hit_side& other,
                                const destructible_hit& hit,
                                const math::vec3& push_direction)
{
    if(target.destructible == entt::null)
    {
        return;
    }
    const auto& parts = registry.get<destructible>(target.destructible);
    auto* comp = registry.try_get<destructible_component>(target.destructible);
    if(comp == nullptr || !comp->get_impact_damage())
    {
        return;
    }
    const float other_radius = get_pressing_radius(other);
    destructible_damage_request request;
    request.point = hit.point;
    request.amount = hit.impulse;
    request.radius = parts.impact_radius + other_radius;
    request.full_radius = other_radius;
    // A body that moves took the hit's momentum in the contact already.
    if(b3Body_GetType(target.body) != b3_dynamicBody)
    {
        request.push = push_direction * hit.impulse;
        request.pusher_mass = other.mass;
        request.pusher = other.mass > 0.0f ? b3StoreBodyId(other.body) : 0;
    }
    // A chunk's one hull names no piece: the hit lands on the piece nearest the point.
    const int piece = decode_destructible_piece(target.material);
    request.piece = piece >= 0 ? static_cast<uint32_t>(piece) : UINT32_MAX;
    request.is_on_object = true;
    comp->queue_damage(request);
}

/// Whether @p hit is between @p body_a and @p body_b, either way round.
auto is_hit_between(const destructible_hit& hit, b3BodyId body_a, b3BodyId body_b) -> bool
{
    return (B3_ID_EQUALS(hit.a.body, body_a) && B3_ID_EQUALS(hit.b.body, body_b)) ||
           (B3_ID_EQUALS(hit.a.body, body_b) && B3_ID_EQUALS(hit.b.body, body_a));
}

/// Turns the step's hits on destructibles into damage: the impulse of each is the pair's reduced mass times the speed
/// they met at, a static side counting as infinitely heavy. A pair of bodies hits once a step, the hardest of its
/// hits: a body that meets several pieces at once is one impact.
void collect_destructible_hits(world& w, entt::registry& registry)
{
    if(registry.storage<destructible>().empty())
    {
        return;
    }
    APP_SCOPE_PERF("Physics/Box3D/Destructible Hits");
    const b3ContactEvents events = b3World_GetContactEvents(w.id);
    thread_local std::vector<destructible_hit> hits;
    hits.clear();
    for(int i = 0; i < events.hitCount; ++i)
    {
        const b3ContactHitEvent& event = events.hitEvents[i];
        if(!b3Shape_IsValid(event.shapeIdA) || !b3Shape_IsValid(event.shapeIdB))
        {
            continue;
        }
        destructible_hit hit;
        hit.a = make_hit_side(registry, event.shapeIdA, event.userMaterialIdA);
        hit.b = make_hit_side(registry, event.shapeIdB, event.userMaterialIdB);
        if(hit.a.mass <= 0.0f && hit.b.mass <= 0.0f)
        {
            continue;
        }
        // The bodies of an entity that hears its collisions report their hits too.
        if(hit.a.destructible == entt::null && hit.b.destructible == entt::null)
        {
            continue;
        }
        const float reduced_mass = hit.a.mass > 0.0f && hit.b.mass > 0.0f
                                       ? hit.a.mass * hit.b.mass / (hit.a.mass + hit.b.mass)
                                       : std::max(hit.a.mass, hit.b.mass);
        hit.impulse = reduced_mass * event.approachSpeed;
        hit.point = box3d::from_b3_pos(event.point);
        hit.normal = box3d::from_b3(event.normal);
        const auto same = std::find_if(hits.begin(),
                                       hits.end(),
                                       [&](const destructible_hit& other)
                                       {
                                           return is_hit_between(other, hit.a.body, hit.b.body);
                                       });
        if(same == hits.end())
        {
            hits.push_back(hit);
        }
        else if(hit.impulse > same->impulse)
        {
            *same = hit;
        }
    }
    for(const auto& hit : hits)
    {
        // The normal points from A to B: B drives A back along -normal, A drives B along +normal.
        damage_destructible_by_hit(registry, hit.a, hit.b, hit, -hit.normal);
        damage_destructible_by_hit(registry, hit.b, hit.a, hit, hit.normal);
    }
}

/// Tells the scripts of each joint that broke since the last dispatch, and of its bodies.
void dispatch_broken_joints(box3d::world& world, unravel::scene& scn)
{
    if(world.broken_joints.empty())
    {
        return;
    }
    // Scripts may break or destroy more joints while this runs: hand them a list of their own.
    const auto broken = std::move(world.broken_joints);
    world.broken_joints.clear();
    auto& scripting = engine::context().get_cached<script_system>();
    for(const auto& item : broken)
    {
        auto joint = scn.create_handle(item.entity);
        if(!joint)
        {
            continue;
        }
        auto* comp = joint.try_get<joint_component>();
        if(comp == nullptr)
        {
            continue;
        }
        scripting.on_joint_break(joint, comp->get_body_a(), comp->get_resolved_body_b(), item.force, item.torque);
    }
}

/// Adds the points of a contact, stated from the side of @p self: Box3D's anchors are relative to each body's center of
/// mass, and its normal points from shape A to shape B.
void add_contact_points(const b3ContactData& contact, b3BodyId self, std::vector<manifold_point>& points)
{
    const b3BodyId body_a = b3Shape_GetBody(contact.shapeIdA);
    const b3BodyId body_b = b3Shape_GetBody(contact.shapeIdB);
    const math::vec3 center_a = from_b3_pos(b3Body_GetWorldCenter(body_a));
    const math::vec3 center_b = from_b3_pos(b3Body_GetWorldCenter(body_b));
    const bool is_self_a = B3_ID_EQUALS(body_a, self);
    for(int m = 0; m < contact.manifoldCount; ++m)
    {
        const b3Manifold& manifold = contact.manifolds[m];
        const math::vec3 normal = is_self_a ? from_b3(manifold.normal) : -from_b3(manifold.normal);
        for(int i = 0; i < manifold.pointCount; ++i)
        {
            const b3ManifoldPoint& touched = manifold.points[i];
            const math::vec3 point_a = center_a + from_b3(touched.anchorA);
            const math::vec3 point_b = center_b + from_b3(touched.anchorB);
            auto& point = points.emplace_back();
            point.a = is_self_a ? point_a : point_b;
            point.b = is_self_a ? point_b : point_a;
            point.normal_on_a = normal;
            point.normal_on_b = -normal;
            point.distance = touched.separation;
            point.impulse = touched.totalNormalImpulse;
            // Negative while the two come at each other. Measured for shapes with hit events (needs_contact_speed).
            point.speed = std::max(-touched.normalVelocity, 0.0f);
        }
    }
}

/// The point of a sensor contact. Box3D reports what is inside a sensor without geometry, so it is where the visitor
/// comes closest to the sensor's middle.
auto make_sensor_point(b3ShapeId sensor, b3ShapeId visitor) -> manifold_point
{
    const math::vec3 center = from_b3_pos(b3Body_GetWorldCenter(b3Shape_GetBody(sensor)));
    const math::vec3 closest = from_b3(b3Shape_GetClosestPoint(visitor, to_b3(center)));
    const math::vec3 inwards = center - closest;
    const float length = math::length(inwards);

    manifold_point point;
    point.a = closest;
    point.b = closest;
    point.normal_on_b = length > 0.0f ? inwards / length : math::vec3{0.0f, 1.0f, 0.0f};
    point.normal_on_a = -point.normal_on_b;
    return point;
}

/// The point of a contact of the character mover, stated from the character: the mover's normal points at it.
auto make_mover_point(const mover_contact& contact) -> manifold_point
{
    manifold_point point;
    point.a = contact.point;
    point.b = contact.point;
    point.normal_on_a = -contact.normal;
    point.normal_on_b = contact.normal;
    point.distance = contact.separation;
    point.speed = contact.speed;
    return point;
}

/// Calls @p visit with each contact of a body of @p self and the entity on the other side.
template<typename Visit>
void each_touched_entity(world& w, unravel::scene& scn, entt::handle self, b3BodyId body, Visit&& visit)
{
    // One that is turned off has none.
    if(!b3Body_IsValid(body))
    {
        return;
    }
    w.each_contact(body,
                   [&](const b3ContactData& contact)
                   {
                       const bool is_self_a = B3_ID_EQUALS(b3Shape_GetBody(contact.shapeIdA), body);
                       const auto other = scn.create_handle(
                           contact_entity_from_shape(*scn.registry, is_self_a ? contact.shapeIdB : contact.shapeIdA));
                       if(other && other != self)
                       {
                           visit(other, contact);
                       }
                   });
}

/// Notes what a body of @p self touches.
void note_body_contacts(world& w, unravel::scene& scn, entt::handle self, b3BodyId body)
{
    each_touched_entity(w,
                        scn,
                        self,
                        body,
                        [&](entt::handle other, const b3ContactData& contact)
                        {
                            if(auto* points = w.contacts.touch(self, other, contact_kind::collision))
                            {
                                add_contact_points(contact, body, *points);
                            }
                        });
}

/// Notes what ran into a character that hears its collisions. Its body stopped them in the world step, so its own next
/// move finds them at rest. What its last move touched is noted already, at the speed the character met it.
void note_hits_on_character(world& w, unravel::scene& scn, entt::handle self, const character_controller& cc)
{
    each_touched_entity(w,
                        scn,
                        self,
                        cc.body,
                        [&](entt::handle other, const b3ContactData& contact)
                        {
                            const bool is_noted = std::any_of(cc.touching.begin(),
                                                              cc.touching.end(),
                                                              [&](const mover_contact& met)
                                                              {
                                                                  return met.entity == other.entity();
                                                              });
                            auto* points = is_noted ? nullptr : w.contacts.touch(self, other, contact_kind::collision);
                            if(points != nullptr)
                            {
                                add_contact_points(contact, cc.body, *points);
                            }
                        });
}

/// Notes what is inside the sensors of an entity that hears of it.
void note_sensor_visitors(world& w, unravel::scene& scn, entt::handle self)
{
    const auto* body = self.try_get<rigidbody>();
    if(body == nullptr || !body->shapes_are_sensor || !b3Body_IsValid(body->body) || !b3Body_IsEnabled(body->body))
    {
        return;
    }
    for(const b3ShapeId sensor : body->shapes)
    {
        const bool is_sensor = b3Shape_IsValid(sensor) && b3Shape_IsSensor(sensor);
        const int capacity = is_sensor ? b3Shape_GetSensorCapacity(sensor) : 0;
        w.visitor_scratch.resize(size_t(capacity));
        const int count = capacity > 0 ? b3Shape_GetSensorData(sensor, w.visitor_scratch.data(), capacity) : 0;
        for(int i = 0; i < count; ++i)
        {
            const b3ShapeId visitor = w.visitor_scratch[size_t(i)];
            const auto other = scn.create_handle(contact_entity_from_shape(*scn.registry, visitor));
            if(!other || other == self)
            {
                continue;
            }
            auto* points = w.contacts.touch(self, other, contact_kind::sensor);
            if(points != nullptr && points->empty())
            {
                points->push_back(make_sensor_point(sensor, visitor));
            }
        }
    }
}

/// Calls @p visit with each body of an entity, whatever it belongs to, but a character's: its own, a ragdoll's limbs, a
/// terrain's tiles, plants, the parts of a destructible.
template<typename Visit>
void each_body_of(const world& w, entt::handle self, Visit&& visit)
{
    if(const auto* body = self.try_get<rigidbody>())
    {
        visit(body->body);
    }
    if(const auto* limbs = self.try_get<ragdoll>())
    {
        for(const auto& limb : limbs->parts)
        {
            visit(limb.body.body);
        }
    }
    if(const auto terrain = w.terrains.find(self.entity()); terrain != w.terrains.end())
    {
        for(const b3BodyId tile : terrain->second.bodies)
        {
            visit(tile);
        }
    }
    if(const auto plants = w.foliage.find(self.entity()); plants != w.foliage.end())
    {
        for(const auto& plant : plants->second)
        {
            visit(plant.second);
        }
    }
    if(const auto* parts = self.try_get<destructible>())
    {
        for(const b3BodyId part : parts->bodies)
        {
            visit(part);
        }
    }
}

/// Notes what the bodies of an entity that hears its collisions touch. One side is enough: the other hears of the same
/// pair.
void note_collisions_of(world& w, unravel::scene& scn, entt::handle self)
{
    each_body_of(w,
                 self,
                 [&](b3BodyId body)
                 {
                     note_body_contacts(w, scn, self, body);
                 });
    if(const auto* character = self.try_get<character_controller>())
    {
        note_hits_on_character(w, scn, self, *character);
    }
}

/// Has Box3D measure the speed the bodies of an entity meet others at, or stop, once its collisions are heard or no
/// longer. The shapes made later take it from make_shape_def.
void measure_contact_speed(entt::registry& registry, entt::entity entity, bool is_heard)
{
    const auto* w = registry.ctx().find<world>();
    if(w == nullptr || !w->is_valid())
    {
        return;
    }
    const entt::handle self(registry, entity);
    const bool has_hit_events = needs_contact_speed(self, is_heard);
    const auto apply = [&](b3BodyId body)
    {
        if(b3Body_IsValid(body))
        {
            b3Body_EnableHitEvents(body, has_hit_events);
        }
    };
    each_body_of(*w, self, apply);
    if(const auto* character = self.try_get<character_controller>())
    {
        apply(character->body);
    }
}

void on_create_hears_collisions(entt::registry& registry, entt::entity entity)
{
    measure_contact_speed(registry, entity, true);
}

void on_destroy_hears_collisions(entt::registry& registry, entt::entity entity)
{
    measure_contact_speed(registry, entity, false);
}

/// Notes what a character touched in its last step.
void note_character_contacts(world& w, unravel::scene& scn, entt::handle self, const character_controller& cc)
{
    for(const auto& contact : cc.touching)
    {
        const auto other = scn.create_handle(contact.entity);
        if(!other || other == self)
        {
            continue;
        }
        if(auto* points = w.contacts.touch(self, other, contact_kind::collision))
        {
            points->push_back(make_mover_point(contact));
        }
    }
}

/// Reports the contacts that began and ended in the last step.
void report_contacts(world& w, unravel::scene& scn)
{
    APP_SCOPE_PERF("Physics/Box3D/Process Contacts");
    auto& contacts = w.contacts;
    contacts.begin_step();
    if(contacts.may_anyone_hear(contact_kind::collision))
    {
        // Every character, heard or not: its body forms no contacts with static and kinematic ones, so a wall that
        // hears finds the character from the character's side alone. And first: the one that moved knows how fast it
        // met a body, which the body's contact with the character's proxy may not tell.
        scn.registry->view<character_controller>().each(
            [&](auto entity, auto&& cc)
            {
                note_character_contacts(w, scn, scn.create_handle(entity), cc);
            });
        contacts.each_hearing(contact_kind::collision,
                              [&](entt::handle entity)
                              {
                                  note_collisions_of(w, scn, entity);
                              });
    }
    contacts.each_hearing(contact_kind::sensor,
                          [&](entt::handle entity)
                          {
                              note_sensor_visitors(w, scn, entity);
                          });
    contacts.end_step();
}

} // namespace
} // namespace box3d

namespace unravel
{

void box3d_backend::init()
{
    b3SetLogFcn(&box3d::log_callback);
    b3SetAssertFcn(&box3d::assert_callback);

    const b3Version version = b3GetVersion();
    APPLOG_INFO("box3d: version {}.{}.{}, {} precision",
                version.major,
                version.minor,
                version.revision,
                b3IsDoublePrecision() ? "double" : "single");
}

void box3d_backend::deinit()
{
}

void box3d_backend::on_create_component(entt::registry& r, entt::entity e)
{
    auto world = r.ctx().find<box3d::world>();
    if(world)
    {
        entt::handle entity(r, e);
        auto& comp = entity.get<physics_component>();
        box3d::sync_physics_body(*world, comp, true);
    }
}

void box3d_backend::on_destroy_component(entt::registry& r, entt::entity e)
{
    auto world = r.ctx().find<box3d::world>();
    if(world)
    {
        entt::handle entity(r, e);
        box3d::destroy_physics_body(*world, entity, true);
    }
}

void box3d_backend::on_destroy_box3d_rigidbody_component(entt::registry& r, entt::entity e)
{
    auto world = r.ctx().find<box3d::world>();
    if(world)
    {
        entt::handle entity(r, e);
        box3d::destroy_physics_body(*world, entity, false);
    }
}

void box3d_backend::set_terrain_colliders(entt::handle entity, const physical_terrain& terrain)
{
    remove_terrain_colliders(entity);
    auto* world = entity.registry()->ctx().find<box3d::world>();
    if(world == nullptr || !world->is_valid() || !terrain.data)
    {
        return;
    }
    const terrain_data& data = *terrain.data;
    const terrain_layout& layout = data.layout;
    auto& colliders = world->terrains[entity.entity()];
    colliders.data = terrain.data;
    const b3SurfaceMaterial surface = box3d::make_surface_material(terrain.material);
    // A cell's material index is the layer painted most there (cook_box3d_height_field).
    std::vector<b3SurfaceMaterial> layer_surfaces;
    layer_surfaces.reserve(terrain.layer_materials.size());
    for(const auto& material : terrain.layer_materials)
    {
        layer_surfaces.push_back(box3d::make_surface_material(material));
    }
    if(!layer_surfaces.empty())
    {
        // Box3D clamps a cell's index to the last material: a layer painted past the terrain's layers takes its own.
        layer_surfaces.resize(MAX_TERRAIN_LAYERS, surface);
    }
    const uint64_t category = box3d::get_layer_bits(entity);
    for(uint32_t tile_z = 0; tile_z < layout.tiles_z; ++tile_z)
    {
        for(uint32_t tile_x = 0; tile_x < layout.tiles_x; ++tile_x)
        {
            const terrain_tile& tile = data.get_tile(tile_x, tile_z);
            const std::vector<uint8_t>& blob = tile.box3d_height_field;
            if(blob.size() < sizeof(b3HeightFieldData))
            {
                continue;
            }
            const auto* height_field = reinterpret_cast<const b3HeightFieldData*>(blob.data());
            if(height_field->version != B3_HEIGHT_FIELD_VERSION || size_t(height_field->byteCount) != blob.size())
            {
                APPLOG_WARNING("A terrain tile's collision was baked by another version of the physics and was left out.");
                continue;
            }
            b3BodyDef def = b3DefaultBodyDef();
            def.type = b3_staticBody;
            def.userData = box3d::encode_entity(entity.entity());
            const math::vec3 corner = terrain.origin + math::vec3(float(tile_x) * layout.get_tile_size(),
                                                                  0.0f,
                                                                  float(tile_z) * layout.get_tile_size());
            def.position = box3d::to_b3_pos(corner);
            def.rotation = box3d::identity_quat();
            const b3BodyId body = b3CreateBody(world->id, &def);
            b3ShapeDef shape = box3d::make_shape_def(entity, box3d::make_filter(category, UINT64_MAX));
            shape.baseMaterial = layer_surfaces.empty() ? surface : layer_surfaces.front();
            shape.materials = layer_surfaces.empty() ? nullptr : layer_surfaces.data();
            shape.materialCount = int(layer_surfaces.size());
            b3CreateHeightFieldShape(body, &shape, height_field);
            colliders.bodies.push_back(body);
        }
    }
}

void box3d_backend::remove_terrain_colliders(entt::handle entity)
{
    auto* world = entity.registry()->ctx().find<box3d::world>();
    if(world == nullptr)
    {
        return;
    }
    auto found = world->terrains.find(entity.entity());
    if(found == world->terrains.end())
    {
        return;
    }
    for(const b3BodyId body : found->second.bodies)
    {
        if(b3Body_IsValid(body))
        {
            b3DestroyBody(body);
        }
    }
    world->terrains.erase(found);
}

namespace
{
/// The convex hull of @p mesh, made from the hull points its compile found (mesh::get_hull_points) the first time a
/// plant asks, and again once the mesh loads again; null for a mesh too flat to collide.
auto get_foliage_hull_data(box3d::world& world, const asset_handle<mesh>& mesh) -> const b3HullData*
{
    const auto source = mesh.try_get();
    if(!source)
    {
        return nullptr;
    }
    auto& entry = world.foliage_hulls[mesh.id()];
    if(entry.source.lock() == source)
    {
        return entry.hull;
    }
    // The plants' shapes keep their copies of the hull it replaces.
    if(entry.hull != nullptr)
    {
        b3DestroyHull(entry.hull);
    }
    std::vector<b3Vec3> points;
    points.reserve(source->get_hull_points().size());
    for(const auto& point : source->get_hull_points())
    {
        points.push_back(box3d::to_b3(point));
    }
    entry.source = source;
    entry.hull = points.size() >= 4 ? box3d::create_hull_within_limits(points.data(), int(points.size())) : nullptr;
    if(entry.hull == nullptr)
    {
        APPLOG_WARNING("The plants of {} have no convex collider: the mesh is too flat to collide.", mesh.id());
    }
    return entry.hull;
}

/// Adds the shape of @p collider to @p body: its mesh's hull @p hull at its scale, or without one its trunk's capsule.
void add_foliage_shape(b3BodyId body, const b3ShapeDef& def, const physical_foliage_collider& collider, const b3HullData* hull)
{
    if(hull != nullptr)
    {
        b3CreateTransformedHullShape(body, &def, hull, box3d::identity_transform(), box3d::to_b3(math::vec3(collider.scale)));
        return;
    }
    // The capsule standing in the trunk's box: its radius the box's half width, its caps within the box.
    const math::vec3 centre = collider.trunk.get_center() * collider.scale;
    const float radius = std::max(collider.trunk.get_extents().x * collider.scale, box3d::min_half_extent);
    const float half_line = std::max(collider.trunk.get_extents().y * collider.scale - radius, 0.0f);
    if(half_line * 2.0f < B3_MIN_CAPSULE_LENGTH)
    {
        b3Sphere sphere;
        sphere.center = box3d::to_b3(centre);
        sphere.radius = radius;
        b3CreateSphereShape(body, &def, &sphere);
        return;
    }
    b3Capsule capsule;
    capsule.center1 = box3d::to_b3(centre - math::vec3(0.0f, half_line, 0.0f));
    capsule.center2 = box3d::to_b3(centre + math::vec3(0.0f, half_line, 0.0f));
    capsule.radius = radius;
    b3CreateCapsuleShape(body, &def, &capsule);
}
} // namespace

namespace
{
/// Destroys the bodies of the plants @p removed (by id) of @p bodies; Box3D wakes what rested on them.
void destroy_foliage_bodies(std::unordered_map<uint32_t, b3BodyId>& bodies, const std::vector<uint32_t>& removed)
{
    for(const uint32_t id : removed)
    {
        const auto found = bodies.find(id);
        if(found == bodies.end())
        {
            continue;
        }
        if(b3Body_IsValid(found->second))
        {
            b3DestroyBody(found->second);
        }
        bodies.erase(found);
    }
}

/// Moves the plant body @p body where @p collider now stands.
void move_foliage_body(box3d::world& world, b3BodyId body, const physical_foliage_collider& collider)
{
    b3WorldTransform target;
    target.p = box3d::to_b3_pos(collider.position);
    target.q = box3d::to_b3(collider.rotation);
    box3d::place_static_body(world, body, target);
}

/// The static body of @p collider of @p entity's plants in @p world, in category @p category, with the default surface,
/// as a body without a material has; none for a plant without a shape, or whose mesh is too flat to collide.
auto create_foliage_body(box3d::world& world, entt::handle entity, const physical_foliage_collider& collider, uint64_t category)
    -> hpp::optional<b3BodyId>
{
    if(!collider.hull && !collider.trunk.is_populated())
    {
        return hpp::nullopt;
    }
    const b3HullData* hull = collider.hull ? get_foliage_hull_data(world, collider.hull) : nullptr;
    if(collider.hull && hull == nullptr)
    {
        return hpp::nullopt;
    }
    b3BodyDef def = b3DefaultBodyDef();
    def.type = b3_staticBody;
    def.userData = box3d::encode_entity(entity.entity());
    def.position = box3d::to_b3_pos(collider.position);
    def.rotation = box3d::to_b3(collider.rotation);
    const b3BodyId body = b3CreateBody(world.id, &def);
    b3ShapeDef shape = box3d::make_shape_def(entity, box3d::make_filter(category, UINT64_MAX));
    shape.baseMaterial = box3d::make_surface_material(physics_material{});
    // Plants exist only near moving bodies: sensors would see them come and go with those, not with themselves.
    shape.enableSensorEvents = false;
    add_foliage_shape(body, shape, collider, hull);
    // A plant can be made into a sleeping body.
    box3d::wake_bodies_around(world, body);
    return body;
}
} // namespace

void box3d_backend::update_foliage_colliders(entt::handle entity,
                                             const std::vector<physical_foliage_collider>& added,
                                             const std::vector<uint32_t>& removed)
{
    auto* world = entity.registry()->ctx().find<box3d::world>();
    if(world == nullptr || !world->is_valid())
    {
        return;
    }
    auto& bodies = world->foliage[entity.entity()];
    destroy_foliage_bodies(bodies, removed);
    const uint64_t category = box3d::get_layer_bits(entity);
    for(const auto& collider : added)
    {
        if(const auto held = bodies.find(collider.id); held != bodies.end())
        {
            move_foliage_body(*world, held->second, collider);
        }
        else if(const auto made = create_foliage_body(*world, entity, collider, category))
        {
            bodies.emplace(collider.id, *made);
        }
    }
}

void box3d_backend::remove_foliage_colliders(entt::handle entity)
{
    auto* world = entity.registry()->ctx().find<box3d::world>();
    if(world == nullptr)
    {
        return;
    }
    auto found = world->foliage.find(entity.entity());
    if(found == world->foliage.end())
    {
        return;
    }
    std::vector<uint32_t> every;
    for(const auto& entry : found->second)
    {
        every.push_back(entry.first);
    }
    destroy_foliage_bodies(found->second, every);
    world->foliage.erase(found);
}

void box3d_backend::on_create_cc_component(entt::registry& r, entt::entity e)
{
    auto world = r.ctx().find<box3d::world>();
    if(world)
    {
        entt::handle entity(r, e);
        auto& comp = entity.get<character_controller_component>();
        box3d::sync_character_controller_body(*world, comp, true);
    }
}

void box3d_backend::on_destroy_cc_component(entt::registry& r, entt::entity e)
{
    auto world = r.ctx().find<box3d::world>();
    if(world)
    {
        entt::handle entity(r, e);
        box3d::destroy_character_controller_body(*world, entity, true);
    }
}

void box3d_backend::on_destroy_box3d_cc_component(entt::registry& r, entt::entity e)
{
    auto world = r.ctx().find<box3d::world>();
    if(world)
    {
        entt::handle entity(r, e);
        box3d::destroy_character_controller_body(*world, entity, false);
    }
}

void box3d_backend::on_create_joint_component(entt::registry& r, entt::entity e)
{
    // Made by the next sync, once both bodies exist.
}

void box3d_backend::on_destroy_joint_component(entt::registry& r, entt::entity e)
{
    if(r.ctx().find<box3d::world>() == nullptr)
    {
        return;
    }
    entt::handle entity(r, e);
    box3d::destroy_joint(entity);
    entity.remove<box3d::joint>();
}

void box3d_backend::on_destroy_box3d_joint_component(entt::registry& r, entt::entity e)
{
    if(r.ctx().find<box3d::world>() == nullptr)
    {
        return;
    }
    if(auto* joint = r.try_get<box3d::joint>(e))
    {
        box3d::destroy_joint_id(joint->id);
    }
}

void box3d_backend::on_create_ragdoll_component(entt::registry& r, entt::entity e)
{
    // Built by the next sync from the animated pose the physics system captures.
}

void box3d_backend::on_destroy_ragdoll_component(entt::registry& r, entt::entity e)
{
    auto* world = r.ctx().find<box3d::world>();
    if(world == nullptr)
    {
        return;
    }
    entt::handle entity(r, e);
    world->contacts.release(entity, contact_end_reason::other_disabled, !scene::is_destroy_suppressed());
    box3d::destroy_ragdoll(entity);
}

void box3d_backend::on_destroy_box3d_ragdoll_component(entt::registry& r, entt::entity e)
{
    // A destroyed entity loses this component before its ragdoll_component (entt empties the newest pools
    // first), so the bodies are released here rather than by the ragdoll_component's hook.
    if(r.ctx().find<box3d::world>() == nullptr)
    {
        return;
    }
    if(auto* ragdoll = r.try_get<box3d::ragdoll>(e))
    {
        box3d::release_ragdoll(entt::handle(r, e), *ragdoll);
    }
}

void box3d_backend::on_create_destructible_component(entt::registry& /*r*/, entt::entity /*e*/)
{
    // Built by the next sync, once the asset has loaded.
}

void box3d_backend::on_destroy_destructible_component(entt::registry& r, entt::entity e)
{
    auto* world = r.ctx().find<box3d::world>();
    if(world == nullptr)
    {
        return;
    }
    const entt::handle entity(r, e);
    world->contacts.release(entity, contact_end_reason::other_disabled, !scene::is_destroy_suppressed());
    box3d::destroy_destructible(entity);
}

void box3d_backend::on_destroy_box3d_destructible_component(entt::registry& r, entt::entity e)
{
    // A destroyed entity loses this component before its destructible_component (entt empties the newest pools
    // first), so the bodies are released here.
    if(r.ctx().find<box3d::world>() == nullptr)
    {
        return;
    }
    if(auto* parts = r.try_get<box3d::destructible>(e))
    {
        box3d::release_destructible(*parts);
    }
}

void box3d_backend::sync_destructible(entt::handle entity)
{
    auto* world = entity.registry()->ctx().find<box3d::world>();
    auto* comp = entity.try_get<destructible_component>();
    if(world == nullptr || !world->is_valid() || comp == nullptr || !entity.all_of<active_component>())
    {
        return;
    }
    APP_SCOPE_PERF("Physics/Box3D/Rebuild Destructible");
    box3d::sync_destructible_component(*world, *comp);
}

void box3d_backend::carry_on_pusher(std::uint64_t body_handle, const math::vec3& direction, float speed)
{
    const b3BodyId body = b3LoadBodyId(body_handle);
    if(!b3Body_IsValid(body) || b3Body_GetType(body) != b3_dynamicBody)
    {
        return;
    }
    const math::vec3 velocity = box3d::from_b3(b3Body_GetLinearVelocity(body));
    const float along = math::dot(velocity, direction);
    if(along < speed)
    {
        b3Body_SetLinearVelocity(body, box3d::to_b3(velocity + direction * (speed - along)));
    }
}

void box3d_backend::move_character(character_controller_component& comp, const math::vec3& displacement)
{
    auto owner = comp.get_owner();
    auto* cc = owner.try_get<box3d::character_controller>();
    if(!cc)
    {
        return;
    }
    // Accumulate for the next step; consumed exactly once so catch-up steps do not
    // re-apply it.
    cc->pending_displacement += displacement;
}

auto box3d_backend::get_point_velocity(const physics_component& comp, const math::vec3& position) const -> math::vec3
{
    const b3BodyId body = box3d::find_body_id(comp.get_owner());
    if(B3_IS_NULL(body) || !b3Body_IsAwake(body))
    {
        return math::vec3{0.0f};
    }
    return box3d::get_point_velocity(body, position);
}

void box3d_backend::jump_character(character_controller_component& comp, const math::vec3& direction)
{
    auto owner = comp.get_owner();
    auto* cc = owner.try_get<box3d::character_controller>();
    if(!cc || !cc->grounded)
    {
        return;
    }
    cc->velocity = comp.launch(direction);
    cc->grounded = false;
    cc->jumping = true;
}

void box3d_backend::apply_impulse_character(character_controller_component& comp, const math::vec3& impulse)
{
    auto owner = comp.get_owner();
    auto* cc = owner.try_get<box3d::character_controller>();
    if(!cc)
    {
        return;
    }
    // The controller has no mass; an impulse is a velocity change.
    cc->velocity.y += impulse.y;
    comp.set_knockback(comp.get_knockback() + impulse);
}

void box3d_backend::warp_character(character_controller_component& comp, const math::vec3& position)
{
    auto owner = comp.get_owner();
    auto* cc = owner.try_get<box3d::character_controller>();
    if(!cc)
    {
        return;
    }
    // The transform moves too: a script that also turns the character this frame dirties the transform, and the
    // next sync then places the controller where the transform is, which must already be the warp target.
    if(auto* transform = owner.try_get<transform_component>())
    {
        transform->set_position_global(position);
    }
    box3d::set_character_pose(*cc, position + comp.get_center(), cc->rotation);
    comp.end_knockback_and_ride();
}

void box3d_backend::set_character_linear_velocity(character_controller_component& comp, const math::vec3& velocity)
{
    auto owner = comp.get_owner();
    auto* cc = owner.try_get<box3d::character_controller>();
    if(!cc)
    {
        return;
    }
    cc->velocity = velocity;
    comp.replace_velocity(velocity);
}

void box3d_backend::on_create_active_component(entt::registry& r, entt::entity e)
{
    auto world = r.ctx().find<box3d::world>();
    if(world)
    {
        entt::handle entity(r, e);
        if(auto* body = entity.try_get<box3d::rigidbody>())
        {
            box3d::set_rigidbody_active(*body, true);
        }
        if(auto* cc = entity.try_get<box3d::character_controller>())
        {
            if(b3Body_IsValid(cc->body) && !b3Body_IsEnabled(cc->body))
            {
                b3Body_Enable(cc->body);
            }
        }
    }
}

void box3d_backend::on_destroy_active_component(entt::registry& r, entt::entity e)
{
    auto world = r.ctx().find<box3d::world>();
    if(world)
    {
        entt::handle entity(r, e);

        // Deactivating pulls the body out of the world exactly like destroying does, so
        // it owes the same exits. Suppression, raised only while a destroy runs, tells the
        // two apart: the pre-destroy phase already reported a destroyed entity's.
        const bool notify = !scene::is_destroy_suppressed();
        world->contacts.release(entity, contact_end_reason::other_disabled, notify);

        if(auto* body = entity.try_get<box3d::rigidbody>())
        {
            box3d::set_rigidbody_active(*body, false);
        }
        if(auto* comp = entity.try_get<physics_component>())
        {
            comp->end_kinematic_motion();
        }
        if(auto* comp = entity.try_get<character_controller_component>())
        {
            comp->end_knockback_and_ride();
        }
        if(auto* cc = entity.try_get<box3d::character_controller>())
        {
            cc->touching.clear();
            if(b3Body_IsValid(cc->body) && b3Body_IsEnabled(cc->body))
            {
                b3Body_Disable(cc->body);
            }
        }
        // An inactive joint lets go; an active one is made again where its entity then stands.
        if(entity.all_of<box3d::joint>())
        {
            box3d::destroy_joint(entity);
        }
        if(entity.all_of<box3d::ragdoll>())
        {
            box3d::destroy_ragdoll(entity);
        }
        // An inactive destructible is made whole again where its entity then stands.
        if(entity.all_of<box3d::destructible>())
        {
            box3d::destroy_destructible(entity);
        }
        if(auto* destructible = entity.try_get<destructible_component>())
        {
            destructible->reset_runtime_state();
        }
    }
}

void box3d_backend::apply_explosion_force(physics_component& comp,
                                          float explosion_force,
                                          const math::vec3& explosion_position,
                                          float explosion_radius,
                                          float upwards_modifier,
                                          force_mode mode)
{
    if(comp.get_body_type() != rigidbody_type::dynamic)
    {
        return;
    }

    auto* world = box3d::find_box3d_world();
    if(!world)
    {
        return;
    }

    auto* body = box3d::prepare_dynamic_body(*world, comp);
    if(!body)
    {
        return;
    }

    const math::vec3 body_position = box3d::from_b3_pos(b3Body_GetPosition(body->body));
    math::vec3 direction = body_position - explosion_position;
    const float distance = math::length(direction);

    if(distance > explosion_radius && explosion_radius > 0.0f)
    {
        return;
    }

    direction = distance > 0.0f ? direction / distance : math::vec3{0.0f};

    if(upwards_modifier != 0.0f)
    {
        direction.y += upwards_modifier;
        direction = math::normalize(direction);
    }

    const float attenuation = explosion_radius > 0.0f ? (1.0f - (distance / explosion_radius)) : 1.0f;
    const math::vec3 force = direction * explosion_force * attenuation;

    if(box3d::add_force(body->body, box3d::to_b3(force), mode))
    {
        comp.set_velocity_internal(box3d::from_b3(b3Body_GetLinearVelocity(body->body)));
    }
}

void box3d_backend::apply_force(physics_component& comp, const math::vec3& force, force_mode mode)
{
    if(comp.get_body_type() != rigidbody_type::dynamic)
    {
        return;
    }

    auto* world = box3d::find_box3d_world();
    if(!world)
    {
        return;
    }

    auto* body = box3d::prepare_dynamic_body(*world, comp);
    if(!body)
    {
        return;
    }

    if(!box3d::add_force(body->body, box3d::to_b3(force), mode))
    {
        return;
    }

    // Cache only - do not dirty, or the next sync can fight the just-applied impulse.
    comp.set_velocity_internal(box3d::from_b3(b3Body_GetLinearVelocity(body->body)));
}

void box3d_backend::apply_force_at_position(physics_component& comp,
                                            const math::vec3& force,
                                            const math::vec3& position,
                                            force_mode mode)
{
    if(comp.get_body_type() != rigidbody_type::dynamic || math::dot(force, force) <= 0.0f)
    {
        return;
    }
    auto* world = box3d::find_box3d_world();
    if(!world)
    {
        return;
    }
    auto* body = box3d::prepare_dynamic_body(*world, comp);
    if(!body)
    {
        return;
    }
    const b3Pos point = box3d::to_b3_pos(position);
    b3Vec3 value = box3d::to_b3(force);
    switch(mode)
    {
        case force_mode::acceleration:
            value = b3MulSV(b3Body_GetMass(body->body), value);
            [[fallthrough]];
        case force_mode::force:
            b3Body_ApplyForce(body->body, value, point, true);
            break;
        case force_mode::velocity_change:
            value = b3MulSV(b3Body_GetMass(body->body), value);
            [[fallthrough]];
        case force_mode::impulse:
            b3Body_ApplyLinearImpulse(body->body, value, point, true);
            break;
    }
    comp.set_velocity_internal(box3d::from_b3(b3Body_GetLinearVelocity(body->body)));
    comp.set_angular_velocity_internal(box3d::from_b3(b3Body_GetAngularVelocity(body->body)));
}

void box3d_backend::set_body_awake(physics_component& comp, bool awake)
{
    if(comp.get_body_type() != rigidbody_type::dynamic)
    {
        return;
    }
    auto owner = comp.get_owner();
    if(auto* body = owner.try_get<box3d::rigidbody>(); body && b3Body_IsValid(body->body))
    {
        b3Body_SetAwake(body->body, awake);
        auto* world = box3d::find_box3d_world();
        if(awake && world != nullptr)
        {
            // A wake-up also restarts the count towards sleep, as in PhysX and Unity.
            box3d::restart_sleep_count(*world, body->body);
        }
        comp.set_sleeping_internal(!awake);
    }
}

void box3d_backend::set_gravity(const math::vec3& gravity)
{
    if(auto* world = box3d::find_box3d_world(); world && world->is_valid())
    {
        b3World_SetGravity(world->id, box3d::to_b3(gravity));
    }
}

auto box3d_backend::get_gravity() const -> math::vec3
{
    if(auto* world = box3d::find_box3d_world(); world && world->is_valid())
    {
        return box3d::from_b3(b3World_GetGravity(world->id));
    }
    return get_default_gravity();
}

void box3d_backend::explode(const math::vec3& center, float radius, float falloff, float impulse_per_area, int layer_mask)
{
    auto* world = box3d::find_box3d_world();
    if(!world || !world->is_valid())
    {
        return;
    }
    b3ExplosionDef def = b3DefaultExplosionDef();
    def.maskBits = box3d::to_filter_bits(layer_mask);
    def.position = box3d::to_b3_pos(center);
    def.radius = std::max(radius, 0.0f);
    def.falloff = std::max(falloff, 0.0f);
    def.impulsePerArea = impulse_per_area;
    b3World_Explode(world->id, &def);
}

auto box3d_backend::shape_cast(const physics_compound_shape& shape,
                               const math::vec3& origin,
                               const math::quat& rotation,
                               const math::vec3& direction,
                               float max_distance,
                               int layer_mask,
                               bool query_sensors) -> hpp::optional<raycast_hit>
{
    auto* world = box3d::find_box3d_world();
    if(!world)
    {
        return {};
    }
    return box3d::shape_cast_closest(*world, shape, origin, rotation, direction, max_distance, layer_mask, query_sensors);
}

auto box3d_backend::shape_cast_all(const physics_compound_shape& shape,
                                   const math::vec3& origin,
                                   const math::quat& rotation,
                                   const math::vec3& direction,
                                   float max_distance,
                                   int layer_mask,
                                   bool query_sensors) -> physics_vector<raycast_hit>
{
    auto* world = box3d::find_box3d_world();
    if(!world)
    {
        return {};
    }
    return box3d::shape_cast_all(*world, shape, origin, rotation, direction, max_distance, layer_mask, query_sensors);
}

auto box3d_backend::shape_overlap(const physics_compound_shape& shape,
                                  const math::vec3& origin,
                                  const math::quat& rotation,
                                  int layer_mask,
                                  bool query_sensors) -> physics_vector<entt::entity>
{
    auto* world = box3d::find_box3d_world();
    if(!world)
    {
        return {};
    }
    return box3d::shape_overlap(*world, shape, origin, rotation, layer_mask, query_sensors);
}

auto box3d_backend::get_world_stats() const -> world_stats
{
    world_stats stats;
    auto* world = box3d::find_box3d_world();
    if(!world || !world->is_valid())
    {
        return stats;
    }
    const b3Counters counters = b3World_GetCounters(world->id);
    // The world's own body (world::ground), which joints without a second body hold on to, is none of the scene's.
    stats.body_count = counters.bodyCount - 1;
    stats.awake_body_count = b3World_GetAwakeBodyCount(world->id);
    stats.shape_count = counters.shapeCount;
    stats.contact_count = counters.contactCount;
    auto& registry = *engine::context().get_cached<ecs>().get_scene().registry;
    // The joints that hold bodies on their frozen axes are the backend's own, none of the scene's.
    stats.joint_count = counters.jointCount - int(registry.storage<box3d::position_lock>().size());
    stats.island_count = counters.islandCount;
    stats.step_ms = b3World_GetProfile(world->id).step;
    return stats;
}

void box3d_backend::apply_torque(physics_component& comp, const math::vec3& torque, force_mode mode)
{
    if(comp.get_body_type() != rigidbody_type::dynamic)
    {
        return;
    }

    auto* world = box3d::find_box3d_world();
    if(!world)
    {
        return;
    }

    auto* body = box3d::prepare_dynamic_body(*world, comp);
    if(!body)
    {
        return;
    }

    // About a frozen axis the body is heavy, which an angular acceleration would make up for.
    const auto* lock = comp.get_owner().try_get<box3d::turn_lock>();
    const math::bvec3 frozen = lock != nullptr ? lock->frozen : math::bvec3{false};
    const b3Vec3 free_torque = box3d::without_frozen_axes(box3d::to_b3(torque), frozen);
    if(!box3d::add_torque(body->body, free_torque, mode))
    {
        return;
    }

    comp.set_angular_velocity_internal(box3d::from_b3(b3Body_GetAngularVelocity(body->body)));
}

void box3d_backend::clear_kinematic_velocities(physics_component& comp)
{
    if(comp.get_body_type() != rigidbody_type::kinematic)
    {
        return;
    }

    auto owner = comp.get_owner();
    if(auto* body = owner.try_get<box3d::rigidbody>(); body && b3Body_IsValid(body->body))
    {
        b3Body_SetLinearVelocity(body->body, b3Vec3_zero);
        b3Body_SetAngularVelocity(body->body, b3Vec3_zero);
        comp.set_velocity_internal(math::vec3{0.0f});
        comp.set_angular_velocity_internal(math::vec3{0.0f});
    }
}

auto box3d_backend::ray_cast(const math::vec3& origin,
                             const math::vec3& direction,
                             float max_distance,
                             int layer_mask,
                             bool query_sensors) -> hpp::optional<raycast_hit>
{
    auto* world = box3d::find_box3d_world();
    if(!world)
    {
        return {};
    }
    return world->ray_cast_closest(origin, direction, max_distance, layer_mask, query_sensors);
}

auto box3d_backend::ray_cast_all(const math::vec3& origin,
                                 const math::vec3& direction,
                                 float max_distance,
                                 int layer_mask,
                                 bool query_sensors) -> physics_vector<raycast_hit>
{
    auto* world = box3d::find_box3d_world();
    if(!world)
    {
        return {};
    }
    return world->ray_cast_all(origin, direction, max_distance, layer_mask, query_sensors);
}

auto box3d_backend::sphere_cast(const math::vec3& origin,
                                const math::vec3& direction,
                                float radius,
                                float max_distance,
                                int layer_mask,
                                bool query_sensors) -> hpp::optional<raycast_hit>
{
    auto* world = box3d::find_box3d_world();
    if(!world)
    {
        return {};
    }
    return world->sphere_cast_closest(origin, direction, radius, max_distance, layer_mask, query_sensors);
}

auto box3d_backend::sphere_cast_all(const math::vec3& origin,
                                    const math::vec3& direction,
                                    float radius,
                                    float max_distance,
                                    int layer_mask,
                                    bool query_sensors) -> physics_vector<raycast_hit>
{
    auto* world = box3d::find_box3d_world();
    if(!world)
    {
        return {};
    }
    return world->sphere_cast_all(origin, direction, radius, max_distance, layer_mask, query_sensors);
}

auto box3d_backend::sphere_overlap(const math::vec3& origin, float radius, int layer_mask, bool query_sensors)
    -> physics_vector<entt::entity>
{
    auto* world = box3d::find_box3d_world();
    if(!world)
    {
        return {};
    }
    return world->sphere_overlap(origin, radius, layer_mask, query_sensors);
}

void box3d_backend::on_play_begin(rtti::context& ctx)
{
    auto& ec = ctx.get_cached<ecs>();
    auto& scn = ec.get_scene();
    auto& registry = *scn.registry;

    auto& world = registry.ctx().emplace<box3d::world>(box3d::create_world());
    if(!world.is_valid())
    {
        APPLOG_ERROR("box3d: failed to create world");
    }
    world.contacts.start(registry, get_contact_listener());

    registry.on_destroy<box3d::rigidbody>().connect<&on_destroy_box3d_rigidbody_component>();
    registry.on_destroy<box3d::character_controller>().connect<&on_destroy_box3d_cc_component>();
    registry.on_destroy<box3d::joint>().connect<&on_destroy_box3d_joint_component>();
    registry.on_destroy<box3d::ragdoll>().connect<&on_destroy_box3d_ragdoll_component>();
    registry.on_destroy<box3d::destructible>().connect<&on_destroy_box3d_destructible_component>();
    registry.on_construct<active_component>().connect<&on_create_active_component>();
    registry.on_destroy<active_component>().connect<&on_destroy_active_component>();
    registry.on_construct<hears_collisions>().connect<&box3d::on_create_hears_collisions>();
    registry.on_destroy<hears_collisions>().connect<&box3d::on_destroy_hears_collisions>();

    registry.view<physics_component>().each(
        [&](auto e, auto&& comp)
        {
            box3d::sync_physics_body(world, comp, true);
        });
    registry.view<character_controller_component>().each(
        [&](auto e, auto&& comp)
        {
            box3d::sync_character_controller_body(world, comp, true);
        });
    registry.view<joint_component>().each(
        [&](auto e, auto&& comp)
        {
            comp.get_state() = {};
            comp.set_needs_rebuild(true);
        });
    registry.view<ragdoll_component>().each(
        [&](auto e, auto&& comp)
        {
            comp.reset_runtime_state();
        });
    registry.view<destructible_component>().each(
        [&](auto e, auto&& comp)
        {
            comp.reset_runtime_state();
        });
}

void box3d_backend::on_play_end(rtti::context& ctx)
{
    auto& ec = ctx.get_cached<ecs>();
    auto& registry = *ec.get_scene().registry;

    auto& world = registry.ctx().get<box3d::world>();

    // Drop the whole graph before the bodies go. Play end is a bulk teardown, so no
    // exits are owed.
    world.contacts.stop();
    world.broken_joints.clear();

    registry.view<joint_component>().each(
        [&](auto e, auto&& comp)
        {
            box3d::destroy_joint(comp.get_owner());
            comp.get_owner().template remove<box3d::joint>();
            comp.get_state() = {};
        });
    registry.view<ragdoll_component>().each(
        [&](auto e, auto&& comp)
        {
            box3d::destroy_ragdoll(comp.get_owner());
            comp.reset_runtime_state();
        });
    registry.view<destructible_component>().each(
        [&](auto e, auto&& comp)
        {
            box3d::destroy_destructible(comp.get_owner());
            comp.reset_runtime_state();
        });

    registry.view<character_controller_component>().each(
        [&](auto e, auto&& comp)
        {
            box3d::destroy_character_controller_body(world, comp.get_owner(), true);
        });
    registry.view<physics_component>().each(
        [&](auto e, auto&& comp)
        {
            box3d::destroy_physics_body(world, comp.get_owner(), true);
        });

    registry.on_destroy<box3d::joint>().disconnect<&on_destroy_box3d_joint_component>();
    registry.on_destroy<box3d::ragdoll>().disconnect<&on_destroy_box3d_ragdoll_component>();
    registry.on_destroy<box3d::destructible>().disconnect<&on_destroy_box3d_destructible_component>();
    registry.on_construct<active_component>().disconnect<&on_create_active_component>();
    registry.on_destroy<active_component>().disconnect<&on_destroy_active_component>();
    registry.on_construct<hears_collisions>().disconnect<&box3d::on_create_hears_collisions>();
    registry.on_destroy<hears_collisions>().disconnect<&box3d::on_destroy_hears_collisions>();
    registry.on_destroy<box3d::character_controller>().disconnect<&on_destroy_box3d_cc_component>();
    registry.on_destroy<box3d::rigidbody>().disconnect<&on_destroy_box3d_rigidbody_component>();

    // The world takes the terrains' and the plants' bodies with it; the hulls it does not own.
    world.terrains.clear();
    world.foliage.clear();
    for(auto& entry : world.foliage_hulls)
    {
        if(entry.second.hull != nullptr)
        {
            b3DestroyHull(entry.second.hull);
        }
    }
    world.foliage_hulls.clear();
    world.destructible_compounds.clear();
    box3d::destroy_world(world);
    registry.ctx().erase<box3d::world>();
}

void box3d_backend::on_pause(rtti::context& ctx)
{
}

void box3d_backend::on_resume(rtti::context& ctx)
{
}

void box3d_backend::sync_to_physics(rtti::context& ctx, delta_t step_dt)
{
    APP_SCOPE_PERF("Physics/Box3D/Sync Transforms To Physics");
    auto& ec = ctx.get_cached<ecs>();
    auto& registry = *ec.get_scene().registry;
    auto& world = registry.ctx().get<box3d::world>();
    const float dt = step_dt.count();

    registry.view<transform_component, physics_component, active_component>().each(
        [&](auto e, auto&& transform, auto&& rigidbody, auto&& active_comp)
        {
            box3d::to_physics(world, transform, rigidbody, dt);
        });
    registry.view<transform_component, character_controller_component, active_component>().each(
        [&](auto e, auto&& transform, auto&& cc_comp, auto&& active_comp)
        {
            box3d::to_physics_cc(world, transform, cc_comp);
        });
    // Joints and ragdolls after the bodies: a joint needs both of its bodies, a ragdoll its character's controller.
    registry.view<joint_component, active_component>().each(
        [&](auto e, auto&& joint, auto&& active_comp)
        {
            box3d::sync_joint(world, joint);
        });
    registry.view<ragdoll_component, active_component>().each(
        [&](auto e, auto&& ragdoll, auto&& active_comp)
        {
            box3d::sync_ragdoll(world, ragdoll.get_owner(), ragdoll, dt);
        });
    {
        APP_SCOPE_PERF("Physics/Box3D/Sync Destructibles");
        registry.view<destructible_component, active_component>().each(
            [&](auto e, auto&& destructible, auto&& active_comp)
            {
                box3d::sync_destructible_component(world, destructible);
            });
    }
}

void box3d_backend::simulate(delta_t step_dt)
{
    APP_SCOPE_PERF("Physics/Box3D/Simulate Step");
    auto& ctx = engine::context();
    auto& ec = ctx.get_cached<ecs>();
    auto& registry = *ec.get_scene().registry;
    auto& world = registry.ctx().get<box3d::world>();
    if(!world.is_valid())
    {
        return;
    }

    const float dt = step_dt.count();

    // Movers step against the world as it stands, then hand their proxies a target so
    // the solver carries them (and anything they push) through the step.
    {
        APP_SCOPE_PERF("Physics/Box3D/Character Movers");
        registry.view<character_controller_component, box3d::character_controller, active_component>().each(
            [&](auto e, auto&& comp, auto&& cc, auto&& active_comp)
            {
                box3d::step_character(world, comp, cc, dt);
            });
    }

    int sub_steps = box3d::sub_step_count;
    if(ctx.has<settings>())
    {
        sub_steps = std::clamp(ctx.get<settings>().physics.sub_steps, 1, box3d::max_sub_step_count);
    }

    // Exactly one time step per call.
    box3d::begin_frozen_turns(registry);
    world.in_simulate = true;
    b3World_Step(world.id, dt, sub_steps);
    world.in_simulate = false;
    box3d::take_back_frozen_turns(registry);
    box3d::restore_sleep(world, registry);
    registry.view<character_controller_component, box3d::character_controller, active_component>().each(
        [&](auto /*e*/, auto&& comp, auto&& cc, auto&& /*active*/)
        {
            box3d::follow_ground_down(world, comp, cc, dt);
        });

    box3d::collect_broken_joints(world, ec.get_scene());
    box3d::collect_destructible_hits(world, registry);
    world.last_step_seconds = dt;
}

void box3d_backend::sync_from_physics(rtti::context& ctx)
{
    APP_SCOPE_PERF("Physics/Box3D/Sync Transforms From Physics");
    auto& ec = ctx.get_cached<ecs>();
    auto& registry = *ec.get_scene().registry;
    auto& world = registry.ctx().get<box3d::world>();

    registry.view<transform_component, physics_component, active_component>().each(
        [&](auto e, auto&& transform, auto&& rigidbody, auto&& active_comp)
        {
            box3d::from_physics(transform, rigidbody);
        });
    registry.view<transform_component, character_controller_component, active_component>().each(
        [&](auto e, auto&& transform, auto&& cc_comp, auto&& active_comp)
        {
            box3d::from_physics_cc(world, transform, cc_comp);
        });
    registry.view<joint_component, box3d::joint, active_component>().each(
        [&](auto e, auto&& comp, auto&& joint, auto&& active_comp)
        {
            box3d::read_joint_state(joint, comp, world.last_step_seconds);
        });
    registry.view<ragdoll_component, box3d::ragdoll, active_component>().each(
        [&](auto e, auto&& comp, auto&& ragdoll, auto&& active_comp)
        {
            box3d::read_ragdoll(comp, ragdoll);
        });
    {
        APP_SCOPE_PERF("Physics/Box3D/Read Destructibles");
        registry.view<destructible_component, box3d::destructible, active_component>().each(
            [&](auto e, auto&& comp, auto&& parts, auto&& active_comp)
            {
                box3d::read_destructible(comp, parts);
            });
    }
}

void box3d_backend::dispatch_contacts(rtti::context& ctx)
{
    auto& ec = ctx.get_cached<ecs>();
    auto& registry = *ec.get_scene().registry;
    auto& world = registry.ctx().get<box3d::world>();
    if(!world.is_valid())
    {
        return;
    }
    box3d::report_contacts(world, ec.get_scene());
    box3d::dispatch_broken_joints(world, ec.get_scene());
}

void box3d_backend::draw_system_gizmos(rtti::context& ctx, const camera& cam, gfx::dd_raii& dd)
{
    auto& ec = ctx.get_cached<ecs>();
    auto& registry = *ec.get_scene().registry;
    auto* world = registry.ctx().find<box3d::world>();
    if(world && world->is_valid())
    {
        DebugDrawEncoderScopePush scope(dd.encoder);
        b3DebugDraw draw = box3d::make_debug_draw(dd);
        b3World_Draw(world->id, &draw, UINT64_MAX);
    }
}

void box3d_backend::draw_gizmo(rtti::context& ctx, physics_component& comp, const camera& cam, gfx::dd_raii& dd)
{
}

void box3d_backend::draw_gizmo(rtti::context& ctx,
                               character_controller_component& comp,
                               const camera& cam,
                               gfx::dd_raii& dd)
{
    auto owner = comp.get_owner();
    if(!owner || !owner.all_of<transform_component>())
    {
        return;
    }
    auto& transform = owner.get<transform_component>();
    const auto& p = transform.get_position_global();
    const auto& q = transform.get_rotation_global();
    float cylinder_half_height = (comp.get_height() - 2.0f * comp.get_radius()) * 0.5f;
    if(cylinder_half_height < 0.0f)
    {
        cylinder_half_height = 0.0f;
    }
    const auto center = p + comp.get_center();
    const math::vec3 up = q * math::vec3(0.0f, 1.0f, 0.0f);
    const auto top = center + up * cylinder_half_height;
    const auto bottom = center - up * cylinder_half_height;
    dd.encoder.setColor(0xff00ffff);
    dd.encoder.setWireframe(true);
    dd.encoder.drawCapsule({bottom.x, bottom.y, bottom.z}, {top.x, top.y, top.z}, comp.get_radius());
}

} // namespace unravel
