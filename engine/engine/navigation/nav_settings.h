#pragma once
#include <engine/engine_export.h>

#include <hpp/optional.hpp>
#include <hpp/string_view.hpp>
#include <math/math.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace rtti
{
struct context;
}

namespace unravel
{

/// The side of a navigation tile, in metres, unless the project sets another: every tile of every agent type, volume
/// and scene is a square of this size on one grid anchored at the world origin.
constexpr float NAV_DEFAULT_TILE_SIZE = 16.0f;

/// The most areas a project defines; an area is stored in 6 bits of a polygon, and its index in a 32-bit mask.
constexpr uint32_t NAV_MAX_AREAS = 32;

/// The built-in areas, by index. A project's own areas follow them.
namespace nav_area
{
/// Ground an agent walks at the plain cost.
constexpr uint8_t walkable = 0;
/// Ground left out of the mesh: nothing walks there.
constexpr uint8_t not_walkable = 1;
/// The area of jump and drop links.
constexpr uint8_t jump = 2;
} // namespace nav_area

/// A kind of ground of the project's Navigation settings: what walking it costs and how the navigation overlay
/// draws it.
struct nav_area_type
{
    std::string name = "Area";
    /// What a metre of it costs a path, against 1 for plain ground: a path takes the cheapest way.
    float cost = 1.0f;
    /// The colour of its polygons in the navigation overlay.
    math::color color{0.2f, 0.6f, 1.0f, 1.0f};

    friend auto operator==(const nav_area_type& lhs, const nav_area_type& rhs) -> bool = default;
};

/// The built-in areas, in their places (nav_area): Walkable, Not Walkable and Jump.
ENGINE_EXPORT auto get_builtin_nav_areas() -> std::vector<nav_area_type>;

/// The areas of the project's Navigation settings, or the built-in ones when it has none: as the settings hold them
/// until they change.
ENGINE_EXPORT auto get_project_nav_areas(rtti::context& ctx) -> const std::vector<nav_area_type>&;

/// The colour of area @p area in @p areas; grey for an area the list does not hold.
ENGINE_EXPORT auto get_nav_area_color(const std::vector<nav_area_type>& areas, uint32_t area) -> math::color;

/// The name of area @p area in @p areas; "Area" and its number for an area the list does not hold.
ENGINE_EXPORT auto get_nav_area_name(const std::vector<nav_area_type>& areas, uint32_t area) -> std::string;

/// What an agent does on a link, between its ends.
enum class nav_link_traversal : uint8_t
{
    /// Walks across, in a straight line.
    walk,
    /// Jumps across, in an arc.
    jump,
    /// Steps off and falls.
    drop,
    /// Climbs at half its speed: a ladder or a wall.
    climb,
    /// Is at the other end at once.
    teleport,
    /// Stops at the start until its script says it crossed: a door that opens, a lever, a vault animation.
    custom,
};

/// The polygon flags of the meshes: the walkable bit, and a link's traversal in the bits from NAV_POLY_TRAVERSAL_SHIFT.
constexpr uint16_t NAV_POLY_FLAG_WALK = 0x01;
constexpr uint16_t NAV_POLY_TRAVERSAL_SHIFT = 8;
constexpr uint16_t NAV_POLY_TRAVERSAL_MASK = 0x0f00;

/// The cheapest a metre counts for when a search scales its costs: a free area still costs it a little.
constexpr float NAV_MIN_SEARCH_COST = 0.01f;

/// The agent types a volume or an area is for: bit i is the project's agent type i.
struct nav_agent_type_mask
{
    uint32_t bits = ~0u;

    auto has(uint32_t index) const -> bool
    {
        return index < 32 && (bits & (1u << index)) != 0;
    }
    friend auto operator==(const nav_agent_type_mask& lhs, const nav_agent_type_mask& rhs) -> bool = default;
};

/// One of the project's agent types, by its place in the Navigation settings' list.
struct nav_agent_type_ref
{
    uint32_t index = 0;

    friend auto operator==(const nav_agent_type_ref& lhs, const nav_agent_type_ref& rhs) -> bool = default;
};

/// One of the project's areas, by its place in the Navigation settings' list (nav_area).
struct nav_area_ref
{
    uint8_t index = nav_area::not_walkable;

