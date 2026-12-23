#include "nav_sources.h"

#include <engine/ecs/components/id_component.h>
#include <engine/ecs/components/layer_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/foliage/ecs/components/foliage_component.h>
#include <engine/foliage/foliage_query.h>
#include <engine/foliage/foliage_store.h>
#include <engine/foliage/foliage_type.h>
#include <engine/navigation/ecs/components/nav_area_component.h>
#include <engine/navigation/ecs/components/nav_obstacle_component.h>
#include <engine/physics/destruction/destructible.h>
#include <engine/physics/ecs/components/destructible_component.h>
#include <engine/physics/ecs/components/physics_component.h>
#include <engine/physics/physics_mesh_geometry.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/model.h>
#include <engine/terrain/ecs/components/terrain_component.h>
#include <engine/terrain/terrain_data.h>

#include <engine/navigation/nav_hash.h>
#include <math/matrix_scale.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace unravel
{
namespace
{
/// Segments around the axis of a tessellated sphere, capsule or cylinder.
constexpr int lathe_segments = 16;
/// Rings from pole to pole of a tessellated sphere, and per half of a capsule.
constexpr int sphere_rings = 8;
constexpr int capsule_half_rings = 4;

auto is_on_layers(entt::handle entity, const layer_mask& include) -> bool
{
    int mask = layer_reserved::default_layer;
    if(const auto* layer = entity.try_get<layer_component>())
    {
        mask = layer->layers.mask;
    }
    return (mask & include.mask) != 0;
}

/// The world box of the unit-space box @p local placed by @p world.
auto transform_bounds(const math::mat4& world, const math::bbox& local) -> math::bbox
{
    return math::bbox::mul(local, world);
}

/// The hash of everything a source holds that is not a reference: kind, area, placement and size.
auto hash_source_basics(const nav_source& source) -> uint64_t
{
    uint64_t hash = mix_nav_value(0, source.kind);
    hash = mix_nav_value(hash, source.area);
    hash = mix_nav_value(hash, source.area_agent_types);
    hash = mix_nav_value(hash, source.agent_types);
    hash = mix_nav_hash(hash, &source.world[0][0], sizeof(float) * 16);
    hash = mix_nav_hash(hash, &source.size[0], sizeof(float) * 3);
    return hash;
}

/// What identifies a loaded mesh's triangles: its asset and the bytes of its vertices and indices.
auto hash_mesh_bytes(uint64_t seed, const hpp::uuid& uid, mesh& mesh_ref) -> uint64_t
{
    const auto bytes = uid.as_array();
    uint64_t hash = mix_nav_hash(seed, bytes.data(), bytes.size());
    hash = mix_nav_value(hash, mesh_ref.get_vertex_count());
    hash = mix_nav_value(hash, mesh_ref.get_face_count());
    if(const uint8_t* vertices = mesh_ref.get_system_vb())
    {
        const size_t stride = mesh_ref.get_vertex_format().getStride();
        hash = mix_nav_hash(hash, vertices, stride * mesh_ref.get_vertex_count());
    }
    if(const uint32_t* indices = mesh_ref.get_system_ib())
    {
        hash = mix_nav_hash(hash, indices, sizeof(uint32_t) * 3 * size_t(mesh_ref.get_face_count()));
    }
    return hash;
}

/// hash_mesh_bytes of loaded meshes, kept while each mesh lives: edit mode gathers the scene often, and the bytes of a
/// loaded mesh never change.
struct mesh_hash_cache
{
    struct entry
    {
        std::weak_ptr<mesh> owner;
        hpp::uuid uid;
        uint64_t hash = 0;
    };
    std::mutex mutex;
    std::unordered_map<const mesh*, entry> entries;
};

auto get_mesh_hash_cache() -> mesh_hash_cache&
{
    static mesh_hash_cache cache;
    return cache;
}

/// hash_mesh_bytes of @p mesh_ptr, from the cache while it holds it.
auto hash_mesh(const hpp::uuid& uid, const std::shared_ptr<mesh>& mesh_ptr) -> uint64_t
{
    auto& cache = get_mesh_hash_cache();
    {
        std::lock_guard<std::mutex> lock(cache.mutex);
        const auto found = cache.entries.find(mesh_ptr.get());
        if(found != cache.entries.end() && found->second.uid == uid && found->second.owner.lock() == mesh_ptr)
        {
            return found->second.hash;
        }
    }
    const uint64_t hash = hash_mesh_bytes(0, uid, *mesh_ptr);
    std::lock_guard<std::mutex> lock(cache.mutex);
    if(cache.entries.size() >= 4096)
    {
        for(auto it = cache.entries.begin(); it != cache.entries.end();)
        {
            it = it->second.owner.expired() ? cache.entries.erase(it) : std::next(it);
        }
    }
    cache.entries[mesh_ptr.get()] = {mesh_ptr, uid, hash};
    return hash;
}

/// A primitive collider as a source: @p local places the unit shape in the body.
auto make_primitive_source(nav_source_kind kind, const math::mat4& body, const math::mat4& local, const math::vec3& size)
    -> nav_source
{
    nav_source source;
    source.kind = kind;
    source.world = body * local;
    source.size = size;
    math::bbox unit;
    switch(kind)
    {
        case nav_source_kind::box:
            unit = math::bbox(-size * 0.5f, size * 0.5f);
            break;
        case nav_source_kind::sphere:
            unit = math::bbox(math::vec3(-size.x), math::vec3(size.x));
            break;
        default:
        {
            const float reach = size.y * 0.5f + (kind == nav_source_kind::capsule ? size.x : 0.0f);
            unit = math::bbox(math::vec3(-size.x, -reach, -size.x), math::vec3(size.x, reach, size.x));
            break;
        }
    }
    source.bounds = transform_bounds(source.world, unit);
    return source;
}

/// The local placement of a shape in its body: its centre and its turn.
auto get_shape_local(const math::vec3& center, const math::vec3& rotation_degrees) -> math::mat4
{
    return math::translate(math::mat4(1.0f), center) * math::mat4_cast(make_shape_rotation(rotation_degrees));
}

/// How much @p scale stretches a radius around @p axis: the larger stretch across it, as the physics scales capsules.
auto get_radial_scale(const math::vec3& axis, const math::vec3& scale) -> float
{
    const math::vec3 helper = std::abs(axis.y) < 0.9f ? math::vec3(0.0f, 1.0f, 0.0f) : math::vec3(1.0f, 0.0f, 0.0f);
    const math::vec3 u = math::normalize(math::cross(axis, helper));
    const math::vec3 v = math::cross(axis, u);
    return std::max(math::length(u * scale), math::length(v * scale));
}

/// A turn that takes the y axis to @p axis (of unit length).
auto get_turn_to_axis(const math::vec3& axis) -> math::mat4
{
    const math::vec3 helper = std::abs(axis.y) < 0.9f ? math::vec3(0.0f, 1.0f, 0.0f) : math::vec3(1.0f, 0.0f, 0.0f);
    const math::vec3 x = math::normalize(math::cross(axis, helper));
    const math::vec3 z = math::cross(x, axis);
    math::mat4 turn(1.0f);
    turn[0] = math::vec4(x, 0.0f);
    turn[1] = math::vec4(axis, 0.0f);
    turn[2] = math::vec4(z, 0.0f);
    return turn;
}

/**
 * @brief A sphere or capsule placed as the physics places it on a scaled body: the scale moves its centres, and grows
 * its radius by the largest stretch, so it stays round. @p rigid is the body without its scale.
 */
auto make_round_source(const math::mat4& rigid,
                       const math::vec3& scale,
                       const math::vec3& center,
                       const math::vec3& axis,
                       float length,
                       float radius) -> nav_source
{
    const math::vec3 c1 = (center - axis * (length * 0.5f)) * scale;
    const math::vec3 c2 = (center + axis * (length * 0.5f)) * scale;
    const math::vec3 span = c2 - c1;
    const float scaled_length = math::length(span);
    const float scaled_radius = std::abs(radius) * get_radial_scale(axis, scale);
    const math::mat4 middle = math::translate(math::mat4(1.0f), (c1 + c2) * 0.5f);
    if(scaled_length <= 1e-4f)
    {
        const float sphere_radius = length <= 0.0f ? std::abs(radius) * std::max({std::abs(scale.x), std::abs(scale.y), std::abs(scale.z)}) : scaled_radius;
        return make_primitive_source(nav_source_kind::sphere, rigid, middle, math::vec3(sphere_radius));
    }
    return make_primitive_source(nav_source_kind::capsule,
                                 rigid,
                                 middle * get_turn_to_axis(span / scaled_length),
                                 math::vec3(scaled_radius, scaled_length, 0.0f));
}

/// Appends the colliders of a body that is not a sensor: a static or kinematic one, or with @p any_body a dynamic one
/// too. Returns how many shapes wait for a mesh to load.
auto gather_physics_sources(entt::handle entity, bool wait, std::vector<nav_source>& out, bool any_body = false) -> uint32_t
{
    const auto* body = entity.try_get<physics_component>();
    const auto* transform = entity.try_get<transform_component>();
    if(body == nullptr || transform == nullptr || body->is_sensor() ||
       (body->get_body_type() == rigidbody_type::dynamic && !any_body))
    {
        return 0;
    }
    uint32_t pending = 0;
    const math::mat4 body_matrix = get_nav_body_matrix(*transform, body->is_autoscaled());
    const math::mat4 rigid_matrix = get_nav_body_matrix(*transform, false);
    const math::vec3 body_scale = body->is_autoscaled() ? transform->get_scale_global() : math::vec3(1.0f);
    for(const auto& compound : body->get_shapes())
    {
        hpp::visit(
            [&](const auto& shape)
            {
                using shape_t = std::decay_t<decltype(shape)>;
                if constexpr(std::is_same_v<shape_t, physics_box_shape>)
                {
                    out.push_back(make_primitive_source(nav_source_kind::box,
                                                        body_matrix,
                                                        get_shape_local(shape.center, shape.rotation),
                                                        math::abs(shape.extends)));
                }
                else if constexpr(std::is_same_v<shape_t, physics_sphere_shape>)
                {
                    out.push_back(make_round_source(rigid_matrix,
                                                    body_scale,
                                                    shape.center,
                                                    math::vec3(0.0f, 1.0f, 0.0f),
                                                    0.0f,
                                                    shape.radius));
                }
                else if constexpr(std::is_same_v<shape_t, physics_capsule_shape>)
                {
                    const math::vec3 axis = make_shape_rotation(shape.rotation) * math::vec3(0.0f, 1.0f, 0.0f);
                    out.push_back(make_round_source(rigid_matrix,
                                                    body_scale,
                                                    shape.center,
                                                    axis,
                                                    std::abs(shape.length),
                                                    shape.radius));
                }
                else if constexpr(std::is_same_v<shape_t, physics_cylinder_shape>)
                {
                    out.push_back(make_primitive_source(nav_source_kind::cylinder,
                                                        body_matrix,
                                                        get_shape_local(shape.center, shape.rotation),
                                                        math::vec3(std::abs(shape.radius), std::abs(shape.length), 0.0f)));
                }
                else if constexpr(std::is_same_v<shape_t, physics_mesh_shape>)
                {
                    if(!shape.mesh_asset)
                    {
                        return;
                    }
                    auto mesh_ptr = shape.mesh_asset.try_get(wait);
                    if(!mesh_ptr)
                    {
                        ++pending;
                        return;
                    }
                    nav_source source;
                    source.kind = shape.collision_type == mesh_collision_type::convex ? nav_source_kind::convex_mesh
                                                                                        : nav_source_kind::mesh;
                    // The physics adds the centre after the submesh's node transform, in the body's space.
                    source.world = body_matrix * math::translate(math::mat4(1.0f), shape.center);
                    source.bounds = transform_bounds(source.world, mesh_ptr->get_bounds());
                    source.hash = hash_mesh(shape.mesh_asset.uid(), mesh_ptr);
                    source.mesh_data = std::move(mesh_ptr);
                    out.push_back(std::move(source));
                }
            },
            compound.shape);
    }
    return pending;
}

/// The pieces of @p comp's asset that stand where the object was placed: every piece while it is whole, then those of
/// its held part.
auto get_standing_pieces(const destructible_component& comp, const destructible& asset) -> std::vector<uint32_t>
{
    std::vector<uint32_t> pieces;
    const auto& runtime = comp.get_runtime();
    if(!runtime || runtime->asset.get() != &asset)
    {
        pieces.resize(asset.pieces.size());
        for(uint32_t p = 0; p < pieces.size(); ++p)
        {
            pieces[p] = p;
        }
        return pieces;
    }
    for(const auto& island : runtime->graph.get_islands())
    {
        if(island.anchored && !island.removed)
        {
            pieces.insert(pieces.end(), island.pieces.begin(), island.pieces.end());
        }
    }
    std::sort(pieces.begin(), pieces.end());
    return pieces;
}

/// Appends the standing pieces of a held destructible. One that nothing holds falls as a body, and is left out as
/// dynamic bodies are. Returns 1 while its asset loads.
auto gather_destructible_source(entt::handle entity, bool wait, std::vector<nav_source>& out) -> uint32_t
{
    const auto* comp = entity.try_get<destructible_component>();
    const auto* transform = entity.try_get<transform_component>();
    if(comp == nullptr || transform == nullptr || comp->get_anchors() == destructible_anchors::none || !comp->get_asset())
    {
        return 0;
    }
    auto asset = comp->get_asset().try_get(wait);
    if(!asset)
    {
        return 1;
    }
    if(!asset->has_pieces())
    {
        return 0;
    }
    auto standing = std::make_shared<nav_destructible_pieces>();
    standing->pieces = get_standing_pieces(*comp, *asset);
    if(standing->pieces.empty())
    {
        return 0;
    }
    nav_source source;
    source.kind = nav_source_kind::destructible;
    source.world = transform->get_transform_global().get_matrix();
    math::bbox local;
    for(const uint32_t p : standing->pieces)
    {
        local.add_point(asset->pieces[p].bounds_min);
        local.add_point(asset->pieces[p].bounds_max);
    }
    source.bounds = transform_bounds(source.world, local);
    uint64_t hash = mix_nav_value(0, comp->get_asset().uid());
    hash = mix_nav_hash(hash, standing->pieces.data(), standing->pieces.size() * sizeof(uint32_t));
    source.hash = hash;
    standing->asset = std::move(asset);
    source.destructible_pieces = std::move(standing);
    out.push_back(std::move(source));
    return 0;
}

/// Appends a static model's mesh. Returns 1 while the mesh loads.
auto gather_model_source(entt::handle entity, bool wait, std::vector<nav_source>& out) -> uint32_t
{
    const auto* model = entity.try_get<model_component>();
    const auto* transform = entity.try_get<transform_component>();
    if(model == nullptr || transform == nullptr || !model->is_static() || !model->is_enabled())
    {
        return 0;
    }
    const auto& handle = model->get_model().get_lod(0);
    if(!handle)
    {
        return 0;
    }
    auto mesh_ptr = handle.try_get(wait);
    if(!mesh_ptr)
    {
        return 1;
    }
    nav_source source;
    source.kind = nav_source_kind::mesh;
    source.world = transform->get_transform_global().get_matrix();
    source.bounds = transform_bounds(source.world, mesh_ptr->get_bounds());
    source.hash = hash_mesh(handle.uid(), mesh_ptr);
    source.mesh_data = std::move(mesh_ptr);
    out.push_back(std::move(source));
    return 0;
}

/// Appends a baked terrain. Returns 1 while it has no bake.
auto gather_terrain_source(entt::handle entity, std::vector<nav_source>& out) -> uint32_t
{
    const auto* terrain = entity.try_get<terrain_component>();
    if(terrain == nullptr)
    {
        return 0;
    }
    const auto& data = terrain->get_data();
    if(!data)
    {
        return terrain->get_bake_key() != 0 ? 1 : 0;
    }
    nav_source source;
    source.kind = nav_source_kind::terrain;
    source.world = terrain->get_terrain_to_world();
    source.bounds = terrain->get_world_bounds();
    source.hash = mix_nav_value(0, data->key);
    source.terrain = data;
    out.push_back(std::move(source));
    return 0;
}

/// Whether a foliage type of @p component, or the mesh of one that collides, is still loading: what collides is not
/// known yet.
auto is_foliage_palette_loading(const foliage_component& component, bool wait) -> bool
{
    for(const auto& handle : component.get_types())
    {
        if(!handle)
        {
            continue;
        }
        const auto type = handle.try_get(wait);
        if(!type)
        {
            return true;
        }
        if(type->collision != foliage_collision::none && type->mesh_asset && !type->mesh_asset.try_get(wait))
        {
            return true;
        }
    }
    return false;
}

/// The copies of foliage stores the tile builds read, by revision: a store unchanged since the last gather is not
/// copied again. A revision belongs to one content, so a copy found by it is that content.
auto get_nav_foliage_snapshot(const foliage_store& store) -> std::shared_ptr<const foliage_store>
{
    static std::mutex mutex;
    static std::unordered_map<uint64_t, std::shared_ptr<const foliage_store>> snapshots;
    const std::lock_guard<std::mutex> lock(mutex);
    const auto found = snapshots.find(store.get_revision());
    if(found != snapshots.end())
    {
        return found->second;
    }
    // Copies nothing else holds are of content changed or gone since.
    for(auto it = snapshots.begin(); it != snapshots.end();)
    {
        it = it->second.use_count() == 1 ? snapshots.erase(it) : std::next(it);
    }
    auto snapshot = std::make_shared<const foliage_store>(store);
    snapshots.emplace(store.get_revision(), snapshot);
    return snapshot;
}

/// How far, in world metres, the collision shapes of @p plants reach at most from where a plant stands in @p world: a
/// plant is scaled alike along every axis, by the component's longest (foliage_to_world).
auto get_nav_plant_reach(const nav_foliage_plants& plants, const math::mat4& world) -> float
{
    float reach = 0.0f;
    for(const auto& shape : plants.shapes)
    {
        reach = std::max(reach, shape.reach);
    }
    return reach * std::max(plants.store->get_max_scale(), plants.store->get_thinned_max_scale()) * get_foliage_world_max_scale(world);
}

/// Part of the hash of a component that leans or is scaled unevenly: raised when the way its tiles find their plants
/// changes, so those tiles build again and every other component's stay as they are.
constexpr uint32_t NAV_UNEVEN_FOLIAGE_REVISION = 1;

/// Whether @p world keeps a component's up axis pointing up and scales it alike in every direction.
auto is_even_foliage_world(const math::mat4& world) -> bool
{
    constexpr float rounding = 0.9999f;
    const float longest = get_foliage_world_max_scale(world);
    return world[1].y >= longest * rounding && get_foliage_world_min_scale(world) >= longest * rounding;
}

/// Appends the colliding plants of a Foliage component. Returns 1 while its palette, store or a hull mesh loads.
auto gather_foliage_source(entt::handle entity, bool wait, std::vector<nav_source>& out) -> uint32_t
{
    const auto* component = entity.try_get<foliage_component>();
    if(component == nullptr)
    {
        return 0;
    }
    if(!component->plants_collide)
    {
        return 0;
    }
    if(is_foliage_palette_loading(*component, wait))
    {
        return 1;
    }
    auto plants = std::make_shared<nav_foliage_plants>();
    if(!resolve_foliage_collision_shapes(*component, plants->shapes))
    {
        return 0;
    }
    const auto store = component->get_store().try_get(wait);
    if(!store)
    {
        return component->get_store() ? 1 : 0;
    }
    plants->hull_meshes.resize(plants->shapes.size());
    for(size_t i = 0; i < plants->shapes.size(); ++i)
    {
        const auto& shape = plants->shapes[i];
        if(shape.kind != foliage_collision::convex)
        {
            continue;
        }
        plants->hull_meshes[i] = shape.hull.try_get(wait);
        if(!plants->hull_meshes[i])
        {
            return 1;
        }
    }
    // The brushes edit a store in place: the build reads a copy of it as it is now.
    plants->store = get_nav_foliage_snapshot(*store);
    plants->density = std::clamp(component->get_density_scale(), 0.0f, 1.0f);
    plants->hidden = component->get_hidden_instances();

    nav_source source;
    source.kind = nav_source_kind::foliage;
    source.world = get_foliage_component_world(*component);

    math::bbox local;
    uint64_t hash = mix_nav_value(0, plants->density);
    const auto& cells = store->get_cells();
    for(size_t i = 0; i < cells.size(); ++i)
    {
        local.add_point(cells[i].box_min);
        local.add_point(cells[i].box_min + cells[i].box_size);
        hash = mix_nav_value(hash, store->get_cell_hash(i));
    }
    if(!local.is_populated())
    {
        return 0;
    }
    // Where the plants stand, grown by how far they reach from there.
    source.bounds = transform_bounds(source.world, local);
    const math::vec3 reach(get_nav_plant_reach(*plants, source.world));
    source.bounds.min -= reach;
    source.bounds.max += reach;
    if(!is_even_foliage_world(source.world))
    {
        hash = mix_nav_value(hash, NAV_UNEVEN_FOLIAGE_REVISION);
    }
    for(const auto& shape : plants->shapes)
    {
        hash = mix_nav_value(hash, shape.key);
    }
    std::vector<uint32_t> hidden(plants->hidden.begin(), plants->hidden.end());
    std::sort(hidden.begin(), hidden.end());
    source.hash = mix_nav_hash(hash, hidden.data(), hidden.size() * sizeof(uint32_t));
    source.foliage = std::move(plants);
    out.push_back(std::move(source));
    return 0;
}

// --- extraction -------------------------------------------------------------------------------------------------

/// Collects triangles into a nav_triangles, keeping those that meet the tile's box.
class triangle_sink
{
public:
    triangle_sink(nav_triangles& out, const math::bbox& box) : out_(out), box_(box)
    {
    }

    /// Adds triangle (@p a, @p b, @p c), already wound outward, in world space.
    void add(const math::vec3& a, const math::vec3& b, const math::vec3& c, uint8_t area)
    {
        const math::vec3 lo = math::min(a, math::min(b, c));
        const math::vec3 hi = math::max(a, math::max(b, c));
        if(hi.x < box_.min.x || lo.x > box_.max.x || hi.y < box_.min.y || lo.y > box_.max.y || hi.z < box_.min.z ||
           lo.z > box_.max.z)
        {
            return;
        }
        const auto base = int32_t(out_.get_vertex_count());
        for(const auto* point : {&a, &b, &c})
        {
            out_.vertices.push_back(point->x);
            out_.vertices.push_back(point->y);
            out_.vertices.push_back(point->z);
        }
        out_.indices.push_back(base);
        out_.indices.push_back(base + 1);
        out_.indices.push_back(base + 2);
        out_.areas.push_back(area);
    }

    /// Adds a shape-space triangle placed by @p world, flipping it when the matrix mirrors.
    void add_placed(const math::mat4& world, bool mirrors, math::vec3 a, math::vec3 b, math::vec3 c, uint8_t area)
    {
        a = math::vec3(world * math::vec4(a, 1.0f));
        b = math::vec3(world * math::vec4(b, 1.0f));
        c = math::vec3(world * math::vec4(c, 1.0f));
        if(mirrors)
        {
            std::swap(b, c);
        }
        if(solid_)
        {
            add_solid_face(a, b, c);
        }
        add(a, b, c, area);
    }

    /// Starts a closed convex solid: the triangles added until end_solid bound it, each giving it a plane, kept or not.
    void begin_solid()
    {
        solid_ = std::make_unique<nav_solid>();
    }

    /// Ends the solid begun last, keeping it when it meets the tile's box.
    void end_solid()
    {
        auto solid = std::move(solid_);
        if(solid && !solid->planes.empty() && solid->bounds.intersect(box_))
        {
            out_.solids.push_back(std::move(*solid));
        }
    }

private:
    void add_solid_face(const math::vec3& a, const math::vec3& b, const math::vec3& c)
    {
        solid_->bounds.add_point(a);
        solid_->bounds.add_point(b);
        solid_->bounds.add_point(c);
        const math::vec3 normal = math::cross(b - a, c - a);
        const float length = math::length(normal);
        if(length <= 0.0f)
        {
            return;
        }
        const math::vec3 unit = normal / length;
        solid_->planes.emplace_back(unit, -math::dot(unit, a));
    }

    nav_triangles& out_;
    const math::bbox& box_;
    std::unique_ptr<nav_solid> solid_;
};

auto is_mirroring(const math::mat4& world) -> bool
{
    return math::determinant(math::mat3(world)) < 0.0f;
}

/// Adds a triangle of a convex shape centred on its space's origin, wound to face away from the centre.
void add_convex_triangle(triangle_sink& sink,
                         const math::mat4& world,
                         bool mirrors,
                         const math::vec3& a,
                         math::vec3 b,
                         math::vec3 c,
                         uint8_t area)
{
    const math::vec3 normal = math::cross(b - a, c - a);
    if(math::dot(normal, normal) <= 0.0f)
    {
        return;
    }
    if(math::dot(normal, a + b + c) < 0.0f)
    {
        std::swap(b, c);
    }
    sink.add_placed(world, mirrors, a, b, c, area);
}

void extract_box(const nav_source& source, triangle_sink& sink)
{
    const math::vec3 half = source.size * 0.5f;
    std::array<math::vec3, 8> corners{};
    for(int i = 0; i < 8; ++i)
    {
        corners[size_t(i)] = {(i & 1) ? half.x : -half.x, (i & 2) ? half.y : -half.y, (i & 4) ? half.z : -half.z};
    }
    // Each face as two triangles over the corners whose bit for its axis is the same.
    static constexpr int faces[6][4] = {{0, 2, 6, 4}, {1, 3, 7, 5}, {0, 1, 5, 4}, {2, 3, 7, 6}, {0, 1, 3, 2}, {4, 5, 7, 6}};
    const bool mirrors = is_mirroring(source.world);
    sink.begin_solid();
    for(const auto& face : faces)
    {
        add_convex_triangle(sink, source.world, mirrors, corners[face[0]], corners[face[1]], corners[face[2]], source.area);
        add_convex_triangle(sink, source.world, mirrors, corners[face[0]], corners[face[2]], corners[face[3]], source.area);
    }
    sink.end_solid();
}

/// A profile point of a shape turned about the y axis: its distance from the axis and its height.
struct lathe_point
{
    float radius = 0.0f;
    float y = 0.0f;
};

void extract_lathe(const nav_source& source, const std::vector<lathe_point>& profile, triangle_sink& sink)
{
    const bool mirrors = is_mirroring(source.world);
    std::array<math::vec2, lathe_segments + 1> around{};
    for(int j = 0; j <= lathe_segments; ++j)
    {
        const float angle = 2.0f * math::pi<float>() * float(j) / float(lathe_segments);
        around[size_t(j)] = {std::cos(angle), std::sin(angle)};
    }
    const auto at = [&](const lathe_point& point, int j)
    {
        return math::vec3(around[size_t(j)].x * point.radius, point.y, around[size_t(j)].y * point.radius);
    };
    sink.begin_solid();
    for(size_t i = 0; i + 1 < profile.size(); ++i)
    {
        for(int j = 0; j < lathe_segments; ++j)
        {
            const math::vec3 a = at(profile[i], j);
            const math::vec3 b = at(profile[i], j + 1);
            const math::vec3 c = at(profile[i + 1], j + 1);
            const math::vec3 d = at(profile[i + 1], j);
            add_convex_triangle(sink, source.world, mirrors, a, b, c, source.area);
            add_convex_triangle(sink, source.world, mirrors, a, c, d, source.area);
        }
    }
    sink.end_solid();
}

void extract_sphere(const nav_source& source, triangle_sink& sink)
{
    std::vector<lathe_point> profile;
    const float radius = source.size.x;
    for(int i = 0; i <= sphere_rings; ++i)
    {
        const float angle = -0.5f * math::pi<float>() + math::pi<float>() * float(i) / float(sphere_rings);
        profile.push_back({std::cos(angle) * radius, std::sin(angle) * radius});
    }
    profile.front().radius = 0.0f;
    profile.back().radius = 0.0f;
    extract_lathe(source, profile, sink);
}

void extract_capsule(const nav_source& source, triangle_sink& sink)
{
    std::vector<lathe_point> profile;
    const float radius = source.size.x;
    const float half = source.size.y * 0.5f;
    for(int i = 0; i <= capsule_half_rings; ++i)
    {
        const float angle = -0.5f * math::pi<float>() + 0.5f * math::pi<float>() * float(i) / float(capsule_half_rings);
        profile.push_back({std::cos(angle) * radius, -half + std::sin(angle) * radius});
    }
    for(int i = 0; i <= capsule_half_rings; ++i)
    {
        const float angle = 0.5f * math::pi<float>() * float(i) / float(capsule_half_rings);
        profile.push_back({std::cos(angle) * radius, half + std::sin(angle) * radius});
    }
    profile.front().radius = 0.0f;
    profile.back().radius = 0.0f;
    extract_lathe(source, profile, sink);
}

void extract_cylinder(const nav_source& source, triangle_sink& sink)
{
    const float radius = source.size.x;
    const float half = source.size.y * 0.5f;
    extract_lathe(source, {{0.0f, -half}, {radius, -half}, {radius, half}, {0.0f, half}}, sink);
}

/// Adds the triangles of @p mesh_ref placed by @p world, as the physics walks them.
void extract_mesh_triangles(mesh& mesh_ref, const math::mat4& world, uint8_t area, triangle_sink& sink)
{
    const bool mirrors = is_mirroring(world);
    for_each_physics_mesh_geometry(mesh_ref,
                                   math::vec3(0.0f),
                                   [&](physics_mesh_geometry& geometry)
                                   {
                                       const auto& points = geometry.points;
                                       const auto count = int32_t(points.size());
                                       for(size_t t = 0; t + 2 < geometry.indices.size(); t += 3)
                                       {
                                           const int32_t i0 = geometry.indices[t];
                                           int32_t i1 = geometry.indices[t + 1];
                                           int32_t i2 = geometry.indices[t + 2];
                                           if(i0 < 0 || i1 < 0 || i2 < 0 || i0 >= count || i1 >= count || i2 >= count)
                                           {
                                               continue;
                                           }
                                           if(geometry.clockwise)
                                           {
                                               std::swap(i1, i2);
                                           }
                                           sink.add_placed(world,
                                                           mirrors,
                                                           points[size_t(i0)],
                                                           points[size_t(i1)],
                                                           points[size_t(i2)],
                                                           area);
                                       }
                                   });
}

/// Adds @p hull placed by @p world as a closed solid: each face fanned into triangles that face away from its middle.
void extract_hull(const physics_hull& hull, const math::mat4& world, uint8_t area, triangle_sink& sink)
{
    math::vec3 middle(0.0f);
    for(const auto& point : hull.points)
    {
        middle += point;
    }
    middle /= float(hull.points.size());
    const math::mat4 placed = world * math::translate(math::mat4(1.0f), middle);
    const bool mirrors = is_mirroring(world);
    const auto corner = [&](size_t index)
    {
        return hull.points[hull.face_corners[index]] - middle;
    };
    sink.begin_solid();
    size_t first = 0;
    for(const uint8_t size : hull.face_sizes)
    {
        for(size_t k = 1; k + 1 < size; ++k)
        {
            add_convex_triangle(sink, placed, mirrors, corner(first), corner(first + k), corner(first + k + 1), area);
        }
        first += size;
    }
    sink.end_solid();
}

/// Adds the hull of each submesh of @p mesh_ref placed by @p world, as a convex mesh collider makes them.
void extract_mesh_hulls(mesh& mesh_ref, const math::mat4& world, uint8_t area, triangle_sink& sink)
{
    for_each_physics_mesh_hull(mesh_ref,
                               math::vec3(0.0f),
                               [&](const physics_hull& hull)
                               {
                                   extract_hull(hull, world, area, sink);
                               });
}

/// Adds the hull of every standing piece of a destructible that reaches into @p box.
void extract_destructible(const nav_source& source, const math::bbox& box, triangle_sink& sink)
{
    const auto& standing = *source.destructible_pieces;
    const auto& asset = *standing.asset;
    std::vector<math::vec3> points;
    for(const uint32_t p : standing.pieces)
    {
        const auto& piece = asset.pieces[p];
        math::bbox local;
        local.add_point(piece.bounds_min);
        local.add_point(piece.bounds_max);
        const std::size_t end = std::size_t(piece.first_hull_point) + piece.hull_point_count;
        if(!transform_bounds(source.world, local).intersect(box) || end > asset.hull_points.size())
        {
            continue;
        }
        points.assign(asset.hull_points.begin() + std::ptrdiff_t(piece.first_hull_point),
                      asset.hull_points.begin() + std::ptrdiff_t(end));
        const auto hull = make_physics_hull(points);
        if(!hull.empty())
        {
            extract_hull(hull, source.world, source.area, sink);
        }
    }
}

void extract_terrain(const nav_source& source, const math::bbox& box, triangle_sink& sink)
{
    const terrain_data& data = *source.terrain;
    const terrain_layout& layout = data.layout;
    const math::vec3 origin(source.world[3]);
    const float spacing = layout.sample_spacing;
    const auto quads_x = int64_t(layout.get_samples_x()) - 1;
    const auto quads_z = int64_t(layout.get_samples_z()) - 1;
    const int64_t x0 = std::clamp<int64_t>(int64_t(std::floor((box.min.x - origin.x) / spacing)), 0, quads_x);
    const int64_t z0 = std::clamp<int64_t>(int64_t(std::floor((box.min.z - origin.z) / spacing)), 0, quads_z);
    const int64_t x1 = std::clamp<int64_t>(int64_t(std::ceil((box.max.x - origin.x) / spacing)), 0, quads_x);
    const int64_t z1 = std::clamp<int64_t>(int64_t(std::ceil((box.max.z - origin.z) / spacing)), 0, quads_z);
    const auto point = [&](int64_t x, int64_t z)
    {
        const float height = layout.decode_height(data.get_sample(uint32_t(x), uint32_t(z)));
        return origin + math::vec3(float(x) * spacing, height, float(z) * spacing);
    };
    for(int64_t z = z0; z < z1; ++z)
    {
        for(int64_t x = x0; x < x1; ++x)
        {
            if(data.is_hole(uint32_t(x), uint32_t(z)))
            {
                continue;
            }
            // The two triangles the renderer and the physics draw in the quad, wound to face up.
            const math::vec3 p00 = point(x, z);
            const math::vec3 p10 = point(x + 1, z);
            const math::vec3 p01 = point(x, z + 1);
            const math::vec3 p11 = point(x + 1, z + 1);
            sink.add(p00, p01, p10, source.area);
            sink.add(p11, p10, p01, source.area);
        }
    }
}

void extract_foliage(const nav_source& source, const math::bbox& box, triangle_sink& sink)
{
    const nav_foliage_plants& plants = *source.foliage;
    const foliage_store& store = *plants.store;
    // The plants that meet the box stand in it grown by their reach. Seen from the component, whose axes may lean or not
    // be at right angles, that box covers the ground as far as its farthest corner lies from its centre across it.
    const math::mat4 to_local = glm::inverse(source.world);
    const math::vec3 local_centre(to_local * math::vec4(box.get_center(), 1.0f));
    math::mat4 to_ground = to_local;
    to_ground[0].y = to_ground[1].y = to_ground[2].y = 0.0f;
    const float radius =
        math::get_placed_box_radius(to_ground, box.get_extents() + math::vec3(get_nav_plant_reach(plants, source.world)));
    if(!std::isfinite(radius))
    {
        // A component scaled flat has no inverse: its plants block nothing, as they collide with nothing.
        return;
    }
    const std::unordered_set<uint32_t>* hidden = plants.hidden.empty() ? nullptr : &plants.hidden;
    std::vector<std::unique_ptr<physics_hull>> hulls(plants.shapes.size());
    const auto& cells = store.get_cells();
    for(const size_t cell_index : foliage_cells_near(store, local_centre, radius))
    {
        const auto& cell = cells[cell_index];
        for(const auto& instance : cell.instances)
        {
            if(instance.type >= plants.shapes.size() || !is_foliage_plant_kept(instance.id, plants.density, hidden))
            {
                continue;
            }
            const auto& shape = plants.shapes[instance.type];
            if(shape.kind == foliage_collision::none)
            {
                continue;
            }
            const auto plant = foliage_to_world(source.world, store.decode(cell, instance));
            const math::mat4 matrix = get_foliage_plant_matrix(plant);
            if(shape.kind == foliage_collision::trunk)
            {
                nav_source trunk;
                trunk.kind = nav_source_kind::box;
                trunk.area = source.area;
                trunk.size = shape.trunk.get_dimensions();
                trunk.world = matrix * math::translate(math::mat4(1.0f), shape.trunk.get_center());
                if(transform_bounds(trunk.world, math::bbox(-trunk.size * 0.5f, trunk.size * 0.5f)).intersect(box))
                {
                    extract_box(trunk, sink);
                }
            }
            else if(const auto& hull_mesh = plants.hull_meshes[instance.type])
            {
                if(transform_bounds(matrix, hull_mesh->get_bounds()).intersect(box))
                {
                    // The hull the physics makes of the mesh's hull points, once per plant type in this extraction.
                    auto& hull = hulls[instance.type];
                    if(!hull)
                    {
                        hull = std::make_unique<physics_hull>(make_physics_hull(hull_mesh->get_hull_points()));
                    }
                    if(!hull->empty())
                    {
                        extract_hull(*hull, matrix, source.area, sink);
                    }
                }
            }
        }
    }
}
/// The nearest Nav Area on @p entity or its parents that marks or leaves out geometry; null without one.
auto find_geometry_area(entt::handle entity) -> const nav_area_component*
{
    for(int depth = 0; entity && depth < 256; ++depth)
    {
        if(const auto* area = entity.try_get<nav_area_component>(); area != nullptr && area->mode != nav_area_mode::mark_volume)
        {
            return area;
        }
        const auto* transform = entity.try_get<transform_component>();
        if(transform == nullptr)
        {
            break;
        }
        entity = transform->get_parent();
    }
    return nullptr;
}

/// Whether @p entity or one of its parents is a Nav Obstacle: it moves, and its obstacle stands in for its geometry.
auto is_under_nav_obstacle(entt::handle entity) -> bool
{
    for(int depth = 0; entity && depth < 256; ++depth)
    {
        if(entity.all_of<nav_obstacle_component>())
        {
            return true;
        }
        const auto* transform = entity.try_get<transform_component>();
        if(transform == nullptr)
        {
            break;
        }
        entity = transform->get_parent();
    }
    return false;
}
} // namespace

auto get_nav_entity_uuid(entt::const_handle entity) -> hpp::uuid
{
    if(const auto* id = entity.try_get<id_component>(); id != nullptr && !id->id.is_nil())
    {
        return id->id;
    }
    std::array<uint8_t, 16> bytes{};
    const auto value = uint32_t(entt::to_integral(entity.entity()));
    for(size_t i = 0; i < sizeof(value); ++i)
    {
        bytes[i] = uint8_t(value >> (8u * i));
    }
    return hpp::uuid(bytes);
}

auto get_nav_body_matrix(const transform_component& transform, bool autoscaled) -> math::mat4
{
    math::mat4 matrix = math::translate(math::mat4(1.0f), transform.get_position_global());
    matrix = matrix * math::mat4_cast(transform.get_rotation_global());
    if(autoscaled)
    {
        matrix = math::scale(matrix, transform.get_scale_global());
    }
    return matrix;
}

auto gather_nav_sources(entt::handle entity, const nav_gather_settings& settings, std::vector<nav_source>& out)
    -> nav_gather_result
{
    nav_gather_result result;
    if(!entity || !entity.all_of<active_component>() || !is_on_layers(entity, settings.include_layers) ||
       is_under_nav_obstacle(entity))
    {
        return result;
    }
    const size_t first = out.size();
    // A destructible is both its collision and what is drawn: its pieces stand in for its model.
    const bool is_destructible = entity.all_of<destructible_component>();
    if(is_destructible)
    {
        result.pending += gather_destructible_source(entity, settings.wait_for_assets, out);
    }
    if(settings.geometry != nav_geometry::render_meshes)
    {
        result.pending += gather_physics_sources(entity, settings.wait_for_assets, out);
        result.pending += gather_terrain_source(entity, out);
        result.pending += gather_foliage_source(entity, settings.wait_for_assets, out);
    }
    if(settings.geometry != nav_geometry::colliders && !is_destructible)
    {
        result.pending += gather_model_source(entity, settings.wait_for_assets, out);
    }
    if(out.size() == first)
    {
        return result;
    }
    uint8_t area = nav_area::walkable;
    uint32_t area_agent_types = ~0u;
    uint32_t agent_types = ~0u;
    if(const auto* modifier = find_geometry_area(entity))
    {
        if(modifier->mode == nav_area_mode::leave_out)
        {
            agent_types = ~modifier->agent_types.bits;
        }
        else
        {
            area = modifier->area.index;
            area_agent_types = modifier->agent_types.bits;
        }
    }
    if(agent_types == 0)
    {
        out.resize(first);
        return result;
    }
    const hpp::uuid id = get_nav_entity_uuid(entity);
    for(size_t i = first; i < out.size(); ++i)
    {
        auto& source = out[i];
        source.entity = id;
        source.part = uint32_t(i - first);
        source.area = area;
        source.area_agent_types = area_agent_types;
        source.agent_types = agent_types;
        source.hash = mix_nav_value(hash_source_basics(source), source.hash);
    }
    return result;
}

nav_source_index::nav_source_index(float cell_size) : cell_size_(cell_size > 0.0f ? cell_size : NAV_DEFAULT_TILE_SIZE)
{
}

void nav_source_index::set(const hpp::uuid& entity, std::vector<nav_source> sources)
{
    remove(entity);
    if(sources.empty())
    {
        return;
    }
    entry item;
    for(const auto& source : sources)
    {
        if(source.bounds.is_populated())
        {
            item.bounds.add_point(source.bounds.min);
            item.bounds.add_point(source.bounds.max);
        }
    }
    item.sources = std::move(sources);
    if(item.bounds.is_populated())
    {
        item.x0 = int32_t(std::floor(item.bounds.min.x / cell_size_));
        item.z0 = int32_t(std::floor(item.bounds.min.z / cell_size_));
        item.x1 = int32_t(std::floor(item.bounds.max.x / cell_size_));
        item.z1 = int32_t(std::floor(item.bounds.max.z / cell_size_));
    }
    const auto inserted = entries_.emplace(entity, std::move(item));
    link(entity, inserted.first->second);
}

void nav_source_index::remove(const hpp::uuid& entity)
{
    const auto found = entries_.find(entity);
    if(found == entries_.end())
    {
        return;
    }
    unlink(entity, found->second);
    entries_.erase(found);
}

void nav_source_index::clear()
{
    entries_.clear();
    cells_.clear();
}

auto nav_source_index::get_entity_count() const -> size_t
{
    return entries_.size();
}

auto nav_source_index::get_total_bounds() const -> math::bbox
{
    math::bbox bounds;
    for(const auto& [entity, item] : entries_)
    {
        if(item.bounds.is_populated())
        {
            bounds.add_point(item.bounds.min);
            bounds.add_point(item.bounds.max);
        }
    }
    return bounds;
}

auto nav_source_index::get_bounds(const hpp::uuid& entity) const -> math::bbox
{
    const auto found = entries_.find(entity);
    return found != entries_.end() ? found->second.bounds : math::bbox();
}

auto nav_source_index::query(const math::bbox& box) const -> std::vector<nav_source>
{
    std::vector<hpp::uuid> found;
    const auto x0 = int32_t(std::floor(box.min.x / cell_size_));
    const auto z0 = int32_t(std::floor(box.min.z / cell_size_));
    const auto x1 = int32_t(std::floor(box.max.x / cell_size_));
    const auto z1 = int32_t(std::floor(box.max.z / cell_size_));
    for(int32_t z = z0; z <= z1; ++z)
    {
        for(int32_t x = x0; x <= x1; ++x)
        {
            const auto cell = cells_.find({x, z});
            if(cell != cells_.end())
            {
                found.insert(found.end(), cell->second.begin(), cell->second.end());
            }
        }
    }
    std::sort(found.begin(), found.end());
    found.erase(std::unique(found.begin(), found.end()), found.end());

    std::vector<nav_source> sources;
    for(const auto& entity : found)
    {
        for(const auto& source : entries_.at(entity).sources)
        {
            if(source.bounds.is_populated() && source.bounds.intersect(box))
            {
                sources.push_back(source);
            }
        }
    }
    return sources;
}

auto nav_source_index::get_hash() const -> uint64_t
{
    uint64_t hash = mix_nav_value(0, uint64_t(entries_.size()));
    for(const auto& [entity, item] : entries_)
    {
        hash = mix_nav_value(hash, hash_nav_sources(item.sources));
    }
    return hash;
}

void nav_source_index::link(const hpp::uuid& entity, const entry& item)
{
    for(int32_t z = item.z0; z <= item.z1; ++z)
    {
        for(int32_t x = item.x0; x <= item.x1; ++x)
        {
            cells_[{x, z}].push_back(entity);
        }
    }
}

void nav_source_index::unlink(const hpp::uuid& entity, const entry& item)
{
    for(int32_t z = item.z0; z <= item.z1; ++z)
    {
        for(int32_t x = item.x0; x <= item.x1; ++x)
        {
            const auto cell = cells_.find({x, z});
            if(cell == cells_.end())
            {
                continue;
            }
            auto& list = cell->second;
            list.erase(std::remove(list.begin(), list.end(), entity), list.end());
            if(list.empty())
            {
                cells_.erase(cell);
            }
        }
    }
}

void gather_nav_collider_shapes(entt::handle entity, std::vector<nav_source>& out)
{
    gather_physics_sources(entity, false, out, true);
}

auto gather_registry_nav_sources(entt::registry& registry,
                                 const nav_gather_settings& settings,
                                 nav_source_index& index,
                                 std::vector<math::vec3>* pending_at) -> uint32_t
{
    index.clear();
    uint32_t pending = 0;
    std::vector<nav_source> sources;
    for(const auto entity : registry.view<transform_component>())
    {
        sources.clear();
        const entt::handle handle(registry, entity);
        const uint32_t waiting = gather_nav_sources(handle, settings, sources).pending;
        pending += waiting;
        if(waiting > 0 && pending_at != nullptr)
        {
            pending_at->push_back(math::vec3(handle.get<transform_component>().get_position_global()));
        }
        if(!sources.empty())
        {
            const hpp::uuid id = sources.front().entity;
            index.set(id, std::move(sources));
            sources = {};
        }
    }
    return pending;
}

auto select_nav_sources_for(std::vector<nav_source> sources, uint32_t agent_type) -> std::vector<nav_source>
{
    const uint32_t bit = agent_type < 32 ? 1u << agent_type : 0u;
    sources.erase(std::remove_if(sources.begin(),
                                 sources.end(),
                                 [bit](const nav_source& source)
                                 {
                                     return (source.agent_types & bit) == 0;
                                 }),
                  sources.end());
    for(auto& source : sources)
    {
        if((source.area_agent_types & bit) == 0)
        {
            source.area = nav_area::walkable;
        }
    }
    return sources;
}

auto hash_nav_sources(const std::vector<nav_source>& sources) -> uint64_t
{
    uint64_t hash = mix_nav_value(0, uint64_t(sources.size()));
    for(const auto& source : sources)
    {
        const auto id = source.entity.as_array();
        hash = mix_nav_hash(hash, id.data(), id.size());
        hash = mix_nav_value(hash, source.part);
        hash = mix_nav_value(hash, source.hash);
    }
    return hash;
}

void nav_triangles::clear()
{
    vertices.clear();
    indices.clear();
    areas.clear();
    solids.clear();
}

void extract_nav_triangles(const std::vector<nav_source>& sources, const math::bbox& box, nav_triangles& out)
{
    triangle_sink sink(out, box);
    for(const auto& source : sources)
    {
        switch(source.kind)
        {
            case nav_source_kind::box:
                extract_box(source, sink);
                break;
            case nav_source_kind::sphere:
                extract_sphere(source, sink);
                break;
            case nav_source_kind::capsule:
                extract_capsule(source, sink);
                break;
            case nav_source_kind::cylinder:
                extract_cylinder(source, sink);
                break;
            case nav_source_kind::mesh:
                if(source.mesh_data)
                {
                    extract_mesh_triangles(*source.mesh_data, source.world, source.area, sink);
                }
                break;
            case nav_source_kind::terrain:
                if(source.terrain)
                {
                    extract_terrain(source, box, sink);
                }
                break;
            case nav_source_kind::foliage:
                if(source.foliage && source.foliage->store)
                {
                    extract_foliage(source, box, sink);
                }
                break;
            case nav_source_kind::convex_mesh:
                if(source.mesh_data)
                {
                    extract_mesh_hulls(*source.mesh_data, source.world, source.area, sink);
                }
                break;
            case nav_source_kind::destructible:
                if(source.destructible_pieces && source.destructible_pieces->asset)
                {
                    extract_destructible(source, box, sink);
                }
                break;
        }
    }
}

} // namespace unravel
