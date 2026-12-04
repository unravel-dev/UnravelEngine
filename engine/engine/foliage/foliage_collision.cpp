#include "foliage_collision.h"

#include <engine/ecs/components/basic_component.h>
#include <engine/ecs/components/layer_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/scene.h>
#include <engine/foliage/ecs/components/foliage_component.h>
#include <engine/foliage/foliage_cull_constants.h>
#include <engine/foliage/foliage_query.h>
#include <engine/foliage/foliage_store.h>
#include <engine/physics/ecs/components/character_controller_component.h>
#include <engine/physics/ecs/components/physics_component.h>
#include <engine/physics/ecs/components/ragdoll_component.h>
#include <engine/rendering/mesh.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace unravel
{

namespace
{
/// The reach of a mesh shape of a body whose mesh is not loaded, in metres.
constexpr float FOLIAGE_COLLISION_UNKNOWN_REACH = 2.0f;
/// The least scale a component's world gives its plants along an axis for them to collide: a flattened one has no
/// plants to stand in the way.
constexpr float FOLIAGE_COLLISION_MIN_WORLD_SCALE = 1.0e-4f;

/// A cell of a store a body's sphere meets: the cell's index and the body's.
using collision_candidate = std::pair<uint32_t, uint32_t>;

/// How far @p box reaches from the origin of its space.
auto get_collision_box_reach(const math::bbox& box) -> float
{
    return math::length(math::max(math::abs(box.min), math::abs(box.max)));
}

/// How far @p compound reaches from its body's origin, unscaled.
auto get_collision_shape_reach(const physics_compound_shape& compound) -> float
{
    if(const auto* box = hpp::get_if<physics_box_shape>(&compound.shape))
    {
        return math::length(box->center) + math::length(box->extends);
    }
    if(const auto* sphere = hpp::get_if<physics_sphere_shape>(&compound.shape))
    {
        return math::length(sphere->center) + sphere->radius;
    }
    if(const auto* capsule = hpp::get_if<physics_capsule_shape>(&compound.shape))
    {
        return math::length(capsule->center) + capsule->radius + capsule->length * 0.5f;
    }
    if(const auto* cylinder = hpp::get_if<physics_cylinder_shape>(&compound.shape))
    {
        return math::length(cylinder->center) + cylinder->radius + cylinder->length * 0.5f;
    }
    if(const auto* mesh_shape = hpp::get_if<physics_mesh_shape>(&compound.shape))
    {
        const auto mesh_ptr = mesh_shape->mesh_asset.try_get();
        const bool has_bounds = mesh_ptr && mesh_ptr->get_bounds().is_populated();
        return math::length(mesh_shape->center) + (has_bounds ? get_collision_box_reach(mesh_ptr->get_bounds()) : FOLIAGE_COLLISION_UNKNOWN_REACH);
    }
    return FOLIAGE_COLLISION_UNKNOWN_REACH;
}

/// The largest of the absolute parts of @p scale.
auto get_collision_max_scale(const math::vec3& scale) -> float
{
    return std::max({std::abs(scale.x), std::abs(scale.y), std::abs(scale.z)});
}

/// How far a body moving at @p velocity goes in @p lead seconds, finite.
auto get_collision_lead(const math::vec3& velocity, float lead) -> float
{
    const float distance = math::length(velocity) * lead;
    return std::isfinite(distance) ? distance : 0.0f;
}

/// The seconds a body is led by in a frame of @p delta seconds of game time.
auto get_collision_lead_seconds(float delta) -> float
{
    const float lead = std::isfinite(delta) ? delta * FOLIAGE_COLLISION_LEAD_FRAMES : 0.0f;
    return std::clamp(lead, FOLIAGE_COLLISION_MIN_LEAD_SECONDS, FOLIAGE_COLLISION_MAX_LEAD_SECONDS);
}

/// Calls @p visit(entity, body, transform) for each dynamic body of @p registry that is not a sensor, and each
/// kinematic one too with @p with_kinematic. A sleeping body counts: the plant under it, released, would let it fall
/// once something wakes it.
template<typename Visit>
void visit_collision_moving_bodies(entt::registry& registry, bool with_kinematic, Visit&& visit)
{
    for(const auto entity : registry.view<physics_component, transform_component, active_component>())
    {
        const auto& body = registry.get<physics_component>(entity);
        const auto type = body.get_body_type();
        const bool moves = type == rigidbody_type::dynamic || (with_kinematic && type == rigidbody_type::kinematic);
        if(!moves || body.is_sensor())
        {
            continue;
        }
        visit(entity, body, registry.get<transform_component>(entity));
    }
}

/// Calls @p visit(entity, index, shape, world, velocity) for each simulating body of the ragdolls of @p registry, where
/// the physics left it. The bodies that follow the animation are kinematic and pass through static colliders.
template<typename Visit>
void visit_collision_ragdoll_bodies(entt::registry& registry, Visit&& visit)
{
    for(const auto entity : registry.view<ragdoll_component, active_component>())
    {
        const auto& ragdoll = registry.get<ragdoll_component>(entity);
        const auto& runtime = ragdoll.get_runtime().bodies;
        const auto& definitions = ragdoll.get_bodies();
        for(size_t index = 0; index < std::min(runtime.size(), definitions.size()); ++index)
        {
            const auto& body = runtime[index];
            if(body.simulated && body.has_physics_pose)
            {
                visit(entity, index, definitions[index].shape, body.world, body.linear_velocity);
            }
        }
    }
}

/// How far the shapes of @p body reach from its origin at the scale of @p transform.
auto get_collision_body_reach(const physics_component& body, const transform_component& transform) -> float
{
    float reach = 0.0f;
    for(const auto& shape : body.get_shapes())
    {
        reach = std::max(reach, get_collision_shape_reach(shape));
    }
    return body.is_autoscaled() ? reach * get_collision_max_scale(transform.get_scale_global()) : reach;
}

/// The bodies of @p registry plants collide with into @p bodies: dynamic bodies, characters and the simulating bodies
/// of ragdolls, each reaching as far as its shape and the way it moves in @p lead seconds.
void gather_collision_bodies(entt::registry& registry, float lead, std::vector<foliage_collision_body>& bodies)
{
    bodies.clear();
    const auto add_led = [&](const math::vec3& position, float reach, const math::vec3& velocity)
    {
        bodies.push_back({position, reach + get_collision_lead(velocity, lead)});
    };
    visit_collision_moving_bodies(
        registry,
        false,
        [&](entt::entity /*entity*/, const physics_component& body, const transform_component& transform)
        {
            add_led(transform.get_position_global(), get_collision_body_reach(body, transform), body.get_velocity());
        });
    for(const auto entity : registry.view<character_controller_component, active_component>())
    {
        const auto& character = registry.get<character_controller_component>(entity);
        const float reach =
            math::length(character.get_center()) + character.get_height() * 0.5f + character.get_radius();
        add_led(character.get_position(), reach, character.get_velocity());
    }
    visit_collision_ragdoll_bodies(registry,
                                   [&](entt::entity /*entity*/,
                                       size_t /*index*/,
                                       const physics_compound_shape& shape,
                                       const math::transform& world,
                                       const math::vec3& velocity)
                                   {
                                       const float reach = get_collision_shape_reach(shape) *
                                                           get_collision_max_scale(world.get_scale());
                                       add_led(world.get_position(), reach, velocity);
                                   });
}

/// The box that holds @p compound in its body's space, unscaled.
auto get_interaction_shape_bounds(const physics_compound_shape& compound) -> math::bbox
{
    math::bbox bounds;
    // A box about @p centre with half sizes @p half, turned by @p rotation (degrees).
    const auto add_turned = [&](const math::vec3& centre, const math::vec3& rotation, const math::vec3& half)
    {
        const math::quat turn = make_shape_rotation(rotation);
        for(int corner = 0; corner < 8; ++corner)
        {
            const math::vec3 side((corner & 1) != 0 ? 1.0f : -1.0f,
                                  (corner & 2) != 0 ? 1.0f : -1.0f,
                                  (corner & 4) != 0 ? 1.0f : -1.0f);
            bounds.add_point(centre + turn * (half * side));
        }
    };
    if(const auto* box = hpp::get_if<physics_box_shape>(&compound.shape))
    {
        add_turned(box->center, box->rotation, 0.5f * box->extends);
    }
    else if(const auto* sphere = hpp::get_if<physics_sphere_shape>(&compound.shape))
    {
        add_turned(sphere->center, math::vec3(0.0f), math::vec3(sphere->radius));
    }
    else if(const auto* capsule = hpp::get_if<physics_capsule_shape>(&compound.shape))
    {
        add_turned(capsule->center,
                   capsule->rotation,
                   math::vec3(capsule->radius, capsule->radius + capsule->length * 0.5f, capsule->radius));
    }
    else if(const auto* cylinder = hpp::get_if<physics_cylinder_shape>(&compound.shape))
    {
        add_turned(cylinder->center,
                   cylinder->rotation,
                   math::vec3(cylinder->radius, cylinder->length * 0.5f, cylinder->radius));
    }
    else if(const auto* mesh_shape = hpp::get_if<physics_mesh_shape>(&compound.shape))
    {
        const auto mesh_ptr = mesh_shape->mesh_asset.try_get();
        const bool has_bounds = mesh_ptr && mesh_ptr->get_bounds().is_populated();
        const math::vec3 centre =
            mesh_shape->center + (has_bounds ? mesh_ptr->get_bounds().get_center() : math::vec3(0.0f));
        const math::vec3 half =
            has_bounds ? mesh_ptr->get_bounds().get_extents() : math::vec3(FOLIAGE_COLLISION_UNKNOWN_REACH);
        add_turned(centre, math::vec3(0.0f), half);
    }
    else
    {
        add_turned(math::vec3(0.0f), math::vec3(0.0f), math::vec3(FOLIAGE_COLLISION_UNKNOWN_REACH));
    }
    return bounds;
}

/// The ball @p sphere of a body's space as @p position, @p rotation and @p scale place it in the world.
auto place_interaction_ball(const physics_sphere_shape& sphere,
                            const math::vec3& position,
                            const math::quat& rotation,
                            const math::vec3& scale) -> foliage_interaction_body
{
    foliage_interaction_body body;
    body.base = position + rotation * (scale * sphere.center);
    body.radius = sphere.radius * get_collision_max_scale(scale);
    return body;
}

/// A body whose one shape is @p box, placed by @p position, @p rotation and @p scale, as plants bend from it: an
/// upright capsule as wide as the box's footprint is across, run along its long side, from the box's bottom to its top.
auto place_interaction_box(const physics_box_shape& box,
                           const math::vec3& position,
                           const math::quat& rotation,
                           const math::vec3& scale) -> foliage_interaction_body
{
    // As the physics places the box: turned in the body's space, then scaled with the body, then turned with it.
    const math::vec3 centre = position + rotation * (scale * box.center);
    const math::quat turn = make_shape_rotation(box.rotation);
    const math::vec3 half = 0.5f * box.extends;
    const math::vec3 axes[3] = {rotation * (scale * (turn * math::vec3(half.x, 0.0f, 0.0f))),
                                rotation * (scale * (turn * math::vec3(0.0f, half.y, 0.0f))),
                                rotation * (scale * (turn * math::vec3(0.0f, 0.0f, half.z)))};
    // The footprint runs along the axis that reaches farthest across the ground.
    size_t longest = 0;
    float tall = 0.0f;
    for(size_t a = 0; a < 3; ++a)
    {
        tall += std::abs(axes[a].y);
        const float across = math::length(math::vec2(axes[a].x, axes[a].z));
        longest = across > math::length(math::vec2(axes[longest].x, axes[longest].z)) ? a : longest;
    }
    const math::vec2 along = math::vec2(axes[longest].x, axes[longest].z);
    const float along_length = math::length(along);
    const math::vec2 direction = along_length > 1e-6f ? along / along_length : math::vec2(1.0f, 0.0f);
    const math::vec2 side(-direction.y, direction.x);
    float length = 0.0f;
    float width = 0.0f;
    for(const auto& axis : axes)
    {
        length += std::abs(math::dot(math::vec2(axis.x, axis.z), direction));
        width += std::abs(math::dot(math::vec2(axis.x, axis.z), side));
    }
    const float reach = std::max(length - width, 0.0f);
    foliage_interaction_body body;
    body.radius = width;
    body.base = math::vec3(centre.x - direction.x * reach, centre.y - tall, centre.z - direction.y * reach);
    body.height = std::max(2.0f * tall, FOLIAGE_INTERACTION_MIN_RADIUS);
    body.run = direction * (2.0f * reach);
    body.is_flat = true;
    return body;
}

/// A body of @p count @p shapes, placed by @p position, @p rotation and @p scale, as plants bend from it: one ball as
/// itself, one box as the capsule along its footprint, any other shapes as the capsule along the footprint of the box
/// that holds them in the body's space.
auto place_interaction_shapes(const physics_compound_shape* shapes,
                              size_t count,
                              const math::vec3& position,
                              const math::quat& rotation,
                              const math::vec3& scale) -> foliage_interaction_body
{
    const auto* sphere = count == 1 ? hpp::get_if<physics_sphere_shape>(&shapes[0].shape) : nullptr;
    if(sphere != nullptr)
    {
        return place_interaction_ball(*sphere, position, rotation, scale);
    }
    const auto* box = count == 1 ? hpp::get_if<physics_box_shape>(&shapes[0].shape) : nullptr;
    if(box != nullptr)
    {
        return place_interaction_box(*box, position, rotation, scale);
    }
    math::bbox bounds;
    for(size_t s = 0; s < count; ++s)
    {
        const auto shape_bounds = get_interaction_shape_bounds(shapes[s]);
        bounds.add_point(shape_bounds.min);
        bounds.add_point(shape_bounds.max);
    }
    physics_box_shape held;
    held.center = bounds.get_center();
    held.extends = bounds.max - bounds.min;
    return place_interaction_box(held, position, rotation, scale);
}

/// Whether the height @p height is within @p radius of the height range of @p cell's plants (the store's space).
auto is_within_collision_height(const foliage_cell& cell, float height, float radius) -> bool
{
    return height >= cell.box_min.y - radius && height <= cell.box_min.y + cell.box_size.y + radius;
}

/// The cells of @p store each of @p bodies may reach a plant of, as pairs of cell and body sorted by cell: within its
/// keep past what it and the farthest-reaching plant (@p plant_reach world metres) reach.
auto find_collision_candidates(const foliage_store& store,
                               const math::mat4& world,
                               const std::vector<foliage_collision_body>& bodies,
                               float plant_reach) -> std::vector<collision_candidate>
{
    std::vector<collision_candidate> candidates;
    const float local_scale = get_foliage_world_min_scale(world);
    const math::mat4 inverse = glm::inverse(world);
    for(size_t body = 0; body < bodies.size(); ++body)
    {
        const math::vec3 centre(inverse * math::vec4(bodies[body].position, 1.0f));
        const float radius = (bodies[body].reach + plant_reach + FOLIAGE_COLLISION_MARGIN * FOLIAGE_COLLISION_KEEP) / local_scale;
        if(!std::isfinite(centre.y) || !std::isfinite(radius))
        {
            continue;
        }
        for(const size_t cell : foliage_cells_near(store, centre, radius))
        {
            if(is_within_collision_height(store.get_cells()[cell], centre.y, radius))
            {
                candidates.emplace_back(uint32_t(cell), uint32_t(body));
            }
        }
    }
    std::sort(candidates.begin(), candidates.end());
    return candidates;
}

/// Whether @p bodies can reach a plant of @p store placed by @p world, its plants reaching @p plant_reach: there are
/// bodies and plants, and the world neither flattens the plants nor reaches infinitely far.
auto can_bodies_reach_plants(const foliage_store& store,
                             const math::mat4& world,
                             const std::vector<foliage_collision_body>& bodies,
                             float plant_reach) -> bool
{
    return !bodies.empty() && !store.get_cells().empty() && get_foliage_world_min_scale(world) >= FOLIAGE_COLLISION_MIN_WORLD_SCALE &&
           std::isfinite(plant_reach);
}

/// Whether a plant at world @p position reaching @p plant_reach is within @p keep margins past what it and @p body reach.
auto is_plant_within_collision_reach(const foliage_collision_body& body, const math::vec3& position, float plant_reach, float keep) -> bool
{
    const float reach = body.reach + plant_reach + FOLIAGE_COLLISION_MARGIN * keep;
    const math::vec3 offset = position - body.position;
    return math::dot(offset, offset) <= reach * reach;
}

/// What a search for colliding plants reads: the store's placement, the shapes and which plants are kept.
struct collision_search
{
    const foliage_store& store;
    const math::mat4& world;
    float world_scale = 1.0f;
    const std::vector<foliage_collision_body>& bodies;
    const std::vector<foliage_collision_shape>& shapes;
    float density = 1.0f;
    const std::unordered_set<uint32_t>* hidden = nullptr;
    const std::vector<uint32_t>& held;
};

/// Whether @p instance of a store is a plant @p search keeps: a type with a shape, kept by the density, not hidden.
auto is_collision_kind(const collision_search& search, const foliage_instance& instance) -> bool
{
    if(instance.type >= search.shapes.size() || search.shapes[instance.type].kind == foliage_collision::none)
    {
        return false;
    }
    if(search.density < 1.0f && foliage_thinning_rank(instance.id) >= search.density)
    {
        return false;
    }
    return search.hidden == nullptr || search.hidden->count(instance.id) == 0;
}

/// Appends to @p out the plants of cell @p cell that collide with the bodies of @p candidates [@p first, @p last).
void add_colliding_plants_of_cell(const collision_search& search,
                                  uint32_t cell,
                                  const collision_candidate* first,
                                  const collision_candidate* last,
                                  std::vector<foliage_colliding_plant>& out)
{
    const auto& held_cell = search.store.get_cells()[cell];
    for(uint32_t index = 0; index < uint32_t(held_cell.instances.size()); ++index)
    {
        const auto& instance = held_cell.instances[index];
        if(!is_collision_kind(search, instance))
        {
            continue;
        }
        const auto placement = search.store.decode(held_cell, instance);
        const math::vec3 position(search.world * math::vec4(placement.position, 1.0f));
        const float plant_reach = search.shapes[instance.type].reach * std::abs(placement.scale) * search.world_scale;
        const float keep = std::binary_search(search.held.begin(), search.held.end(), instance.id) ? FOLIAGE_COLLISION_KEEP : 1.0f;
        const bool collides = std::any_of(first,
                                          last,
                                          [&](const collision_candidate& candidate)
                                          {
                                              return is_plant_within_collision_reach(search.bodies[candidate.second], position, plant_reach, keep);
                                          });
        if(collides)
        {
            out.push_back({instance.id, cell, index});
        }
    }
}

/// The plants of @p held that @p wanted (both sorted by id) leaves out into @p gone, and the plants of @p wanted that
/// @p held does not hold into @p come.
void diff_colliding_plants(const std::vector<uint32_t>& held,
                           const std::vector<foliage_colliding_plant>& wanted,
                           std::vector<const foliage_colliding_plant*>& come,
                           std::vector<uint32_t>& gone)
{
    size_t h = 0;
    size_t w = 0;
    while(h < held.size() || w < wanted.size())
    {
        if(w == wanted.size() || (h < held.size() && held[h] < wanted[w].id))
        {
            gone.push_back(held[h++]);
        }
        else if(h == held.size() || wanted[w].id < held[h])
        {
            come.push_back(&wanted[w++]);
        }
        else
        {
            ++h;
            ++w;
        }
    }
}

/// The colliders of @p plants of @p store, placed by @p world, each of its type's shape in @p shapes.
auto make_plant_colliders(const foliage_store& store,
                          const math::mat4& world,
                          const std::vector<foliage_collision_shape>& shapes,
                          const std::vector<const foliage_colliding_plant*>& plants) -> std::vector<physical_foliage_collider>
{
    std::vector<physical_foliage_collider> colliders;
    colliders.reserve(plants.size());
    for(const auto* plant : plants)
    {
        const auto type = store.get_cells()[plant->cell].instances[plant->instance].type;
        colliders.push_back(make_foliage_collider(store, *plant, world, shapes[type]));
    }
    return colliders;
}

/// The ids of @p plants, in their order.
auto get_colliding_plant_ids(const std::vector<foliage_colliding_plant>& plants) -> std::vector<uint32_t>
{
    std::vector<uint32_t> ids;
    ids.reserve(plants.size());
    for(const auto& plant : plants)
    {
        ids.push_back(plant.id);
    }
    return ids;
}

/// The collision shapes of @p component's palette into @p shapes, by index, of the types and meshes loaded (the
/// foliage system starts their loads); whether any of them collides. None does while the component's Plants Collide is
/// off.
auto resolve_collision_shapes(const foliage_component& component, std::vector<foliage_collision_shape>& shapes) -> bool
{
    shapes.clear();
    if(!component.plants_collide)
    {
        return false;
    }
    bool collides = false;
    for(const auto& handle : component.get_types())
    {
        const auto type = handle.try_get();
        if(!type || type->collision == foliage_collision::none)
        {
            shapes.emplace_back();
            continue;
        }
        const auto mesh_ptr = type->mesh_asset.try_get();
        shapes.push_back(make_foliage_collision_shape(*type, mesh_ptr.get()));
        collides = collides || shapes.back().kind != foliage_collision::none;
    }
    return collides;
}

/// The store of @p component when its entity is active, a type of it collides (resolved into @p shapes) and the store
/// is loaded; null otherwise.
auto find_colliding_store(entt::handle owner, const foliage_component& component, std::vector<foliage_collision_shape>& shapes)
    -> std::shared_ptr<foliage_store>
{
    if(!owner.all_of<active_component>() || !resolve_collision_shapes(component, shapes))
    {
        return nullptr;
    }
    return component.get_store().try_get();
}

/// The fingerprint of what the colliders of @p store's plants are made of: the plants, the scale @p world gives them,
/// @p layers and @p shapes. Where the component stands is not in it: a moved component moves its colliders.
auto make_collision_placement_key(const foliage_store& store,
                                  const math::mat4& world,
                                  uint32_t layers,
                                  const std::vector<foliage_collision_shape>& shapes) -> uint64_t
{
    const uint64_t revision = store.get_revision();
    const float world_scale = get_foliage_world_max_scale(world);
    uint64_t key = foliage_mix_key(0, &revision, sizeof(revision));
    key = foliage_mix_key(key, &world_scale, sizeof(world_scale));
    key = foliage_mix_key(key, &layers, sizeof(layers));
    for(const auto& shape : shapes)
    {
        key = foliage_mix_key(key, &shape.key, sizeof(shape.key));
    }
    // 0 stands for no colliders made.
    return key != 0 ? key : 1;
}

/// The fingerprint of which plants of @p component are kept at @p density: the overlay of hidden ones and the density.
auto make_collision_filter_key(const foliage_component& component, float density) -> uint64_t
{
    const uint64_t overlay = component.get_overlay_revision();
    const uint64_t key = foliage_mix_key(0, &overlay, sizeof(overlay));
    return foliage_mix_key(key, &density, sizeof(density));
}

/// The density @p component keeps of what the project's @p density keeps, in 0 to 1.
auto get_collision_density(const foliage_component& component, float density) -> float
{
    const float kept = component.get_density_scale() * density;
    return std::isfinite(kept) ? std::clamp(kept, 0.0f, 1.0f) : 1.0f;
}

/// Whether @p a and @p b differ by more than FOLIAGE_COLLISION_MOVE_TOLERANCE in place or reach.
auto has_collision_body_moved(const foliage_collision_body& a, const foliage_collision_body& b) -> bool
{
    const math::vec3 offset = a.position - b.position;
    const float tolerance = FOLIAGE_COLLISION_MOVE_TOLERANCE;
    return !(math::dot(offset, offset) <= tolerance * tolerance) || !(std::abs(a.reach - b.reach) <= tolerance);
}
} // namespace

void gather_foliage_interaction_bodies(entt::registry& registry, std::vector<foliage_interaction_body>& bodies)
{
    bodies.clear();
    // Each body's id: its entity, what kind of body it is, and its place among a ragdoll's bodies.
    enum : uint64_t
    {
        id_dynamic = 0,
        id_character = 1,
        id_ragdoll = 2
    };
    const auto make_id = [](entt::entity entity, uint64_t kind, size_t index)
    {
        return (uint64_t(entt::to_integral(entity)) << 32) | (kind << 24) | (uint64_t(index) & 0xffffffu);
    };
    // Dynamic and kinematic bodies and the simulating bodies of ragdolls bend plants as their shapes' footprints
    // (place_interaction_shapes).
    visit_collision_moving_bodies(
        registry,
        true,
        [&](entt::entity entity, const physics_component& physics, const transform_component& transform)
        {
            const auto& shapes = physics.get_shapes();
            if(shapes.empty())
            {
                return;
            }
            const math::vec3 scale = physics.is_autoscaled() ? transform.get_scale_global() : math::vec3(1.0f);
            auto body = place_interaction_shapes(shapes.data(),
                                                 shapes.size(),
                                                 transform.get_position_global(),
                                                 transform.get_rotation_global(),
                                                 scale);
            body.id = make_id(entity, id_dynamic, 0);
            bodies.push_back(body);
        });
    // A character bends them as its upright capsule, where it is drawn.
    for(const auto entity : registry.view<character_controller_component, transform_component, active_component>())
    {
        const auto& character = registry.get<character_controller_component>(entity);
        const float radius = std::max(character.get_radius(), 0.0f);
        const float axis = std::max(character.get_height() - 2.0f * radius, 0.0f);
        const math::vec3 centre =
            registry.get<transform_component>(entity).get_position_global() + character.get_center();
        bodies.push_back(
            {centre - math::vec3(0.0f, axis * 0.5f, 0.0f), axis, radius, make_id(entity, id_character, 0)});
    }
    visit_collision_ragdoll_bodies(
        registry,
        [&](entt::entity entity,
            size_t index,
            const physics_compound_shape& shape,
            const math::transform& world,
            const math::vec3& /*velocity*/)
        {
            auto body =
                place_interaction_shapes(&shape, 1, world.get_position(), world.get_rotation(), world.get_scale());
            body.id = make_id(entity, id_ragdoll, index);
            bodies.push_back(body);
        });
}

auto make_foliage_collision_shape(const foliage_type& type, const mesh* mesh_ptr) -> foliage_collision_shape
{
    foliage_collision_shape shape;
    if(mesh_ptr == nullptr)
    {
        return shape;
    }
    const auto kind = get_foliage_type_collision(type, mesh_ptr);
    if(kind == foliage_collision::trunk && mesh_ptr->get_trunk_bounds().is_populated())
    {
        shape.kind = foliage_collision::trunk;
        shape.trunk = mesh_ptr->get_trunk_bounds();
        shape.reach = get_collision_box_reach(shape.trunk);
        const float box[6] = {shape.trunk.min.x, shape.trunk.min.y, shape.trunk.min.z, shape.trunk.max.x, shape.trunk.max.y, shape.trunk.max.z};
        shape.key = foliage_mix_key(uint64_t(shape.kind), box, sizeof(box));
    }
    else if(kind == foliage_collision::convex && mesh_ptr->get_hull_points().size() >= 4)
    {
        shape.kind = foliage_collision::convex;
        shape.hull = type.mesh_asset;
        // The points' bits folded together, then mixed once: a mesh loaded again with another hull has another key.
        uint64_t fold = mesh_ptr->get_hull_points().size();
        for(const auto& point : mesh_ptr->get_hull_points())
        {
            shape.reach = std::max(shape.reach, math::length(point));
            for(const float coordinate : {point.x, point.y, point.z})
            {
                uint32_t bits = 0;
                std::memcpy(&bits, &coordinate, sizeof(bits));
                fold = (fold ^ bits) * 0x100000001b3ull;
            }
        }
        shape.key = foliage_mix_key(uint64_t(shape.kind), &fold, sizeof(fold));
    }
    return shape;
}

void find_foliage_colliding_plants(const foliage_store& store,
                                   const math::mat4& world,
                                   const std::vector<foliage_collision_body>& bodies,
                                   const std::vector<foliage_collision_shape>& shapes,
                                   float density,
                                   const std::unordered_set<uint32_t>* hidden,
                                   const std::vector<uint32_t>& held,
                                   std::vector<foliage_colliding_plant>& out)
{
    out.clear();
    float shape_reach = 0.0f;
    bool has_shape = false;
    for(const auto& shape : shapes)
    {
        has_shape = has_shape || shape.kind != foliage_collision::none;
        shape_reach = std::max(shape_reach, shape.reach);
    }
    const float world_scale = get_foliage_world_max_scale(world);
    const float plant_reach = shape_reach * store.get_max_scale() * world_scale;
    if(!has_shape || !can_bodies_reach_plants(store, world, bodies, plant_reach))
    {
        return;
    }
    const auto candidates = find_collision_candidates(store, world, bodies, plant_reach);
    const collision_search search{store, world, world_scale, bodies, shapes, density, hidden, held};
    for(size_t first = 0; first < candidates.size();)
    {
        size_t last = first + 1;
        while(last < candidates.size() && candidates[last].first == candidates[first].first)
        {
            ++last;
        }
        add_colliding_plants_of_cell(search, candidates[first].first, candidates.data() + first, candidates.data() + last, out);
        first = last;
    }
    std::sort(out.begin(),
              out.end(),
              [](const foliage_colliding_plant& a, const foliage_colliding_plant& b)
              {
                  return a.id < b.id;
              });
}

auto make_foliage_collider(const foliage_store& store,
                           const foliage_colliding_plant& plant,
                           const math::mat4& world,
                           const foliage_collision_shape& shape) -> physical_foliage_collider
{
    physical_foliage_collider collider;
    const auto& cells = store.get_cells();
    if(plant.cell >= cells.size() || plant.instance >= cells[plant.cell].instances.size())
    {
        return collider;
    }
    const auto& cell = cells[plant.cell];
    const auto item = foliage_to_world(world, store.decode(cell, cell.instances[plant.instance]));
    collider.id = item.id;
    collider.position = item.position;
    collider.rotation = item.rotation;
    // A mirrored plant's turn has its mirror taken out (foliage_to_world): its size is positive.
    collider.scale = std::abs(item.scale);
    if(shape.kind == foliage_collision::trunk)
    {
        collider.trunk = shape.trunk;
    }
    else if(shape.kind == foliage_collision::convex)
    {
        collider.hull = shape.hull;
    }
    return collider;
}

void foliage_colliders::update(scene& scn, physics_backend& physics, float density, float delta)
{
    auto& registry = *scn.registry;
    bool has_bodies = false;
    bool bodies_moved = false;
    for(const auto entity : registry.view<foliage_component>())
    {
        const auto owner = scn.create_handle(entity);
        const auto& component = registry.get<foliage_component>(entity);
        const auto store = find_colliding_store(owner, component, shapes_);
        if(!store)
        {
            release(owner, physics);
            continue;
        }
        if(!has_bodies)
        {
            gather_collision_bodies(registry, get_collision_lead_seconds(delta), bodies_);
            bodies_moved = have_bodies_moved();
            has_bodies = true;
        }
        update_component(owner, component, *store, physics, density, bodies_moved);
    }
}

auto foliage_colliders::have_bodies_moved() -> bool
{
    const bool moved = bodies_.size() != searched_bodies_.size() ||
                       !std::equal(bodies_.begin(),
                                   bodies_.end(),
                                   searched_bodies_.begin(),
                                   [](const foliage_collision_body& a, const foliage_collision_body& b)
                                   {
                                       return !has_collision_body_moved(a, b);
                                   });
    if(moved)
    {
        searched_bodies_ = bodies_;
    }
    return moved;
}

void foliage_colliders::update_component(entt::handle owner,
                                         const foliage_component& component,
                                         const foliage_store& store,
                                         physics_backend& physics,
                                         float density,
                                         bool bodies_moved)
{
    auto& state = components_[owner.entity()];
    const math::mat4 world = get_foliage_component_world(component);
    const uint32_t layers = owner.all_of<layer_component>() ? owner.get<layer_component>().layers.mask : 0u;
    const float kept = get_collision_density(component, density);
    const uint64_t placement_key = make_collision_placement_key(store, world, layers, shapes_);
    const uint64_t filter_key = make_collision_filter_key(component, kept);
    // Plants that stand elsewhere, or collide by other shapes, lose their colliders and are searched for again.
    std::vector<uint32_t> gone;
    if(placement_key != state.placement_key)
    {
        gone = std::move(state.plants);
        state = {};
        state.placement_key = placement_key;
    }
    if(state.is_search_current(world, filter_key, bodies_moved))
    {
        return;
    }
    const bool has_moved = state.is_searched && world != state.world;
    state.filter_key = filter_key;
    state.world = world;
    state.is_searched = true;
    const auto* hidden = component.get_hidden_instances().empty() ? nullptr : &component.get_hidden_instances();
    find_foliage_colliding_plants(store, world, bodies_, shapes_, kept, hidden, state.plants, plants_);
    // A moved component sends every plant that keeps its collider too: the backend moves it where it stands now.
    std::vector<const foliage_colliding_plant*> come;
    diff_colliding_plants(state.plants, plants_, come, gone);
    if(has_moved)
    {
        come.clear();
        for(const auto& plant : plants_)
        {
            come.push_back(&plant);
        }
    }
    if(!come.empty() || !gone.empty())
    {
        physics.update_foliage_colliders(owner, make_plant_colliders(store, world, shapes_, come), gone);
        state.plants = get_colliding_plant_ids(plants_);
    }
}

void foliage_colliders::release(entt::handle owner, physics_backend& physics)
{
    const auto found = components_.find(owner.entity());
    if(found == components_.end())
    {
        return;
    }
    if(!found->second.plants.empty())
    {
        physics.update_foliage_colliders(owner, {}, found->second.plants);
    }
    components_.erase(found);
}

void foliage_colliders::remove(entt::handle owner, physics_backend* physics)
{
    const auto found = components_.find(owner.entity());
    if(found == components_.end())
    {
        return;
    }
    const bool had_colliders = !found->second.plants.empty();
    components_.erase(found);
    if(physics != nullptr && had_colliders)
    {
        physics->remove_foliage_colliders(owner);
    }
}

void foliage_colliders::reset()
{
    components_.clear();
    bodies_.clear();
    searched_bodies_.clear();
}

} // namespace unravel