    friend auto operator==(const nav_area_ref& lhs, const nav_area_ref& rhs) -> bool = default;
};

/// When a volume's tiles are built.
enum class nav_bake : uint8_t
{
    /// Ahead of time, in edit mode as the scene changes: the mesh ships in the deploy's compiled cache.
    ahead_of_time,
    /// While the game plays, when it asks (a level it makes as it goes): nothing ships.
    in_game,
};

/// How finely a volume's tiles sample the ground, as a share of its agent type's radius: the voxel size.
enum class nav_detail : uint8_t
{
    /// Radius / 2: the fastest builds, corners cut by up to half a radius.
    coarse,
    /// Radius / 3.
    standard,
    /// Radius / 4: the slowest builds and the most polygons, for narrow gaps.
    fine,
};

/// Which geometry a volume builds its tiles from.
enum class nav_geometry : uint8_t
{
    /// The colliders of static and kinematic bodies, terrains and colliding foliage: where characters can walk.
    colliders,
    /// The meshes of models, whether or not they collide.
    render_meshes,
    /// Both.
    both,
};

/// What a volume rebuilds while the game plays.
enum class nav_runtime_updates : uint8_t
{
    /// Nothing: its tiles stay as baked, and obstacles are only steered around.
    off,
    /// Obstacles and areas: the tiles under them rebuild from the voxel cache.
    obstacles,
    /// Obstacles, areas and static colliders added, moved or removed in play.
    geometry,
};

/// A tile's place on the world grid: it covers x * tile size to (x + 1) * tile size across x, and likewise z.
struct nav_tile_coord
{
    int32_t x = 0;
    int32_t z = 0;

    friend auto operator==(const nav_tile_coord& lhs, const nav_tile_coord& rhs) -> bool = default;
    friend auto operator<(const nav_tile_coord& lhs, const nav_tile_coord& rhs) -> bool
    {
        return lhs.z != rhs.z ? lhs.z < rhs.z : lhs.x < rhs.x;
    }
};

/**
 * @struct nav_agent_type
 * @brief A size class of walker. Each type has a navigation mesh of its own, built for its size.
 */
struct nav_agent_type
{
    std::string name = "Humanoid";
    /// How far the mesh keeps from walls, in metres.
    float radius = 0.4f;
    /// The least clearance under a ceiling, in metres.
    float height = 1.8f;
    /// The highest step walked up or down without a link, in metres.
    float step_height = 0.4f;
    /// The steepest ground walked, in degrees.
    float max_slope = 45.0f;
    /// Whether the tile builds add links where the walker can drop off a ledge or jump a gap.
    bool generate_links = false;
    /// The deepest drop a generated link makes, in metres.
    float max_drop = 2.0f;
    /// The widest gap a generated link jumps, in metres; 0 for none.
    float max_jump = 1.5f;

    friend auto operator==(const nav_agent_type& lhs, const nav_agent_type& rhs) -> bool = default;
};

/// The project's agent types and tile size, as the world takes them: one default agent type when the list is empty.
struct nav_project_settings
{
    std::vector<nav_agent_type> agent_types;
    float tile_size = NAV_DEFAULT_TILE_SIZE;
    /// What a metre of each area costs, by area.
    std::vector<float> area_costs;
};

/// The project's agent types, tile size and area costs from its Navigation settings.
ENGINE_EXPORT auto get_nav_project_settings(rtti::context& ctx) -> nav_project_settings;

/// The project's tile size from its Navigation settings; the default when it has none.
ENGINE_EXPORT auto get_nav_project_tile_size(rtti::context& ctx) -> float;

/// The place in @p types of the agent type named @p name; none when no type has that name.
ENGINE_EXPORT auto find_nav_agent_type(const std::vector<nav_agent_type>& types, hpp::string_view name)
    -> hpp::optional<uint32_t>;

/**
 * @struct nav_build_config
 * @brief What a tile build needs, all derived from an agent type, a detail and the tile size: nothing in it is set by
 * hand.
 *
 * The voxel size divides the tile size exactly, so every tile's cells line up with its neighbours' across volumes and
 * scenes, and borders stitch.
 */
struct nav_build_config
{
    /// The tile's side in metres, and in voxels.
    float tile_size = NAV_DEFAULT_TILE_SIZE;
    int tile_cells = 0;
    /// Voxel size across x and z, and along y, in metres.
    float cell_size = 0.0f;
    float cell_height = 0.0f;
    /// Voxels past each side of the tile that the build reads, so the edges agree with the neighbours'.
    int border_cells = 0;
    /// The agent in voxels: clearance, step and radius.
    int walkable_height = 0;
    int walkable_climb = 0;
    int walkable_radius = 0;
    /// Degrees.
    float walkable_slope = 45.0f;
    /// The agent in metres, as the tiles record it.
    float agent_height = 0.0f;
    float agent_radius = 0.0f;
    float agent_climb = 0.0f;
    /// Contour simplification: the longest edge along a wall (voxels) and the furthest a simplified edge strays
    /// (voxels).
    int max_edge_length = 0;
    float max_simplification_error = 1.3f;
    /// Regions smaller than this many voxels are dropped (pebbles, table tops); smaller than the merge size are
    /// merged into a neighbour.
    int min_region_area = 0;
    int merge_region_area = 0;
    /// The detail mesh's sampling distance and its largest height error, in metres.
    float detail_sample_distance = 0.0f;
    float detail_sample_max_error = 0.0f;
    /// The most vertices of a polygon.
    int max_vertices_per_polygon = 6;
    /// Generated links: whether the build adds them, the deepest drop and the widest gap, in metres.
    bool generate_links = false;
    float max_drop = 0.0f;
    float max_jump = 0.0f;

