#pragma once
#include <engine/engine_export.h>

#include <engine/navigation/nav_data.h>
#include <engine/navigation/nav_settings.h>
#include <engine/navigation/nav_sources.h>
#include <engine/navigation/nav_tile_builder.h>

#include <entt/entity/entity.hpp>
#include <entt/entity/fwd.hpp>
#include <hpp/uuid.hpp>
#include <math/math.h>

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace unravel
{

/// A Nav Mesh Volume as the builds read it, copied from its component.
struct nav_volume_info
{
    /// Who its tiles belong to in the nav world (get_nav_volume_owner).
    uint64_t owner = 0;
    hpp::uuid id;
    /// Its entity in the registry it was read from.
    entt::entity entity = entt::null;
    /// Its entity's name, for messages.
    std::string name;
    /// The box in world space, before it snaps to tiles.
    math::bbox bounds;
    nav_gather_settings gather;
    nav_detail detail = nav_detail::standard;
    nav_bake bake = nav_bake::ahead_of_time;
    nav_runtime_updates runtime_updates = nav_runtime_updates::obstacles;
    nav_agent_type_mask agent_types;
    /// The bake key its component holds.
    uint64_t bake_key = 0;
};

/// The owner of the tiles of the volume with id @p id: the same number in every session, never 0.
ENGINE_EXPORT auto get_nav_volume_owner(const hpp::uuid& id) -> uint64_t;

/// @p volume's Nav Mesh Volume as the builds read it; @p volume has the component.
ENGINE_EXPORT auto get_nav_volume_info(entt::const_handle volume) -> nav_volume_info;

/// The volumes of @p volumes whose meshes are built where @p bake says.
ENGINE_EXPORT auto get_nav_volumes_baked(const std::vector<nav_volume_info>& volumes, nav_bake bake)
    -> std::vector<nav_volume_info>;

/// The Nav Mesh Volumes of active entities of @p registry, by id.
ENGINE_EXPORT auto get_nav_volumes(const entt::registry& registry) -> std::vector<nav_volume_info>;

/// The tiles a volume covers on tiles of @p tile_size metres.
ENGINE_EXPORT auto get_nav_volume_tiles(const nav_volume_info& volume, float tile_size) -> std::vector<nav_tile_coord>;

/// Two volumes that cover the same tiles for an agent type both build for.
struct nav_volume_overlap
{
    /// The volumes, by their place in the list given.
    size_t first = 0;
    size_t second = 0;
    /// How many tiles both cover.
    size_t tiles = 0;
    /// The agent types both build for.
    uint32_t agent_types = 0;
};

/**
 * @brief The pairs of @p volumes that cover the same tiles for one of the first @p agent_type_count agent types: each
 * tile of the world has one owner, so one of the two keeps it.
 */
ENGINE_EXPORT auto find_nav_volume_overlaps(const std::vector<nav_volume_info>& volumes, float tile_size, size_t agent_type_count)
    -> std::vector<nav_volume_overlap>;

/// The box Fit to Scene gives a volume.
struct nav_volume_fit
{
    /// Empty when the scene has nothing the volume would read.
    math::bbox bounds;
    /// The tiles it covers across.
    int32_t tiles_x = 0;
    int32_t tiles_z = 0;
    /// The scene's geometry reached farther than a volume fitted to it may: the box holds the middle of it.
    bool is_clamped = false;
};

/// The most tiles across a fitted volume spans: a larger world takes several volumes, or one sized by hand.
constexpr int32_t NAV_FIT_MAX_TILES_ACROSS = 64;

/**
 * @brief The box a volume needs to hold every source @p gather reads in @p registry: whole tiles across, from below the
 * lowest source to @p headroom metres above the highest, a centimetre inside the tile borders so it covers no tile it
 * only touches.
 */
ENGINE_EXPORT auto fit_nav_volume(entt::registry& registry, const nav_gather_settings& gather, float tile_size, float headroom)
    -> nav_volume_fit;

/// A Nav Area in Mark Volume mode, as the tile builds read it.
struct nav_area_volume
{
    hpp::uuid id;
    nav_area_mark mark;
    /// What the mark reaches, in world space.
    math::bbox bounds;
    /// The agent types it is for.
    uint32_t agent_types = ~0u;
    uint64_t hash = 0;
};

/// @p entity's Nav Area as a mark of the ground, whatever its mode: what a Mark Volume area marks; @p entity has a Nav
/// Area and a transform.
ENGINE_EXPORT auto get_nav_area_volume(entt::const_handle entity) -> nav_area_volume;

/// The Nav Areas in Mark Volume mode of the active entities of @p registry, by id.
ENGINE_EXPORT auto get_nav_area_volumes(const entt::registry& registry) -> std::vector<nav_area_volume>;

/// The number the mesh's links carry for @p entity's Nav Link.
ENGINE_EXPORT auto get_nav_link_id(entt::const_handle entity) -> uint32_t;

/// @p entity's Nav Link as the tile builds read it, in world space; @p entity has a Nav Link and a transform.
ENGINE_EXPORT auto get_nav_link_source(entt::const_handle entity) -> nav_link_source;

/// The Nav Links of the active entities of @p registry, by id.
ENGINE_EXPORT auto get_nav_link_sources(const entt::registry& registry) -> std::vector<nav_link_source>;

/// A content hash of @p links, in order: where they are and how they are crossed, not whether they are on.
ENGINE_EXPORT auto hash_nav_links(const std::vector<nav_link_source>& links) -> uint64_t;

/// hash_nav_links of a list that holds @p link alone.
ENGINE_EXPORT auto hash_nav_link(const nav_link_source& link) -> uint64_t;

/// Appends the links of @p links that start in the tile square @p square, across x and z, in their order: what a tile
/// build adds.
ENGINE_EXPORT void add_nav_links(const std::vector<nav_link_source>& links,
                                 const math::bbox& square,
                                 std::vector<nav_link_source>& out);

/// A content hash of @p mark: its shape, where it is and its area.
ENGINE_EXPORT auto hash_nav_area_mark(const nav_area_mark& mark) -> uint64_t;

/// A content hash of @p marks, in order.
ENGINE_EXPORT auto hash_nav_area_marks(const std::vector<nav_area_mark>& marks) -> uint64_t;

/// Appends the marks of @p areas that are for agent type @p agent_type and meet @p reach, a tile with its border, in
/// the order of @p areas: what a tile build marks.
ENGINE_EXPORT void add_nav_area_marks(const std::vector<nav_area_volume>& areas,
                                      uint32_t agent_type,
                                      const math::bbox& reach,
                                      std::vector<nav_area_mark>& out);

/**
 * @class nav_scene_sources
 * @brief What the volumes of a scene build from, gathered on the main thread: the sources of every entity, for each
 * kind of geometry the volumes read, and the Nav Areas that mark volumes of ground.
 */
class ENGINE_EXPORT nav_scene_sources
{
public:
    /// Gathers @p registry for @p volumes: the sources each volume's gather settings read, and every marking area.
    void gather(entt::registry& registry, const std::vector<nav_volume_info>& volumes, float tile_size);

    /// The sources gathered with @p settings; null when no volume reads them.
    auto find_index(const nav_gather_settings& settings) const -> const nav_source_index*;

    /// The Nav Areas in Mark Volume mode, by id.
    auto get_area_volumes() const -> const std::vector<nav_area_volume>&;

    /// The Nav Links, by id.
    auto get_links() const -> const std::vector<nav_link_source>&;

    /// The sources left out because an asset they need is still loading.
    auto get_pending() const -> uint32_t;

    /// The entities with sources left out that @p volume may read: those of its gather settings placed within a tile
    /// of its box.
    auto get_pending(const nav_volume_info& volume) const -> uint32_t;

    /// The entities with sources left out that @p volume may read and that stand within a tile of @p region.
    auto get_pending(const nav_volume_info& volume, const math::bbox& region) const -> uint32_t;

    /// A hash of everything gathered: alike, every volume plans alike.
    auto get_hash() const -> uint64_t;

private:
    struct gathered
    {
        nav_gather_settings settings;
        std::unique_ptr<nav_source_index> index;
        /// Where the entities that wait for an asset stand.
        std::vector<math::vec3> pending_at;
    };
    std::vector<gathered> indexes_;
    std::vector<nav_area_volume> area_volumes_;
    std::vector<nav_link_source> links_;
    uint32_t pending_ = 0;
    uint64_t hash_ = 0;
    float tile_size_ = NAV_DEFAULT_TILE_SIZE;
};

/// A content hash of everything a tile build reads: alike, it builds the same bytes.
ENGINE_EXPORT auto hash_nav_tile_input(const nav_tile_input& input) -> uint64_t;

/// One tile a volume builds: for which agent type, where, and from what.
struct nav_tile_plan
{
    /// The agent type's index in the project's list.
    uint32_t agent_type = 0;
    nav_tile_coord coord;
    /// hash_nav_tile_input of the input.
    uint64_t hash = 0;
    nav_tile_input input;
};

/// An agent type a volume builds for.
struct nav_plan_agent
{
    /// Its index in the project's list.
    uint32_t index = 0;
    std::string name;
    /// hash_nav_build_config of the config its tiles are built with.
    uint64_t config_hash = 0;
};

/**
 * @struct nav_volume_plan
 * @brief Every tile a volume builds, for each agent type it is for, with its input and its hash, and the key those
 * hashes make: the name of the volume's file in the compiled cache.
 */
struct nav_volume_plan
{
    uint64_t owner = 0;
    float tile_size = NAV_DEFAULT_TILE_SIZE;
    std::vector<nav_plan_agent> agents;
    /// By agent type, then place.
    std::vector<nav_tile_plan> tiles;
    uint64_t key = 0;
};

/**
 * @brief What a volume builds now from @p sources, for the project's @p agent_types on tiles of @p tile_size metres,
 * with the tiles' graphs costed by the project's @p area_costs. With @p only, just those of its tiles: a plan for part
 * of a volume, whose key names no file.
 */
ENGINE_EXPORT auto plan_nav_volume(const nav_volume_info& volume,
                                   const nav_scene_sources& sources,
                                   const std::vector<nav_agent_type>& agent_types,
                                   float tile_size,
                                   const std::vector<float>& area_costs,
                                   const std::vector<nav_tile_coord>* only = nullptr) -> nav_volume_plan;

/// A finished tile of a volume, as its file keeps it.
struct nav_built_tile
{
    /// The hash of the input it was built from.
    uint64_t hash = 0;
    /// The Detour tile as the build made it; empty when nothing in the tile is walkable.
    std::vector<uint8_t> data;
    std::shared_ptr<const std::vector<uint8_t>> voxel_cache;
    std::shared_ptr<const nav_tile_graph> graph;
};

/// The finished tiles of a volume by agent type index and place.
using nav_built_tiles = std::map<std::pair<uint32_t, nav_tile_coord>, nav_built_tile>;

/// The file of @p plan from its finished tiles; null while a tile of the plan is missing or was built from another
/// input.
ENGINE_EXPORT auto assemble_nav_data(const nav_volume_plan& plan, const nav_built_tiles& built) -> std::shared_ptr<nav_data>;

/// Builds every tile of @p plan, on the worker threads where there are any, and returns its file. @p errors gets a
/// sentence for each tile that failed; the file is null when one did.
ENGINE_EXPORT auto build_nav_volume(const nav_volume_plan& plan, std::vector<std::string>* errors = nullptr)
    -> std::shared_ptr<nav_data>;

} // namespace unravel
