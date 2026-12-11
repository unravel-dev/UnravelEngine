#pragma once
#include <engine/engine_export.h>

#include <engine/navigation/nav_crowd.h>
#include <engine/navigation/nav_obstacles.h>
#include <engine/navigation/nav_volume_build.h>

#include <entt/entity/fwd.hpp>

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace unravel
{
class nav_world;
struct nav_build_result;

/// What the game's tile builds did since play started, for the Navigation window and MCP.
struct nav_runtime_stats
{
    /// The Nav Obstacles in the scene, those cut out of the mesh, and those agents steer round instead.
    uint32_t obstacles = 0;
    uint32_t carved_obstacles = 0;
    uint32_t avoided_obstacles = 0;
    /// Tiles asked for and not yet swapped in.
    uint32_t pending_tiles = 0;
    /// Tiles built and swapped in since play started.
    uint64_t rebuilt_tiles = 0;
    /// The build time of the tile swapped in last, on its thread, in milliseconds.
    float last_rebuild_ms = 0.0f;
    /// The tiles of the last BuildAsync and how long it took; while it runs, the time so far.
    uint32_t game_build_tiles = 0;
    float game_build_ms = 0.0f;
    bool is_game_build_running = false;
    /// How long the last read of the colliders for Runtime Updates Geometry took, in milliseconds.
    float geometry_check_ms = 0.0f;
    /// The active Nav Build Around entities, the tiles of Bake In Game volumes kept built around them, and how long the
    /// last read of the colliders for them took, in milliseconds.
    uint32_t around_entities = 0;
    uint32_t around_tiles = 0;
    float around_check_ms = 0.0f;
};

/// What one frame of play hands the runtime builder.
struct nav_runtime_frame
{
    /// The main scene's volumes, as the nav system read them this frame.
    const std::vector<nav_volume_info>* volumes = nullptr;
    /// The project's agent types and tile size.
    const std::vector<nav_agent_type>* agent_types = nullptr;
    float tile_size = NAV_DEFAULT_TILE_SIZE;
    /// What a metre of each of the project's areas costs, by area, for the tiles' graphs; null for 1 everywhere.
    const std::vector<float>* area_costs = nullptr;
    /// The Mark Volume areas and the links of the scene this frame, and those the baked tiles were built with: as play
    /// found them, and as each scene that loaded in play with volumes of its own brought them. Areas by id, links in
    /// the order get_nav_link_sources gives.
    const std::vector<nav_area_volume>* areas = nullptr;
    const std::vector<nav_link_source>* links = nullptr;
    const std::vector<nav_area_volume>* baked_areas = nullptr;
    const std::vector<nav_link_source>* baked_links = nullptr;
    /// The game's time since the last frame, in seconds: 0 while paused.
    float dt = 0.0f;
    /// Where builds matter first: the cameras and the agents. Tiles nearer them are asked for first.
    std::vector<math::vec3> views;
};

/**
 * @class nav_runtime_builder
 * @brief Changes the nav world while the game plays, as section 4.9 of the navigation design has it:
 * - a Nav Obstacle that stood still for its Still Time is cut out of the tiles under it, built again from their voxel
 *   cache; when it moves, they are built again without it, and while it moves the crowd steers round it;
 * - a Nav Area in Mark Volume mode with a Not Walkable area that appears, moves or goes builds the tiles under its old
 *   and new place again;
 * - a volume with Runtime Updates Geometry reads its colliders twice a second, and builds a tile whose colliders
 *   changed again from them;
 * - BuildAsync builds every Bake In Game volume;
 * - while a Nav Build Around is active, every Bake In Game volume keeps built its tiles within Build Radius of one, and
 *   drops those farther than Drop Radius from all of them; BuildAsync then builds only the tiles wanted now.
 * Only volumes with Runtime Updates Obstacles or Geometry rebuild; under the others an obstacle is only steered round.
 * Tiles are asked for nearest the views first, on the world's scheduler, and swap in at the commit point. When play
 * ends, end() says which volumes it changed, so their baked tiles go back in.
 */
class ENGINE_EXPORT nav_runtime_builder
{
public:
    nav_runtime_builder();
    ~nav_runtime_builder();
    nav_runtime_builder(const nav_runtime_builder&) = delete;
    auto operator=(const nav_runtime_builder&) -> nav_runtime_builder& = delete;

    /// One frame of play, at the commit point before the world swaps in finished tiles. Main thread.
    void update(entt::registry& registry, nav_world& world, const nav_runtime_frame& frame);

    /**
     * @brief Ends play: cancels the builds it asked for and forgets everything. Returns the owners whose tiles it
     * changed, Bake In Game volumes it built included: their play-time tiles are to go.
     */
    auto end(nav_world& world) -> std::set<uint64_t>;

    /// Whether play is under way: update ran since the last end.
    auto is_active() const -> bool;

    /// Asks for every Bake In Game volume of the scene to be built at the next update. Returns the build's number.
    auto request_game_build() -> uint32_t;
    /// Whether build @p id, and every one before it, is done: its tiles swapped in or failed.
    auto is_game_build_done(uint32_t id) const -> bool;

    auto get_stats() const -> const nav_runtime_stats&;

    /// The obstacles the crowd steers round this frame: those moving, and those not cut out of the mesh.
    auto get_avoided_obstacles() const -> const std::vector<nav_crowd_obstacle>&;

    /// Whether the obstacle of @p id is cut out of every tile under it.
    auto is_obstacle_carved(const hpp::uuid& id) const -> bool;

    /// Hands a finished build to the builder: the world raises this at the commit point (nav_world::on_tile_built).
    void on_tile_built(const nav_build_result& result);

    /**
     * @brief Tells the builder a baked tile of @p owner went in while the game plays, after its volume came (a scene that
     * streamed in): the tile is taken as it now stands and the marks over it are cut in again.
     */
    void on_baked_tile_placed(uint64_t owner, uint32_t agent_type, const nav_tile_coord& coord);

private:
    /// A tile of a volume for one agent type.
    using tile_key = std::tuple<uint64_t, uint32_t, nav_tile_coord>;

    struct tile_record
    {
        /// The cache rebuilds start from; null when the tile has none, and nothing rebuilds it.
        std::shared_ptr<const std::vector<uint8_t>> voxel_cache;
        /// The hash of the marks the tile holds or was asked with, and of the colliders its cache was built from
        /// (Runtime Updates Geometry).
        uint64_t marks_hash = 0;
        uint64_t sources_hash = 0;
        /// The source hash of the build asked for last, while it is pending, and the colliders' hash it builds from.
        uint64_t requested_hash = 0;
        uint64_t requested_sources_hash = 0;
        bool is_pending = false;
        /// The pending build starts from the colliders, not the cache.
        bool is_from_sources = false;
        /// The world holds a tile of it with no voxel cache: an obstacle there cannot be cut out.
        bool lacks_cache = false;
        /// The game build it belongs to; 0 for none.
        uint32_t game_build = 0;
    };

    struct obstacle_state
    {
        nav_obstacle_marks marks;
        /// Where it stood when it last settled, and how long it has stood there.
        nav_obstacle_marks anchor;
        float still_seconds = 0.0f;
        bool carve_when_still = true;
        float still_time = 0.0f;
        /// Whether its marks are in the tiles under it: the marks it has there, the tiles that hold them, and whether
        /// every volume under it rebuilds.
        bool is_carving = false;
        nav_obstacle_marks carved;
        std::vector<tile_key> tiles;
        bool is_carvable = false;
        math::vec2 velocity{0.0f};
        bool is_seen = false;
    };

    struct tile_request
    {
        tile_key key;
        nav_tile_input input;
        uint64_t source_hash = 0;
        float distance = 0.0f;
    };

    /// A Nav Build Around as this frame found it, across x and z.
    struct around_point
    {
        math::vec2 position{0.0f};
        float build_radius = 0.0f;
        float drop_radius = 0.0f;
    };

    /// Where a Not Walkable area or the start of a link is: its hash and its box.
    template<typename Id>
    struct place
    {
        Id id{};
        uint64_t hash = 0;
        math::bbox box;
    };
    /// The places of areas and of links' starts, by id.
    using area_place_list = std::vector<place<hpp::uuid>>;
    using link_place_list = std::vector<place<uint32_t>>;

    void start(const nav_runtime_frame& frame);
    void update_obstacles(entt::registry& registry, const nav_runtime_frame& frame);
    /**
     * @brief When the volumes changed since the last frame (a scene loaded or unloaded), forgets the tiles of those
     * that went and lists the tiles under each obstacle cut out again.
     */
    void update_volumes(const nav_runtime_frame& frame);
    /// Lists the tiles that hold @p state's carved marks and whether every volume under it rebuilds.
    void find_carved_tiles(obstacle_state& state, const nav_runtime_frame& frame) const;
    /// Marks dirty the tiles under the Not Walkable areas added, moved, changed or gone since the last frame.
    void update_blocking_areas(const nav_runtime_frame& frame);
    /// Marks dirty the start tiles of the Nav Links added, moved, changed or gone since the last frame.
    void update_links(const nav_runtime_frame& frame);
    static auto get_blocking_places(const std::vector<nav_area_volume>& areas) -> area_place_list;
    static auto get_link_places(const std::vector<nav_link_source>& links) -> link_place_list;
    void start_game_build(entt::registry& registry, nav_world& world, const nav_runtime_frame& frame);
    /**
     * @brief Finds the Nav Build Around entities; drops the Bake In Game tiles past every Drop Radius and, at most every
     * quarter second of game time, asks for those within a Build Radius that are not built.
     */
    void update_build_around(entt::registry& registry, nav_world& world, const nav_runtime_frame& frame);
    /// The tiles of @p volume within Build Radius of a Nav Build Around.
    auto get_around_tiles(const nav_volume_info& volume) const -> std::vector<nav_tile_coord>;
    /// Whether the tile at @p coord lies farther than Drop Radius from every Nav Build Around.
    auto is_beyond_drop(const nav_tile_coord& coord) const -> bool;
    /// Forgets the tile of @p key and takes it out of the world, its build cancelled.
    void drop_tile(nav_world& world, const tile_key& key);
    /// Counts tile @p key of the game build as done: the build is over when it was the last one waited for.
    void finish_game_tile(const tile_key& key);
    /// The obstacles cut out learn which tiles under them rebuild.
    void find_carving_tiles(const nav_runtime_frame& frame);
    /**
     * @brief Records @p tile of @p volume as built from its colliders and adds its request to @p requests, as part of
     * game build @p game_build (0 for none). A tile with nothing to build is taken out of the world instead.
     */
    void add_tile_build(nav_world& world,
                        const nav_volume_info& volume,
                        const nav_tile_plan& tile,
                        uint32_t game_build,
                        std::vector<tile_request>& requests);
    void check_geometry(entt::registry& registry, nav_world& world, const nav_runtime_frame& frame);
    void rebuild_dirty_tiles(nav_world& world, const nav_runtime_frame& frame);
    void send_requests(nav_world& world, std::vector<tile_request>& requests, const nav_runtime_frame& frame);
    /// Gathers the obstacles not cut out for the crowd to steer round, and counts those cut out.
    void update_avoided_obstacles();
    /// The rest of the stats, after update_avoided_obstacles.
    void update_stats();

    /// Marks dirty the tiles within reach of @p bounds.
    void mark_dirty(const math::bbox& bounds, float tile_size);
    /// The areas of @p frame and the carved obstacles that mark a tile of @p reach for @p agent_type.
    auto get_tile_marks(const nav_runtime_frame& frame, uint32_t agent_type, const math::bbox& reach) const
        -> std::vector<nav_area_mark>;
    /// The links of @p frame that start in the tile square @p square.
    static auto get_tile_links(const nav_runtime_frame& frame, const math::bbox& square) -> std::vector<nav_link_source>;
    /// The record of @p key, made from the world's tile on first use; @p start_hash is what play found the tile built
    /// with (get_extras_hash).
    auto find_or_take_record(nav_world& world, const tile_key& key, uint64_t start_hash) -> tile_record*;
    /// A hash of what a tile build marks and adds besides its geometry: alike, a rebuild from the cache changes nothing.
    static auto get_extras_hash(const nav_tile_input& input) -> uint64_t;

    bool is_active_ = false;
    float tile_size_ = NAV_DEFAULT_TILE_SIZE;
    /// How far past a mark's box a tile's build reads, at most: the largest agent border.
    float border_ = 2.0f;
    /// Where the links' starts and the Not Walkable areas were at the last update.
    link_place_list link_places_;
    area_place_list blocking_;
    std::map<hpp::uuid, obstacle_state> obstacles_;
    /// The marks of the obstacles cut out of the mesh, as tile builds read them.
    std::vector<nav_area_volume> carved_;
    std::map<tile_key, tile_record> tiles_;
    /// The tiles to look at again: a mark that meets them changed.
    std::set<nav_tile_coord> dirty_;
    /// The volumes whose tiles changed, and the Bake In Game volumes a game build built.
    std::set<uint64_t> changed_owners_;
    std::set<uint64_t> built_owners_;
    std::vector<nav_crowd_obstacle> avoided_;
    /// Game builds: the last asked for, the last started and the last done, by number.
    uint32_t requested_game_build_ = 0;
    uint32_t started_game_build_ = 0;
    uint32_t done_game_build_ = 0;
    std::set<tile_key> game_pending_;
    /// The owners of the volumes at the last update, in order.
    std::vector<uint64_t> volume_owners_;
    /// The game build waiting for colliders to load, and since when it was first seen.
    uint32_t game_build_waits_from_ = 0;
    std::chrono::steady_clock::time_point game_build_asked_at_;
    std::chrono::steady_clock::time_point game_build_started_;
    /// Game seconds since colliders were last read for Runtime Updates Geometry.
    float geometry_seconds_ = 0.0f;
    /// The Nav Build Around entities this frame, and game seconds since colliders were last read for them.
    std::vector<around_point> around_;
    float around_seconds_ = 0.0f;
    nav_runtime_stats stats_;
};

} // namespace unravel