    friend auto operator==(const nav_build_config& lhs, const nav_build_config& rhs) -> bool = default;

    /// The tile's square plus its border, across x and z, for the y range @p min_y to @p max_y.
    auto get_tile_bounds(const nav_tile_coord& coord, float min_y, float max_y) const -> math::bbox;

    /// The tile's square alone.
    auto get_tile_square(const nav_tile_coord& coord, float min_y, float max_y) const -> math::bbox;
};

/// The build config of @p agent at @p detail on tiles of @p tile_size metres.
ENGINE_EXPORT auto make_nav_build_config(const nav_agent_type& agent, nav_detail detail, float tile_size)
    -> nav_build_config;

/// A content hash of @p config: tiles built with configs of different hashes do not belong in one file.
ENGINE_EXPORT auto hash_nav_build_config(const nav_build_config& config) -> uint64_t;

/// The tiles a box meets, across x and z, both ends included; empty when the last comes before the first.
struct nav_tile_range
{
    int32_t x0 = 0;
    int32_t z0 = 0;
    int32_t x1 = -1;
    int32_t z1 = -1;

    auto is_empty() const -> bool
    {
        return x1 < x0 || z1 < z0;
    }

    auto contains(const nav_tile_coord& coord) const -> bool
    {
        return coord.x >= x0 && coord.x <= x1 && coord.z >= z0 && coord.z <= z1;
    }
};

/// Two grid indices packed in one number: a tile's place, or a cell's.
inline auto pack_nav_cell(int32_t x, int32_t z) -> uint64_t
{
    return (uint64_t(uint32_t(x)) << 32u) | uint64_t(uint32_t(z));
}

/// The tile that holds @p point on tiles of @p tile_size metres.
ENGINE_EXPORT auto get_nav_tile_at(const math::vec3& point, float tile_size) -> nav_tile_coord;

/// The tiles whose squares @p bounds meets, across x and z, on tiles of @p tile_size metres: a box that ends exactly on
/// a tile edge does not reach into the next tile.
ENGINE_EXPORT auto get_nav_tile_range(const math::bbox& bounds, float tile_size) -> nav_tile_range;

/// The tiles whose squares @p bounds meets, across x and z, on tiles of @p tile_size metres.
ENGINE_EXPORT auto get_nav_tiles_in(const math::bbox& bounds, float tile_size) -> std::vector<nav_tile_coord>;

/// The Recast area id of the project's area @p area: 0 (nothing walks) for Not Walkable, the index plus one otherwise.
ENGINE_EXPORT auto to_recast_area(uint8_t area) -> uint8_t;

/// The project's area of Recast area id @p area_id (to_recast_area's inverse).
ENGINE_EXPORT auto from_recast_area(uint8_t area_id) -> uint8_t;

} // namespace unravel

namespace std
{
template<>
struct hash<unravel::nav_tile_coord>
{
    auto operator()(const unravel::nav_tile_coord& coord) const noexcept -> size_t
    {
        return std::hash<uint64_t>{}(unravel::pack_nav_cell(coord.x, coord.z));
    }
};
} // namespace std
