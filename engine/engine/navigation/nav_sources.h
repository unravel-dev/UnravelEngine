#pragma once
#include <engine/engine_export.h>

#include <engine/foliage/foliage_collision.h>
#include <engine/layers/layer_mask.h>
#include <engine/navigation/nav_settings.h>

#include <entt/entity/fwd.hpp>
#include <hpp/uuid.hpp>
#include <math/math.h>

#include <cstdint>
#include <map>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace unravel
{
class mesh;
class destructible;
class foliage_store;
class terrain_data;
class transform_component;

/// What a navigation source is made of.
enum class nav_source_kind : uint8_t
{
    box,
    sphere,
    capsule,
    cylinder,
    /// A concave mesh collider, or a model's mesh: its triangles.
    mesh,
    /// A terrain's heights, its holes left out.
    terrain,
    /// The plants of a Foliage component that collide.
    foliage,
    /// A convex mesh collider: the hull the physics makes of each submesh, a closed solid.
    convex_mesh,
    /// The pieces of a destructible that stand where it was placed: the hull of each, a closed solid.
    destructible,
};

/// The plants of a Foliage component as a navigation source reads them: the shapes and hull meshes by palette index,
/// and which plants are kept.
struct nav_foliage_plants
{
    std::shared_ptr<const foliage_store> store;
    std::vector<foliage_collision_shape> shapes;
    /// The loaded mesh of each palette entry whose plants collide by their hull; null for the others.
    std::vector<std::shared_ptr<mesh>> hull_meshes;
    float density = 1.0f;
    /// The hidden plants; empty for none.
    std::unordered_set<uint32_t> hidden;
};

/// The pieces of a destructible a navigation source reads: all of them while it is whole, then those of the part that
/// stands where it was placed.
struct nav_destructible_pieces
{
    std::shared_ptr<const destructible> asset;
    std::vector<uint32_t> pieces;
};

/**
 * @struct nav_source
 * @brief One piece of geometry a navigation tile is built from: what it is, where it is and what it holds.
 *
 * Holds references to immutable data (a loaded mesh, a published terrain bake, a foliage store) and copies of the
 * rest, so a worker extracts its triangles while the scene goes on changing.
 */
struct nav_source
{
    /// The entity it belongs to and its index among that entity's sources: the order every build reads sources in.
    hpp::uuid entity;
    uint32_t part = 0;
    nav_source_kind kind = nav_source_kind::box;
    /// The project's area of the ground it makes for the agent types of area_agent_types (nav_area); the others' ground
    /// is Walkable.
    uint8_t area = nav_area::walkable;
    uint32_t area_agent_types = ~0u;
    /// The agent types whose meshes it is in: a Nav Area that leaves it out clears the bits of the types it is for.
    uint32_t agent_types = ~0u;
    /// From the shape's space to world. Primitives are unit shapes in that space, scaled by size.
    math::mat4 world{1.0f};
    /// Box: the full size along each axis. Sphere: the radius in x. Capsule and cylinder: the radius in x and the
    /// length along the local y axis in y (between the sphere centres for a capsule).
    math::vec3 size{1.0f};
    std::shared_ptr<mesh> mesh_data;
    std::shared_ptr<const terrain_data> terrain;
    std::shared_ptr<const nav_foliage_plants> foliage;
    std::shared_ptr<const nav_destructible_pieces> destructible_pieces;
    /// Where it reaches, in world space.
    math::bbox bounds;
    /// A content hash of everything above that changes its triangles.
    uint64_t hash = 0;
};

/// Which of an entity's components count as navigation geometry.
struct nav_gather_settings
{
    nav_geometry geometry = nav_geometry::colliders;
    /// Entities on none of these layers are left out.
    layer_mask include_layers{layer_reserved::everything_layer};
    /// Waits for the assets the sources need rather than leaving them out as pending: what a deploy's cook does,
    /// off the frame.
    bool wait_for_assets = false;
};

/// What gathering an entity found.
struct nav_gather_result
{
    /// Sources not added because an asset they need is still loading: gather the entity again once it loaded.
    uint32_t pending = 0;
};

/// The id of @p entity, or a number made from its handle for an entity without one.
ENGINE_EXPORT auto get_nav_entity_uuid(entt::const_handle entity) -> hpp::uuid;

/// The matrix of a body: its world place and turn, and with @p autoscaled its entity's scale.
ENGINE_EXPORT auto get_nav_body_matrix(const transform_component& transform, bool autoscaled) -> math::mat4;

/**
 * @brief Appends the navigation sources of @p entity's own components (not its children's) to @p out: the colliders of
 * a static or kinematic body that is not a sensor, a baked terrain, the plants of a Foliage component that collide, and
 * with Render Meshes or Both, a static model's mesh. An inactive entity, or one on none of the included layers, has
 * none. The nearest Nav Area on the entity or its parents in Mark Geometry or Leave Out mode sets their area or leaves
 * them out. An entity under a Nav Obstacle (on it or a parent) has none: the obstacle stands in for it. Main thread: it
 * reads the components.
 */
ENGINE_EXPORT auto gather_nav_sources(entt::handle entity, const nav_gather_settings& settings, std::vector<nav_source>& out)
    -> nav_gather_result;

/**
 * @brief Appends the colliders of @p entity's body, whatever its type, that is not a sensor: the shapes a Nav Obstacle
 * of the From Collider shape blocks. A mesh collider still loading is left out. Main thread: it reads the components.
 */
ENGINE_EXPORT void gather_nav_collider_shapes(entt::handle entity, std::vector<nav_source>& out);

/**
 * @class nav_source_index
 * @brief The navigation sources of a scene, by entity, with a grid that finds the ones a tile reads in microseconds.
 *
 * The main thread keeps it current and lists a tile's sources (query); a worker turns them into triangles
 * (extract_nav_triangles).
 */
class ENGINE_EXPORT nav_source_index
{
public:
    explicit nav_source_index(float cell_size = NAV_DEFAULT_TILE_SIZE);

    /// Sets the sources of @p entity, replacing what it had; none removes it.
    void set(const hpp::uuid& entity, std::vector<nav_source> sources);
    void remove(const hpp::uuid& entity);
    void clear();

    /// How many entities have sources.
    auto get_entity_count() const -> size_t;

    /// What @p entity's sources reach; an empty box for an entity without sources.
    auto get_bounds(const hpp::uuid& entity) const -> math::bbox;

    /// What every source reaches; an empty box without sources.
    auto get_total_bounds() const -> math::bbox;

    /// The sources whose bounds meet @p box, sorted by entity and part, so every build reads them in one order.
    auto query(const math::bbox& box) const -> std::vector<nav_source>;

    /// A hash of every source, in entity order: alike, every query answers alike.
    auto get_hash() const -> uint64_t;

private:
    struct entry
    {
        std::vector<nav_source> sources;
        math::bbox bounds;
        int32_t x0 = 0;
        int32_t z0 = 0;
        int32_t x1 = -1;
        int32_t z1 = -1;
    };

    void link(const hpp::uuid& entity, const entry& item);
    void unlink(const hpp::uuid& entity, const entry& item);

    float cell_size_ = NAV_DEFAULT_TILE_SIZE;
    std::map<hpp::uuid, entry> entries_;
    /// The entities whose bounds meet each grid cell.
    std::unordered_map<nav_tile_coord, std::vector<hpp::uuid>> cells_;
};

/// Replaces @p index's content with the sources of every entity of @p registry. Returns how many sources are still
/// loading; @p pending_at, when given, receives the world position of each entity that waits for one.
ENGINE_EXPORT auto gather_registry_nav_sources(entt::registry& registry,
                                               const nav_gather_settings& settings,
                                               nav_source_index& index,
                                               std::vector<math::vec3>* pending_at = nullptr) -> uint32_t;

/// A content hash of @p sources, in their order: a tile whose sources hash alike builds alike.
ENGINE_EXPORT auto hash_nav_sources(const std::vector<nav_source>& sources) -> uint64_t;

/// The sources of @p sources in agent type @p agent_type's mesh, each with the area it makes for that type.
ENGINE_EXPORT auto select_nav_sources_for(std::vector<nav_source> sources, uint32_t agent_type) -> std::vector<nav_source>;

/// A closed convex solid of a tile's sources (a primitive collider, a convex mesh collider's hull, a plant's trunk or
/// hull): the voxels inside it are filled, so
/// the space within it is never ground.
struct nav_solid
{
    /// Its faces' planes in world space, facing out: a point p is inside when dot(xyz, p) + w <= 0 for every one.
    std::vector<math::vec4> planes;
    /// What it reaches, in world space.
    math::bbox bounds;
};

/// World-space triangles for a tile build, with the project's area of each.
struct nav_triangles
{
    /// x, y, z per vertex.
    std::vector<float> vertices;
    /// Three vertex indices per triangle, each wound so the cross product of (b - a) and (c - a) points out of the
    /// solid it bounds.
    std::vector<int32_t> indices;
    std::vector<uint8_t> areas;
    /// The closed convex solids among the triangles' sources, that meet the tile.
    std::vector<nav_solid> solids;

    void clear();
    auto get_triangle_count() const -> size_t
    {
        return areas.size();
    }
    auto get_vertex_count() const -> size_t
    {
        return vertices.size() / 3;
    }
};

/**
 * @brief Appends the triangles of @p sources that meet @p box to @p out, in world space: primitives tessellated, meshes
 * walked as the physics walks them, the terrain's quads inside the box without its holes, and the collision shapes of
 * the plants that stand in it. Safe on any thread: it reads only what the sources hold.
 */
ENGINE_EXPORT void extract_nav_triangles(const std::vector<nav_source>& sources, const math::bbox& box, nav_triangles& out);

} // namespace unravel
