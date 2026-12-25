#include "destruction_system.h"

#include <engine/assets/asset_manager.h>
#include <engine/ecs/components/layer_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/scene.h>
#include <engine/physics/backend/physics_backend.h>
#include <engine/physics/ecs/components/character_controller_component.h>
#include <engine/physics/ecs/components/destructible_component.h>
#include <engine/physics/ecs/components/physics_component.h>
#include <engine/physics/ecs/systems/kinematic_steps.h>
#include <engine/physics/ecs/systems/physics_system.h>
#include <engine/profiler/profiler.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/scripting/ecs/systems/script_system.h>
#include <engine/settings/settings.h>

#include <logging/logging.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <vector>

namespace unravel
{
// Named, not anonymous: the unity build joins sources and their anonymous namespaces.
namespace destruction_system_detail
{
/// How far past a piece's bounds a static collider still holds it, in meters.
constexpr float k_contact_margin = 0.02f;
/// Meters per second a shatter pushes the pieces away from the object's middle, so they fall apart.
constexpr float k_shatter_spread_speed = 1.5f;
/// A held piece covers a face of a part's box when the way to it lies within 45 degrees of the face's normal.
constexpr float k_covering_cosine = 0.7f;

/// The pieces mesh a destructible asset is drawn with once broken, as an asset the renderer can hold.
struct pieces_mesh_entry
{
    std::weak_ptr<destructible> asset;
    asset_handle<mesh> handle;
};

/// A break effect placed in the scene, and the seconds it has left.
struct break_effect_entry
{
    entt::handle entity;
    float time_left{0.0f};
};

/// What destruction keeps for a playing scene, in its registry's context.
struct scene_state
{
    std::vector<pieces_mesh_entry> meshes;
    std::vector<break_effect_entry> effects;
};

/// Numbers the pieces meshes of every scene, so two scenes never register the same key.
std::atomic<std::uint32_t> next_pieces_mesh_id{0};

/// A broken-off part that holds a body or gets one this step, for the debris budget.
struct debris_body
{
    float age{0.0f};
    /// Cubic meters at the object's scale.
    float volume{0.0f};
    destructible_component* comp{nullptr};
    std::uint32_t island{0};
};

auto get_scene_state(entt::registry& registry) -> scene_state&
{
    if(auto* state = registry.ctx().find<scene_state>())
    {
        return *state;
    }
    return registry.ctx().emplace<scene_state>();
}

/// The physics material of @p comp, or the default one's values while it has none.
auto get_material_values(const destructible_component& comp) -> physics_material
{
    const auto& handle = comp.get_material();
    const auto material = handle ? handle.get() : nullptr;
    return material ? *material : physics_material{};
}

/// Whether @p entity holds a destructible that rests against it: it does not move by physics.
auto is_holding_entity(entt::registry& registry, entt::entity entity) -> bool
{
    if(!registry.valid(entity) || registry.all_of<character_controller_component>(entity))
    {
        return false;
    }
    if(const auto* body = registry.try_get<physics_component>(entity))
    {
        return body->get_body_type() == rigidbody_type::static_body;
    }
    if(const auto* other = registry.try_get<destructible_component>(entity))
    {
        return other->get_anchors() != destructible_anchors::none;
    }
    // Terrain and plants collide without a body component, and never move.
    return true;
}

/// Where the bodies of the parts that are held stand, which go along with the body of a platform below them: what hits
/// the object is measured from there, and what is drawn from destruction::get_object_frame.
auto get_held_frame(entt::handle owner, destructible_frame& frame) -> bool
{
    if(!destruction::get_object_frame(owner, frame))
    {
        return false;
    }
    const body_pose pose = get_pose_with_kinematic_parent(owner.get<transform_component>());
    frame.position = pose.position;
    frame.rotation = pose.rotation;
    return true;
}

/// Per piece, whether its lowest corner lies within @p height meters of the object's lowest point, in the world.
auto find_bottom_pieces(const destructible& asset, const destructible_frame& frame, float height)
    -> std::vector<std::uint8_t>
{
    std::vector<float> lowest;
    const float object_lowest = asset.get_lowest_heights(frame, lowest);
    std::vector<std::uint8_t> anchored(asset.pieces.size(), 0);
    for(std::size_t p = 0; p < asset.pieces.size(); ++p)
    {
        anchored[p] = lowest[p] <= object_lowest + height ? 1 : 0;
    }
    return anchored;
}

/// Per piece, whether its bounds touch something that holds it (a static collider, terrain).
auto find_static_contact_pieces(rtti::context& ctx, entt::handle owner, const destructible& asset)
    -> std::vector<std::uint8_t>
{
    std::vector<std::uint8_t> anchored(asset.pieces.size(), 0);
    destructible_frame frame;
    if(!ctx.has<physics_system>() || !get_held_frame(owner, frame))
    {
        return anchored;
    }
    const auto& physics = ctx.get_cached<physics_system>();
    auto& registry = *owner.registry();
    for(std::size_t p = 0; p < asset.pieces.size(); ++p)
    {
        const auto& piece = asset.pieces[p];
        physics_box_shape box;
        box.center = (piece.bounds_min + piece.bounds_max) * 0.5f * frame.scale;
        box.extends = (piece.bounds_max - piece.bounds_min) * math::abs(frame.scale) + math::vec3(2.0f * k_contact_margin);
        physics_compound_shape shape;
        shape.shape = box;
        const auto touched = physics.shape_overlap(shape, frame.position, frame.rotation, layer_reserved::everything_layer, false);
        for(const auto entity : touched)
        {
            if(entity != owner.entity() && is_holding_entity(registry, entity))
            {
                anchored[p] = 1;
                break;
            }
        }
    }
    return anchored;
}

auto find_anchored_pieces(rtti::context& ctx,
                          destructible_component& comp,
                          const destructible& asset,
                          const destructible_frame& frame) -> std::vector<std::uint8_t>
{
    APP_SCOPE_PERF("Physics/Destruction/Find Anchors");
    switch(comp.get_anchors())
    {
        case destructible_anchors::bottom:
            return find_bottom_pieces(asset, frame, comp.get_anchor_height());
        case destructible_anchors::static_contact:
            return find_static_contact_pieces(ctx, comp.get_owner(), asset);
        case destructible_anchors::none:
        default:
            return {};
    }
}

/// Makes the run-time state of a whole object where its entity stands.
auto make_runtime(rtti::context& ctx,
                  destructible_component& comp,
                  const std::shared_ptr<destructible>& asset,
                  const destructible_frame& frame) -> std::shared_ptr<destructible_runtime>
{
    APP_SCOPE_PERF("Physics/Destruction/Make State");
    auto runtime = std::make_shared<destructible_runtime>();
    runtime->asset = asset;
    runtime->scale = frame.scale;
    runtime->density = comp.get_mass() / asset->get_total_volume();

    auto anchored_pieces = find_anchored_pieces(ctx, comp, *asset, frame);
    const bool wants_anchor = comp.get_anchors() != destructible_anchors::none;
    const bool is_held = std::any_of(anchored_pieces.begin(),
                                     anchored_pieces.end(),
                                     [](std::uint8_t anchored)
                                     {
                                         return anchored != 0;
                                     });
    if(wants_anchor && !is_held)
    {
        APPLOG_WARNING("The destructible {} is anchored, but nothing holds any of its pieces: it falls as one body.",
                       comp.get_asset().id());
    }
    runtime->graph.reset(*asset,
                         get_material_values(comp).fracture_strength,
                         wants_anchor && is_held,
                         std::move(anchored_pieces));
    runtime->islands.resize(runtime->graph.get_islands().size());
    for(auto& state : runtime->islands)
    {
        state.place(frame.position, frame.rotation);
    }
    runtime->shown_position = frame.position;
    runtime->shown_rotation = frame.rotation;
    runtime->version = 1;
    return runtime;
}

/// The run-time state of @p comp, made where the object stands when it has none.
auto ensure_runtime(rtti::context& ctx, destructible_component& comp, const std::shared_ptr<destructible>& asset)
    -> destructible_runtime*
{
    if(auto& runtime = comp.get_runtime(); runtime && runtime->asset == asset)
    {
        return runtime.get();
    }
    destructible_frame frame;
    if(!destruction::get_object_frame(comp.get_owner(), frame))
    {
        return nullptr;
    }
    comp.set_runtime(make_runtime(ctx, comp, asset, frame));
    return comp.get_runtime().get();
}

/// Squared meters from @p local, in the object's own space, to the bounds of @p piece at @p scale.
auto get_piece_distance2(const destructible_piece& piece, const math::vec3& local, const math::vec3& scale) -> float
{
    return math::length2((math::clamp(local, piece.bounds_min, piece.bounds_max) - local) * scale);
}

/// The piece nearest @p point, a world position, among those not cleared away; npos when there is none.
auto find_nearest_piece(const destructible_runtime& runtime, const destructible_frame& object, const math::vec3& point)
    -> std::uint32_t
{
    const auto& asset = *runtime.asset;
    const auto& islands = runtime.graph.get_islands();
    const math::vec3 scale = math::abs(runtime.scale);
    std::uint32_t nearest = destruction_graph::npos;
    float nearest_distance = std::numeric_limits<float>::max();
    for(std::uint32_t island = 0; island < islands.size(); ++island)
    {
        if(!runtime.is_live(island))
        {
            continue;
        }
        const math::vec3 local = runtime.get_island_frame(island, object).to_local(point);
        for(const std::uint32_t p : islands[island].pieces)
        {
            const auto& piece = asset.pieces[p];
            const float distance = get_piece_distance2(piece, local, scale) +
                                   1e-6f * math::length2((piece.center_of_mass - local) * scale);
            if(distance < nearest_distance)
            {
                nearest_distance = distance;
                nearest = p;
            }
        }
    }
    return nearest;
}

/// The island a damage request landed on: that of the piece it hit, the kept part when it names none.
auto get_request_island(const destructible_runtime& runtime, const destructible_damage_request& request) -> std::uint32_t
{
    return request.piece < runtime.asset->pieces.size() ? runtime.get_island_of(request.piece) : 0;
}

/// Takes the damage of @p request off the bonds it reaches, in the frame of @p island, the island it landed on.
auto apply_request(destructible_runtime& runtime,
                   const destructible_damage_request& request,
                   std::uint32_t island,
                   const destructible_frame& object) -> bool
{
    const auto& asset = *runtime.asset;
    const destructible_frame frame = runtime.get_island_frame(island, object);
    destruction_damage damage;
    damage.point = frame.to_local(request.point);
    damage.amount = request.amount;
    damage.radius = request.radius;
    damage.full_radius = request.full_radius;
    damage.scale = math::abs(runtime.scale);
    damage.per_area = request.per_area;
    damage.piece = request.piece < asset.pieces.size() ? request.piece : destruction_graph::npos;
    // Damage that reaches out with no piece hit finds each part where it is now.
    thread_local std::vector<math::vec3> island_points;
    if(damage.piece == destruction_graph::npos && request.radius > 0.0f)
    {
        const auto island_count = runtime.graph.get_islands().size();
        island_points.resize(island_count);
        for(std::size_t i = 0; i < island_count; ++i)
        {
            island_points[i] = runtime.get_island_frame(i, object).to_local(request.point);
        }
        damage.island_points = &island_points;
    }
    return runtime.graph.apply_damage(asset, damage);
}

/// The velocity that pushes island @p index of a shatter away from the object's middle, in the world.
auto get_spread_velocity(const destructible_runtime& runtime, const destruction_island& island, const math::quat& rotation)
    -> math::vec3
{
    const math::vec3 middle = (runtime.asset->bounds_min + runtime.asset->bounds_max) * 0.5f;
    const math::vec3 away = rotation * ((island.center_of_mass - middle) * runtime.scale);
    const float distance = math::length(away);
    return distance > 1e-6f ? away * (k_shatter_spread_speed / distance) : math::vec3(0.0f);
}

/// A push of a step's damage: the request that broke bonds, where it landed and how far its push reaches.
struct island_push
{
    destructible_damage_request request;
    /// The island the damage landed on.
    std::uint32_t island{0};
    /// Where the object stands: its held islands' frame.
    destructible_frame object;
    /// Meters around the point within which the parts that break off a held island take a share.
    float reach{0.0f};
};

/// A body whose push broke parts off a held island: it moves on with them, as the part it pushed gave way.
struct carried_pusher
{
    /// The physics backend's own handle of the body.
    std::uint64_t body{0};
    /// Unit direction, in world space.
    math::vec3 direction{0.0f};
    /// Meters per second along the direction it moves on with at least.
    float speed{0.0f};
};

/// The push of @p request, which landed on @p island of the object standing at @p object.
auto make_push(const destructible_runtime& runtime,
               const destructible_damage_request& request,
               std::uint32_t island,
               const destructible_frame& object) -> island_push
{
    const float reach = request.radius > 0.0f ? request.radius : runtime.asset->get_piece_size(runtime.scale);
    return {request, island, object, reach};
}

/// Meters from @p point, in the object's own space, to the nearest piece of island @p index, at the object's scale.
auto get_island_distance(const destructible_runtime& runtime, std::uint32_t index, const math::vec3& point) -> float
{
    const auto& pieces = runtime.asset->pieces;
    const math::vec3 scale = math::abs(runtime.scale);
    float nearest = std::numeric_limits<float>::max();
    for(const std::uint32_t p : runtime.graph.get_islands()[index].pieces)
    {
        nearest = std::min(nearest, get_piece_distance2(pieces[p], point, scale));
    }
    return std::sqrt(nearest);
}

/// Which islands still stand where they were as @p new_islands break off, by island: the held ones, and the new ones,
/// which start where they broke off.
void find_standing_islands(const destructible_runtime& runtime,
                           const std::vector<std::uint32_t>& new_islands,
                           std::vector<std::uint8_t>& standing)
{
    const auto& islands = runtime.graph.get_islands();
    standing.assign(islands.size(), 0);
    for(std::size_t i = 0; i < islands.size(); ++i)
    {
        standing[i] = islands[i].anchored && !islands[i].removed ? 1 : 0;
    }
    for(const std::uint32_t index : new_islands)
    {
        standing[index] = 1;
    }
}

/// A piece an island was bonded to that still stands where it was.
struct blocking_side
{
    /// The unit way from the island to the piece, in the object's own space at its scale.
    math::vec3 direction{0.0f};
    /// The island the piece belongs to.
    std::uint32_t island{0};
};

/// The pieces island @p index was bonded to that still stand where they were (@p standing, by island), into @p sides.
void get_blocking_sides(const destructible_runtime& runtime,
                        std::uint32_t index,
                        const std::vector<std::uint8_t>& standing,
                        std::vector<blocking_side>& sides)
{
    const auto& asset = *runtime.asset;
    const auto& islands = runtime.graph.get_islands();
    sides.clear();
    for(const std::uint32_t piece : islands[index].pieces)
    {
        const auto* links = asset.get_piece_bonds(piece);
        for(std::uint32_t k = 0; k < asset.pieces[piece].bond_count; ++k)
        {
            const auto& bond = asset.bonds[links[k]];
            const std::uint32_t other = runtime.get_island_of(bond.a == piece ? bond.b : bond.a);
            if(other == index || other >= standing.size() || standing[other] == 0)
            {
                continue;
            }
            // A face's normal takes the inverse of a stretch.
            const math::vec3 side = (bond.a == piece ? bond.normal : -bond.normal) / runtime.scale;
            const float length = math::length(side);
            if(length > 1e-6f && std::isfinite(length))
            {
                sides.push_back({side / length, other});
            }
        }
    }
}

/// The push a blast from @p point gives island @p index for each newton second per square meter, in the object's own
/// space at its scale. The faces of the box around the island's pieces that look at the blast take it, those no
/// standing piece (@p sides) covers alone while any of them do: a blast meets an object on its outside, and a part
/// behind another takes it on the faces it shows.
auto get_blast_push(const destructible_runtime& runtime,
                    std::uint32_t index,
                    const math::vec3& point,
                    const std::vector<blocking_side>& sides) -> math::vec3
{
    const auto& pieces = runtime.asset->pieces;
    const auto& island = runtime.graph.get_islands()[index];
    const math::vec3 scaled = (island.center_of_mass - point) * runtime.scale;
    const float length = math::length(scaled);
    if(!(length > 1e-6f))
    {
        return math::vec3(0.0f);
    }
    const math::vec3 direction = scaled / length;
    math::bbox box;
    for(const std::uint32_t p : island.pieces)
    {
        box.add_point(pieces[p].bounds_min);
        box.add_point(pieces[p].bounds_max);
    }
    const math::vec3 size = math::abs(box.get_dimensions() * runtime.scale);
    const math::vec3 areas{size.y * size.z, size.x * size.z, size.x * size.y};
    math::vec3 open(0.0f);
    float shadow = 0.0f;
    for(int axis = 0; axis < 3; ++axis)
    {
        // The face that looks at the blast faces against the way the blast drives the part.
        const float facing = direction[axis] > 0.0f ? -1.0f : 1.0f;
        const bool is_covered = std::any_of(sides.begin(),
                                            sides.end(),
                                            [&](const blocking_side& side)
                                            {
                                                return side.direction[axis] * facing > k_covering_cosine;
                                            });
        open[axis] = is_covered ? 0.0f : areas[axis] * direction[axis];
        shadow += areas[axis] * std::abs(direction[axis]);
    }
    return open != math::vec3(0.0f) ? open : direction * shadow;
}

/// Adds the velocity the blast @p push gives each of @p new_islands that broke off a held island to @p velocities, by
/// island: its impulse per area on the faces the part shows it, full within its full radius and fading to nothing at
/// its reach. A part of a moving island keeps the push the blast gave that island.
void add_blast_velocities(const destructible_runtime& runtime,
                          const std::vector<std::uint32_t>& new_islands,
                          const std::vector<std::uint8_t>& standing,
                          const island_push& push,
                          std::vector<math::vec3>& velocities)
{
    const auto& islands = runtime.graph.get_islands();
    const math::vec3 point = push.object.to_local(push.request.point);
    thread_local std::vector<blocking_side> sides;
    for(const std::uint32_t index : new_islands)
    {
        const float mass = runtime.get_island_mass(index);
        if(!islands[islands[index].parent].anchored || !(mass > 0.0f))
        {
            continue;
        }
        const float distance = get_island_distance(runtime, index, point);
        const float strength = get_reach_weight(distance, push.reach, push.request.full_radius);
        if(strength > 0.0f)
        {
            get_blocking_sides(runtime, index, standing, sides);
            const math::vec3 impulse = get_blast_push(runtime, index, point, sides) * (push.request.amount * strength);
            velocities[index] += push.object.rotation * impulse / mass;
        }
    }
}

/// A push that broke parts off a held island, with what pushed: it moves on with the parts once they are launched.
struct held_push
{
    /// The backend's own handle of the body that pushed.
    std::uint64_t pusher{0};
    /// Newton seconds, in world space.
    math::vec3 push{0.0f};
    /// The kilograms the push is shared over: what pushed and the parts, by their shares.
    float mass{0.0f};
    /// The islands that took a share.
    std::vector<std::uint32_t> parts;
};

/// Adds the velocity @p push gives each of @p new_islands to @p velocities, by island. The parts that broke off a held
/// island near the point share the push with what pushed, more the nearer they are, as the held part stays where it
/// stands; a push with a body behind it goes into @p held_pushes. The parts of a moving island share the push with
/// what is left of that island.
void add_push_velocities(const destructible_runtime& runtime,
                         const std::vector<std::uint32_t>& new_islands,
                         const island_push& push,
                         std::vector<math::vec3>& velocities,
                         std::vector<held_push>& held_pushes)
{
    const auto& islands = runtime.graph.get_islands();
    const auto& request = push.request;
    const bool is_held = islands[push.island].anchored;
    const math::vec3 point = push.object.to_local(request.point);
    thread_local std::vector<float> weights;
    weights.assign(new_islands.size(), 0.0f);
    float mass = request.pusher_mass + (is_held ? 0.0f : runtime.get_island_mass(push.island));
    for(std::size_t i = 0; i < new_islands.size(); ++i)
    {
        const std::uint32_t index = new_islands[i];
        if(islands[index].parent != push.island)
        {
            continue;
        }
        weights[i] = is_held ? get_reach_weight(get_island_distance(runtime, index, point), push.reach, 0.0f) : 1.0f;
        mass += weights[i] * runtime.get_island_mass(index);
    }
    if(!(mass > 0.0f))
    {
        return;
    }
    held_push held;
    for(std::size_t i = 0; i < new_islands.size(); ++i)
    {
        if(weights[i] == 0.0f)
        {
            continue;
        }
        velocities[new_islands[i]] += request.push * (weights[i] / mass);
        held.parts.push_back(new_islands[i]);
    }
    if(is_held && request.pusher != 0 && !held.parts.empty())
    {
        held.pusher = request.pusher;
        held.push = request.push;
        held.mass = mass;
        held_pushes.push_back(std::move(held));
    }
}

/// @p velocity without what would drive it into the parts at @p sides faster than they leave (@p velocities, by
/// island, in world space), the sides turned to the world by @p rotation: a part slides along those beside it.
auto get_free_velocity(const std::vector<blocking_side>& sides,
                       const std::vector<math::vec3>& velocities,
                       const math::quat& rotation,
                       math::vec3 velocity) -> math::vec3
{
    // A second round takes off what the first turned toward a side it had already passed.
    for(int round = 0; round < 2; ++round)
    {
        for(const auto& side : sides)
        {
            const math::vec3 direction = rotation * side.direction;
            const float into = math::dot(velocity - velocities[side.island], direction);
            if(into > 0.0f)
            {
                velocity -= direction * into;
            }
        }
    }
    return velocity;
}

/// Takes off the launch of each of @p new_islands that broke off a held island what would drive it into the parts
/// beside it that stand (@p standing) or leave slower that way: a brick met at a slant leaves through the wall's face
/// instead of wedging against the bricks beside and below it, where friction would stop it, while the parts of a thick
/// object pushed through together leave together.
void free_held_launches(const destructible_runtime& runtime,
                        const std::vector<std::uint32_t>& new_islands,
                        const std::vector<std::uint8_t>& standing,
                        std::vector<math::vec3>& velocities)
{
    const auto& islands = runtime.graph.get_islands();
    thread_local std::vector<math::vec3> launched;
    thread_local std::vector<blocking_side> sides;
    launched = velocities;
    for(const std::uint32_t index : new_islands)
    {
        const std::uint32_t parent = islands[index].parent;
        if(!islands[parent].anchored || launched[index] == math::vec3(0.0f))
        {
            continue;
        }
        get_blocking_sides(runtime, index, standing, sides);
        velocities[index] = get_free_velocity(sides, launched, runtime.islands[parent].rotation, launched[index]);
    }
}

/// Puts the body behind each of @p held_pushes into @p carried, going the way the parts it broke off go (@p
/// velocities, by island), as fast as one with the whole of its share.
void carry_held_pushers(const destructible_runtime& runtime,
                        const std::vector<held_push>& held_pushes,
                        const std::vector<math::vec3>& velocities,
                        std::vector<carried_pusher>& carried)
{
    for(const auto& held : held_pushes)
    {
        math::vec3 momentum(0.0f);
        for(const std::uint32_t index : held.parts)
        {
            momentum += velocities[index] * runtime.get_island_mass(index);
        }
        const float length = math::length(momentum);
        if(length > 0.0f)
        {
            const math::vec3 direction = momentum / length;
            carried.push_back({held.pusher, direction, math::dot(held.push, direction) / held.mass});
        }
    }
}

/// Gives the islands that split off a state where the part they left is, and records them as breaks. Each flies off
/// with its share of @p pushes; the bodies that pushed parts off a held island go into @p carried.
void start_new_islands(const destructible_component& comp,
                       destructible_runtime& runtime,
                       const std::vector<std::uint32_t>& new_islands,
                       const std::vector<island_push>& pushes,
                       bool is_shattered,
                       std::vector<carried_pusher>& carried)
{
    const auto& islands = runtime.graph.get_islands();
    runtime.islands.resize(islands.size());
    thread_local std::vector<math::vec3> launch_velocities;
    thread_local std::vector<std::uint8_t> standing;
    thread_local std::vector<held_push> held_pushes;
    launch_velocities.assign(islands.size(), math::vec3(0.0f));
    held_pushes.clear();
    find_standing_islands(runtime, new_islands, standing);
    for(const auto& push : pushes)
    {
        if(push.request.per_area)
        {
            add_blast_velocities(runtime, new_islands, standing, push, launch_velocities);
        }
        else
        {
            add_push_velocities(runtime, new_islands, push, launch_velocities, held_pushes);
        }
    }
    free_held_launches(runtime, new_islands, standing, launch_velocities);
    carry_held_pushers(runtime, held_pushes, launch_velocities, carried);
    for(const std::uint32_t index : new_islands)
    {
        const auto& island = islands[index];
        auto& state = runtime.islands[index];
        if(island.parent < runtime.islands.size())
        {
            const auto& parent = runtime.islands[island.parent];
            state.position = parent.position;
            state.previous_position = parent.previous_position;
            state.rotation = parent.rotation;
            state.previous_rotation = parent.previous_rotation;
            state.velocity = parent.velocity;
        }
        state.launch_velocity = launch_velocities[index];
        if(is_shattered)
        {
            state.launch_velocity += get_spread_velocity(runtime, island, state.rotation);
        }
        state.is_small = runtime.get_island_volume(index) < comp.get_small_debris_volume();

        destructible_frame frame;
        frame.position = state.position;
        frame.rotation = state.rotation;
        frame.scale = runtime.scale;
        destructible_break record;
        record.position = frame.to_world(island.center_of_mass);
        record.velocity = state.velocity + state.launch_velocity;
        record.mass = runtime.get_island_mass(index);
        record.volume = runtime.get_island_volume(index);
        record.piece_count = std::uint32_t(island.pieces.size());
        runtime.breaks.push_back(record);
    }
    ++runtime.version;
}

/// Splits what lost its hold into islands of their own, thrown by @p pushes and, for a shatter, pushed apart. The
/// bodies that pushed parts off a held island go into @p carried.
void split_islands(const destructible_component& comp,
                   destructible_runtime& runtime,
                   const std::vector<island_push>& pushes,
                   bool is_shattered,
                   std::vector<carried_pusher>& carried)
{
    runtime.needs_load_check = true;
    const auto new_islands = runtime.graph.split(*runtime.asset);
    if(!new_islands.empty())
    {
        start_new_islands(comp, runtime, new_islands, pushes, is_shattered, carried);
    }
}

/// Newtons of weight of every piece of the object, into @p weights.
void get_piece_weights(const destructible_runtime& runtime, float gravity, std::vector<float>& weights)
{
    const auto& pieces = runtime.asset->pieces;
    weights.resize(pieces.size());
    for(std::size_t i = 0; i < pieces.size(); ++i)
    {
        weights[i] = runtime.density * pieces[i].volume * gravity;
    }
}

/// Breaks the bonds of the held part that carry more weight than the material's Load Strength allows, one round a
/// step, so an overloaded structure comes down in a cascade rather than at once.
void carry_load(const destructible_component& comp, destructible_runtime& runtime, float gravity)
{
    if(!runtime.needs_load_check)
    {
        return;
    }
    runtime.needs_load_check = false;
    const float strength = get_material_values(comp).load_strength;
    if(strength <= 0.0f)
    {
        return;
    }
    APP_SCOPE_PERF("Physics/Destruction/Load");
    thread_local std::vector<float> weights;
    get_piece_weights(runtime, gravity, weights);
    const auto overloaded =
        runtime.graph.find_overloaded_bonds(*runtime.asset, weights, math::abs(runtime.scale), strength);
    if(runtime.graph.break_bonds(*runtime.asset, overloaded))
    {
        // A load pushes nothing, so nothing moves on.
        std::vector<carried_pusher> carried;
        split_islands(comp, runtime, {}, false, carried);
    }
}

/// An island starts shrinking away: its body goes.
void start_clearing(destructible_runtime& runtime, std::uint32_t index)
{
    if(runtime.is_clearing(index))
    {
        return;
    }
    runtime.graph.remove_island(index);
    ++runtime.version;
}

/// Ages the broken-off parts of an object by a step; those that rested or lived long enough start clearing.
void age_debris(destructible_component& comp, destructible_runtime& runtime, float step_seconds)
{
    const float delay = comp.get_debris_delay();
    const float lifetime = comp.get_debris_lifetime();
    for(std::uint32_t i = 0; i < runtime.islands.size(); ++i)
    {
        if(!runtime.is_debris(i))
        {
            continue;
        }
        auto& state = runtime.islands[i];
        state.age += step_seconds;
        state.rest_time = state.asleep ? state.rest_time + step_seconds : 0.0f;
        const bool has_rested = delay > 0.0f && state.rest_time >= delay;
        const bool is_expired = lifetime > 0.0f && state.age >= lifetime;
        if(has_rested || is_expired)
        {
            start_clearing(runtime, i);
        }
    }
}

/// Adds the broken-off parts of an object to @p bodies: those that hold bodies and those that get them when the
/// object's bodies are next built.
void collect_debris(destructible_component& comp, const destructible_runtime& runtime, std::vector<debris_body>& bodies)
{
    for(std::uint32_t i = 0; i < runtime.islands.size(); ++i)
    {
        if(runtime.is_debris(i))
        {
            bodies.push_back({runtime.islands[i].age, runtime.get_island_volume(i), &comp, i});
        }
    }
}

/// Clears the oldest broken-off parts of every object past the project's budget of debris bodies, and of parts as old,
/// the smallest. Kept before bodies are built, so a part that broke off and does not fit clears before it gets one.
void keep_debris_budget(rtti::context& ctx, entt::registry& registry)
{
    thread_local std::vector<debris_body> bodies;
    bodies.clear();
    registry.view<destructible_component, active_component>().each(
        [&](auto /*entity*/, destructible_component& comp, active_component& /*active*/)
        {
            if(const auto& runtime = comp.get_runtime())
            {
                collect_debris(comp, *runtime, bodies);
            }
        });
    const int budget = ctx.has<settings>() ? ctx.get<settings>().physics.max_debris_bodies : settings::physics_settings{}.max_debris_bodies;
    const auto limit = static_cast<std::size_t>(std::max(budget, 0));
    if(bodies.size() <= limit)
    {
        return;
    }
    // Only which parts go matters, not their order among themselves.
    const auto excess = bodies.size() - limit;
    std::nth_element(bodies.begin(),
                     bodies.begin() + std::ptrdiff_t(excess - 1),
                     bodies.end(),
                     [](const debris_body& a, const debris_body& b)
                     {
                         return a.age != b.age ? a.age > b.age : a.volume < b.volume;
                     });
    for(std::size_t i = 0; i < excess; ++i)
    {
        if(const auto& runtime = bodies[i].comp->get_runtime())
        {
            start_clearing(*runtime, bodies[i].island);
        }
    }
}

/// Applies an object's queued damage and shatter, and @p extra when given, after the queued damage; returns whether
/// bonds broke. The bodies whose pushes broke parts off a held part go into @p carried.
auto take_damage(rtti::context& ctx,
                 destructible_component& comp,
                 const std::shared_ptr<destructible>& asset,
                 std::vector<carried_pusher>& carried,
                 const destructible_damage_request* extra = nullptr) -> bool
{
    const bool is_shattered = comp.take_shatter_request();
    thread_local std::vector<destructible_damage_request> requests;
    comp.take_damage_requests(requests);
    if(extra != nullptr)
    {
        requests.push_back(*extra);
    }
    if(!is_shattered && requests.empty())
    {
        return false;
    }
    APP_SCOPE_PERF("Physics/Destruction/Damage");
    auto* runtime = ensure_runtime(ctx, comp, asset);
    destructible_frame object;
    if(runtime == nullptr || !get_held_frame(comp.get_owner(), object))
    {
        return false;
    }
    bool is_broken = false;
    if(is_shattered)
    {
        is_broken = runtime->graph.break_all();
    }
    // What the damage that breaks bonds pushes.
    thread_local std::vector<island_push> pushes;
    pushes.clear();
    for(auto& request : requests)
    {
        // Damage that reaches no distance, or a hit on a shape of several pieces, lands on the piece nearest its point.
        if(request.piece >= asset->pieces.size() && (!(request.radius > 0.0f) || request.is_on_object))
        {
            request.piece = find_nearest_piece(*runtime, object, request.point);
        }
        const auto island = get_request_island(*runtime, request);
        if(apply_request(*runtime, request, island, object))
        {
            is_broken = true;
            if(request.push != math::vec3(0.0f) || request.per_area)
            {
                pushes.push_back(make_push(*runtime, request, island, object));
            }
        }
    }
    if(is_broken)
    {
        split_islands(comp, *runtime, pushes, is_shattered, carried);
    }
    return is_broken;
}

/// Where island @p index is shown between the last two steps. A pose that did not change is taken as it is: mixing a
/// pose with itself is not exact, and a resting part would be drawn again every frame.
void get_shown_pose(const destructible_component& comp,
                    const destructible_runtime& runtime,
                    std::uint32_t index,
                    float step_fraction,
                    math::vec3& position,
                    math::quat& rotation)
{
    const auto& state = runtime.islands[index];
    position = state.position;
    rotation = state.rotation;
    if(!comp.get_interpolate() || runtime.is_clearing(index))
    {
        return;
    }
    if(state.previous_position != state.position)
    {
        position = math::mix(state.previous_position, state.position, step_fraction);
    }
    if(state.previous_rotation != state.rotation)
    {
        rotation = math::slerp(state.previous_rotation, state.rotation, step_fraction);
    }
}

/// The entity of an object that falls as one body shows where its main island is.
void follow_main_island(destructible_component& comp, destructible_runtime& runtime, float step_fraction)
{
    const auto& islands = runtime.graph.get_islands();
    if(islands.empty() || islands.front().anchored || runtime.islands.empty() || !runtime.islands.front().has_body)
    {
        return;
    }
    auto* transform = comp.get_owner().try_get<transform_component>();
    if(transform == nullptr)
    {
        return;
    }
    math::vec3 position;
    math::quat rotation;
    get_shown_pose(comp, runtime, 0, step_fraction, position, rotation);
    // A body at rest was placed already: the entity keeps its transform, so nothing that reads it sees a change.
    if(is_same_destructible_pose(position, rotation, runtime.shown_position, runtime.shown_rotation))
    {
        return;
    }
    transform->set_position_and_rotation_global(position, rotation, 0.0f);
    runtime.shown_position = transform->get_position_global();
    runtime.shown_rotation = transform->get_rotation_global();
}

/// The mesh asset the pieces of @p asset are drawn with, made once per loaded asset.
auto find_pieces_mesh(rtti::context& ctx, entt::registry& registry, const std::shared_ptr<destructible>& asset)
    -> asset_handle<mesh>
{
    auto& state = get_scene_state(registry);
    for(const auto& entry : state.meshes)
    {
        if(entry.asset.lock() == asset)
        {
            return entry.handle;
        }
    }
    if(!asset->pieces_mesh || !ctx.has<asset_manager>())
    {
        return {};
    }
    const auto key = fmt::format("runtime:/destructibles/{}.emesh", next_pieces_mesh_id++);
    auto handle = ctx.get_cached<asset_manager>().get_asset_from_instance<mesh>(key, asset->pieces_mesh);
    state.meshes.push_back({asset, handle});
    return handle;
}

/// Draws @p model_comp as the pieces of @p asset: the model's materials, then the material of the faces the cut opened.
auto draw_as_pieces(rtti::context& ctx,
                    entt::registry& registry,
                    model_component& model_comp,
                    const std::shared_ptr<destructible>& asset) -> bool
{
    auto pieces_mesh = find_pieces_mesh(ctx, registry, asset);
    if(!pieces_mesh)
    {
        return false;
    }
    model drawn = model_comp.get_model();
    drawn.set_lods({pieces_mesh});
    const auto& slots = model_comp.get_model().get_shared_materials();
    auto interior = asset->recipe.interior_material;
    if(!interior && !slots.empty())
    {
        interior = slots.front();
    }
    drawn.set_shared_material(interior, asset->interior_slot);
    model_comp.set_pose_override(drawn);
    return true;
}

/// How each island of @p runtime is drawn this frame: where it is shown, at the object's scale, and how large its pieces
/// are. An island cleared away is drawn at size 0.
void make_drawn_islands(const destructible_component& comp,
                        const destructible_runtime& runtime,
                        const destructible_frame& object,
                        float step_fraction,
                        std::vector<destructible_drawn_island>& drawn)
{
    const auto& islands = runtime.graph.get_islands();
    const math::mat4 scale = math::scale(math::mat4(1.0f), runtime.scale);
    drawn.assign(islands.size(), {});
    for(std::uint32_t i = 0; i < islands.size(); ++i)
    {
        auto& item = drawn[i];
        item.size = i < runtime.islands.size() ? runtime.islands[i].size : 1.0f;
        if(item.size <= 0.0f)
        {
            item.size = 0.0f;
            continue;
        }
        math::vec3 position = object.position;
        math::quat rotation = object.rotation;
        if(!islands[i].anchored && i < runtime.islands.size())
        {
            get_shown_pose(comp, runtime, i, step_fraction, position, rotation);
        }
        item.frame = math::translate(math::mat4(1.0f), position) * math::mat4_cast(rotation) * scale;
    }
}

/// The world matrix of every piece: its island's drawn frame, the piece shrunk about its center to the island's size.
/// A piece of an island drawn at size 0 is scaled to nothing.
void make_piece_bones(const destructible_runtime& runtime,
                      const std::vector<destructible_drawn_island>& drawn,
                      std::vector<math::mat4>& bones)
{
    const auto& asset = *runtime.asset;
    bones.resize(asset.pieces.size());
    for(std::uint32_t p = 0; p < asset.pieces.size(); ++p)
    {
        const std::uint32_t island = runtime.get_island_of(p);
        if(island >= drawn.size() || drawn[island].size <= 0.0f)
        {
            bones[p] = math::mat4(0.0f);
            continue;
        }
        const auto& item = drawn[island];
        if(item.size >= 1.0f)
        {
            bones[p] = item.frame;
            continue;
        }
        const math::vec3 center = asset.pieces[p].center_of_mass;
        bones[p] = item.frame * math::translate(math::mat4(1.0f), center) *
                   math::scale(math::mat4(1.0f), math::vec3(item.size)) * math::translate(math::mat4(1.0f), -center);
    }
}

/// The island holding every piece of GI part @p i of @p runtime's asset, UINT32_MAX when they are apart. @p islands
/// holds the answers of the parts after it, its halves among them.
auto find_gi_part_island(const destructible_runtime& runtime, const std::vector<std::uint32_t>& islands, std::size_t i)
    -> std::uint32_t
{
    const auto& asset = *runtime.asset;
    const auto& part = asset.gi_parts[i];
    if(part.first_child != UINT32_MAX)
    {
        const std::uint32_t lower = islands[part.first_child];
        return lower == islands[part.first_child + 1] ? lower : UINT32_MAX;
    }
    const std::uint32_t island = runtime.get_island_of(asset.gi_part_pieces[part.first]);
    for(std::uint32_t k = part.first + 1; k < part.first + part.count; ++k)
    {
        if(runtime.get_island_of(asset.gi_part_pieces[k]) != island)
        {
            return UINT32_MAX;
        }
    }
    return island;
}

/**
 * @brief The largest GI parts that stand whole, each at its island's drawn frame: a part whose pieces are apart gives
 * its halves in its place, and a part that is not split and lost a piece, or is being cleared away, keeps no surface
 * for GI. The GI mesh is at the cut scale, which the frame's scale replaces.
 */
void make_gi_parts(const destructible_runtime& runtime,
                   const std::vector<destructible_drawn_island>& drawn,
                   std::vector<pose_override_gi::part>& parts)
{
    const auto& asset = *runtime.asset;
    const std::size_t count = asset.gi_parts.size();
    // A part's halves come after it: going backwards finds their islands first, going forwards a part before them.
    thread_local std::vector<std::uint32_t> islands;
    islands.assign(count, UINT32_MAX);
    for(std::size_t i = count; i-- > 0;)
    {
        islands[i] = find_gi_part_island(runtime, islands, i);
    }
    // The chunks' parts are wanted, and the halves of a wanted part that does not stand whole.
    thread_local std::vector<bool> wanted;
    wanted.assign(count, false);
    std::fill_n(wanted.begin(), std::min(asset.chunks.size(), count), true);
    const math::mat4 unstretch = math::scale(math::mat4(1.0f), 1.0f / asset.recipe.get_cut_scale());
    parts.clear();
    for(std::uint32_t i = 0; i < count; ++i)
    {
        const std::uint32_t island = islands[i];
        if(!wanted[i])
        {
            continue;
        }
        if(island < drawn.size())
        {
            if(drawn[island].size >= 1.0f)
            {
                parts.push_back({i, drawn[island].frame * unstretch});
            }
            continue;
        }
        if(const auto child = asset.gi_parts[i].first_child; child != UINT32_MAX)
        {
            wanted[child] = true;
            wanted[child + 1] = true;
        }
    }
}

/// Shrinks the parts being cleared by a frame.
void shrink_cleared_islands(const destructible_component& comp, destructible_runtime& runtime, float frame_seconds)
{
    const float shrink_time = comp.get_debris_shrink_time();
    for(std::uint32_t i = 0; i < runtime.islands.size(); ++i)
    {
        auto& state = runtime.islands[i];
        if(!runtime.is_clearing(i) || state.size <= 0.0f)
        {
            continue;
        }
        state.size = shrink_time > 0.0f ? std::max(state.size - frame_seconds / shrink_time, 0.0f) : 0.0f;
    }
}

/// Draws an object that broke as its pieces, each where its island is shown. While every island shows as it was last
/// drawn (the object at rest), the pieces keep their places and the model sees no change.
void show_pieces(rtti::context& ctx,
                 entt::registry& registry,
                 destructible_component& comp,
                 destructible_runtime& runtime,
                 float step_fraction)
{
    auto owner = comp.get_owner();
    auto* model_comp = owner.try_get<model_component>();
    destructible_frame object;
    if(model_comp == nullptr || !destruction::get_object_frame(owner, object))
    {
        return;
    }
    const bool is_broken = runtime.graph.get_islands().size() > 1;
    if(!is_broken)
    {
        return;
    }
    if(!runtime.is_drawn_broken || !model_comp->has_pose_override())
    {
        runtime.is_drawn_broken = draw_as_pieces(ctx, registry, *model_comp, runtime.asset);
        if(!runtime.is_drawn_broken)
        {
            return;
        }
        // The model draws the pieces anew: none is placed yet.
        runtime.drawn_islands.clear();
    }
    thread_local std::vector<destructible_drawn_island> drawn;
    make_drawn_islands(comp, runtime, object, step_fraction, drawn);
    if(runtime.drawn_version == runtime.version && drawn == runtime.drawn_islands)
    {
        return;
    }
    APP_SCOPE_PERF("Physics/Destruction/Piece Bones");
    thread_local std::vector<math::mat4> bones;
    make_piece_bones(runtime, drawn, bones);
    model_comp->set_pose_override_bones(bones);
    if(const auto& asset = *runtime.asset; asset.gi_mesh)
    {
        thread_local std::vector<pose_override_gi::part> gi_parts;
        make_gi_parts(runtime, drawn, gi_parts);
        model_comp->set_pose_override_gi(asset.gi_mesh, asset.gi_mesh_uid, gi_parts);
    }
    runtime.drawn_islands = drawn;
    runtime.drawn_version = runtime.version;
}

/// What an object's breaks tell: taken from the object before any script runs, so a script that destroys it or changes
/// it while the breaks are raised changes none of them.
struct pending_breaks
{
    entt::handle owner;
    std::vector<destructible_break> records;
    asset_handle<prefab> effect;
    float effect_lifetime{0.0f};
    float min_mass{0.0f};
};

/// Places @p breaks' effect where a part broke off, at the part's size.
void place_break_effect(entt::registry& registry, const pending_breaks& breaks, const destructible_break& record)
{
    const auto& effect = breaks.effect;
    if(!effect)
    {
        return;
    }
    const auto place = [&](entt::handle root)
    {
        auto& transform = root.get<transform_component>();
        transform.set_position_global(record.position);
        const float size = std::clamp(std::cbrt(std::max(record.volume, 0.0f)), 0.05f, 20.0f);
        transform.set_scale_global(math::vec3(size));
    };
    const auto instance = scene::instantiate_placed(registry, effect, place);
    if(instance && breaks.effect_lifetime > 0.0f)
    {
        get_scene_state(registry).effects.push_back({instance, breaks.effect_lifetime});
    }
}

/// Takes the parts that broke off @p comp since the last frame, with what raising them needs, into @p out.
void take_breaks(destructible_component& comp, destructible_runtime& runtime, std::vector<pending_breaks>& out)
{
    if(runtime.breaks.empty())
    {
        return;
    }
    auto& breaks = out.emplace_back();
    breaks.owner = comp.get_owner();
    breaks.records = std::exchange(runtime.breaks, {});
    breaks.effect = comp.get_break_effect();
    breaks.effect_lifetime = comp.get_break_effect_lifetime();
    breaks.min_mass = comp.get_break_event_min_mass();
}

/// Places the break effects of @p pending and tells the scripts on each object about its breaks. Runs outside every
/// view of the registry: a script may destroy the object, or make and remove destructibles.
void raise_breaks(rtti::context& ctx, entt::registry& registry, const std::vector<pending_breaks>& pending)
{
    auto* scripts = ctx.has<script_system>() ? &ctx.get_cached<script_system>() : nullptr;
    for(const auto& breaks : pending)
    {
        for(const auto& record : breaks.records)
        {
            if(record.mass < breaks.min_mass)
            {
                continue;
            }
            place_break_effect(registry, breaks, record);
            if(scripts != nullptr && breaks.owner.valid())
            {
                scripts->on_destructible_break(breaks.owner, record);
            }
        }
    }
}

/// Removes the break effects whose time ran out.
void age_break_effects(entt::registry& registry, float frame_seconds)
{
    auto* state = registry.ctx().find<scene_state>();
    if(state == nullptr || state->effects.empty())
    {
        return;
    }
    auto& effects = state->effects;
    for(auto& entry : effects)
    {
        entry.time_left -= frame_seconds;
        if(entry.time_left <= 0.0f && entry.entity.valid())
        {
            scene::destroy_entity(entry.entity);
        }
    }
    effects.erase(std::remove_if(effects.begin(),
                                 effects.end(),
                                 [](const break_effect_entry& entry)
                                 {
                                     return entry.time_left <= 0.0f || !entry.entity.valid();
                                 }),
                  effects.end());
}

/// Whether an explosion at @p center reaching @p reach meters touches the object's bounds.
auto is_reached(const destructible& asset, const destructible_frame& frame, const math::vec3& center, float reach) -> bool
{
    const math::vec3 local = frame.to_local(center);
    const math::vec3 nearest = math::clamp(local, asset.bounds_min, asset.bounds_max);
    return math::length(frame.to_world(nearest) - center) <= reach;
}

/// The layers an entity's bodies are on.
auto get_entity_layers(entt::handle entity) -> int
{
    const auto* layers = entity.try_get<layer_component>();
    return layers != nullptr ? layers->layers.mask : int(layer_reserved::default_layer);
}
/// Sets the bodies in @p carried moving on with the parts they broke off.
void carry_on(physics_backend& backend, const std::vector<carried_pusher>& carried)
{
    for(const auto& pusher : carried)
    {
        backend.carry_on_pusher(pusher.body, pusher.direction, pusher.speed);
    }
}

} // namespace destruction_system_detail

namespace destruction
{
auto get_object_frame(entt::handle owner, destructible_frame& frame) -> bool
{
    const auto* transform = owner ? owner.try_get<transform_component>() : nullptr;
    if(transform == nullptr)
    {
        return false;
    }
    const auto& global = transform->get_transform_global();
    frame.position = global.get_position();
    frame.rotation = math::normalize(global.get_rotation());
    frame.scale = get_destructible_scale(global.get_scale());
    return true;
}

void begin_step(rtti::context& ctx, entt::registry& registry, const physics_backend& backend)
{
    using namespace destruction_system_detail;
    if(!backend.breaks_destructibles())
    {
        return;
    }
    registry.view<destructible_component, active_component>().each(
        [&](auto /*entity*/, destructible_component& comp, active_component& /*active*/)
        {
            if(comp.take_repair_request() && comp.get_runtime())
            {
                comp.set_runtime(nullptr);
                comp.set_settings_dirty(true);
                if(auto* model_comp = comp.get_owner().try_get<model_component>())
                {
                    model_comp->clear_pose_override();
                }
            }
            if(comp.get_anchors() != destructible_anchors::none)
            {
                return;
            }
            // Nothing holds the object: it is one dynamic body from the first step.
            if(auto asset = comp.get_loaded_asset())
            {
                ensure_runtime(ctx, comp, asset);
            }
        });
}

void end_step(rtti::context& ctx, entt::registry& registry, physics_backend& backend, float step_seconds)
{
    using namespace destruction_system_detail;
    APP_SCOPE_PERF("Physics/Destruction/Step");
    if(!backend.breaks_destructibles())
    {
        return;
    }
    thread_local std::vector<destructible_component*> changed;
    thread_local std::vector<carried_pusher> carried;
    changed.clear();
    carried.clear();
    const float gravity = math::length(backend.get_gravity());
    registry.view<destructible_component, active_component>().each(
        [&](auto /*entity*/, destructible_component& comp, active_component& /*active*/)
        {
            // A whole object nothing damaged costs nothing here.
            if(!comp.get_runtime() && !comp.has_damage_requests() && !comp.is_shatter_requested())
            {
                return;
            }
            auto asset = comp.get_loaded_asset();
            if(!asset)
            {
                comp.drop_damage_requests();
                return;
            }
            take_damage(ctx, comp, asset, carried);
            const auto& runtime = comp.get_runtime();
            if(!runtime)
            {
                return;
            }
            carry_load(comp, *runtime, gravity);
            age_debris(comp, *runtime, step_seconds);
            changed.push_back(&comp);
        });
    keep_debris_budget(ctx, registry);
    for(auto* comp : changed)
    {
        const auto& runtime = comp->get_runtime();
        if(runtime && runtime->version != runtime->built_version)
        {
            backend.sync_destructible(comp->get_owner());
        }
    }
    carry_on(backend, carried);
}

void show(rtti::context& ctx, entt::registry& registry, float step_fraction, float frame_seconds)
{
    using namespace destruction_system_detail;
    APP_SCOPE_PERF("Physics/Destruction/Show");
    std::vector<pending_breaks> pending;
    registry.view<destructible_component, active_component>().each(
        [&](auto /*entity*/, destructible_component& comp, active_component& /*active*/)
        {
            const auto& runtime = comp.get_runtime();
            if(!runtime)
            {
                // Made whole (deactivated, or a new asset): the model is drawn again.
                if(auto* model_comp = comp.get_owner().try_get<model_component>(); model_comp && model_comp->has_pose_override())
                {
                    model_comp->clear_pose_override();
                }
                return;
            }
            follow_main_island(comp, *runtime, step_fraction);
            shrink_cleared_islands(comp, *runtime, frame_seconds);
            show_pieces(ctx, registry, comp, *runtime, step_fraction);
            take_breaks(comp, *runtime, pending);
        });
    raise_breaks(ctx, registry, pending);
    age_break_effects(registry, frame_seconds);
}

void explode(rtti::context& ctx,
             entt::registry& registry,
             physics_backend& backend,
             const math::vec3& center,
             float radius,
             float falloff,
             float impulse_per_area,
             int layer_mask)
{
    using namespace destruction_system_detail;
    APP_SCOPE_PERF("Physics/Destruction/Explode");
    const float full_reach = std::max(radius, 0.0f);
    const float reach = full_reach + std::max(falloff, 0.0f);
    const bool is_finite = std::isfinite(center.x) && std::isfinite(center.y) && std::isfinite(center.z) &&
                           std::isfinite(impulse_per_area) && std::isfinite(reach);
    if(!backend.breaks_destructibles() || !is_finite || !(impulse_per_area > 0.0f) || !(reach > 0.0f))
    {
        return;
    }
    // Applied at once, past the queue: a blast is never refused or traded for damage waiting there.
    destructible_damage_request blast;
    blast.point = center;
    blast.amount = impulse_per_area;
    blast.radius = reach;
    blast.full_radius = full_reach;
    blast.per_area = true;
    std::vector<destructible_component*> reached;
    std::vector<carried_pusher> carried;
    registry.view<destructible_component, active_component>().each(
        [&](auto /*entity*/, destructible_component& comp, active_component& /*active*/)
        {
            destructible_frame frame;
            auto asset = comp.get_loaded_asset();
            if(!asset || (get_entity_layers(comp.get_owner()) & layer_mask) == 0 ||
               !get_held_frame(comp.get_owner(), frame))
            {
                return;
            }
            // A broken object's parts lie anywhere: the damage itself finds those within reach.
            const auto& runtime = comp.get_runtime();
            const bool is_broken = runtime && runtime->graph.get_islands().size() > 1;
            if(!is_broken && !is_reached(*asset, frame, center, reach))
            {
                return;
            }
            if(take_damage(ctx, comp, asset, carried, &blast))
            {
                reached.push_back(&comp);
            }
        });
    // The parts fly from the blast as they break off, so those the budget keeps get their bodies now.
    if(!reached.empty())
    {
        keep_debris_budget(ctx, registry);
    }
    for(auto* comp : reached)
    {
        backend.sync_destructible(comp->get_owner());
    }
    carry_on(backend, carried);
}

void end_play(rtti::context& ctx, entt::registry& registry)
{
    using namespace destruction_system_detail;
    registry.view<destructible_component>().each(
        [&](auto /*entity*/, destructible_component& comp)
        {
            if(auto* model_comp = comp.get_owner().try_get<model_component>())
            {
                model_comp->clear_pose_override();
            }
        });
    auto* state = registry.ctx().find<scene_state>();
    if(state == nullptr)
    {
        return;
    }
    if(ctx.has<asset_manager>())
    {
        auto& am = ctx.get_cached<asset_manager>();
        for(const auto& entry : state->meshes)
        {
            am.unload_asset<mesh>(entry.handle.id());
        }
    }
    registry.ctx().erase<scene_state>();
}

auto show_exploded(rtti::context& ctx, entt::handle entity, float spread) -> bool
{
    using namespace destruction_system_detail;
    auto* comp = entity ? entity.try_get<destructible_component>() : nullptr;
    auto* model_comp = entity ? entity.try_get<model_component>() : nullptr;
    if(comp == nullptr || model_comp == nullptr || comp->get_runtime())
    {
        return false;
    }
    const auto asset = comp->get_loaded_asset();
    const bool wants_pieces = spread > 0.0f && std::isfinite(spread) && asset && asset->has_pieces();
    if(!wants_pieces)
    {
        model_comp->clear_pose_override();
        return false;
    }
    destructible_frame object;
    if(!get_object_frame(entity, object) || (!model_comp->has_pose_override() &&
                                             !draw_as_pieces(ctx, *entity.registry(), *model_comp, asset)))
    {
        return false;
    }
    const auto& pieces = asset->pieces;
    const math::vec3 middle = (asset->bounds_min + asset->bounds_max) * 0.5f;
    const math::mat4 frame = math::translate(math::mat4(1.0f), object.position) * math::mat4_cast(object.rotation) *
                             math::scale(math::mat4(1.0f), object.scale);
    thread_local std::vector<math::mat4> bones;
    bones.resize(pieces.size());
    for(std::size_t p = 0; p < pieces.size(); ++p)
    {
        bones[p] = frame * math::translate(math::mat4(1.0f), (pieces[p].center_of_mass - middle) * spread);
    }
    model_comp->set_pose_override_bones(bones);
    return true;
}

} // namespace destruction
} // namespace unravel
