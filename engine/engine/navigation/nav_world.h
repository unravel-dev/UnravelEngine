#pragma once
#include <engine/engine_export.h>

#include <context/context.hpp>
#include <engine/frame_times.h>
#include <engine/navigation/nav_build_scheduler.h>
#include <engine/navigation/nav_query.h>
#include <engine/navigation/nav_settings.h>
#include <engine/navigation/nav_tile_graph.h>

#include <hpp/event.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class dtNavMesh;

namespace unravel
{

/// A tile of the world as it stands: who owns it and what it was built from.
struct nav_world_tile
{
    uint64_t owner = 0;
    uint64_t source_hash = 0;
    /// The tile's Detour data. Detour writes the tile's links into it while the tile is in the mesh.
    std::vector<uint8_t> data;
    /// The tile's voxel cache, for rebuilds in play; null without one.
    std::shared_ptr<const std::vector<uint8_t>> voxel_cache;
    /// The tile's graph, for searches between tiles far apart; null without one.
    std::shared_ptr<const nav_tile_graph> graph;
};

/// What setting a tile did.
enum class nav_tile_commit : uint8_t
{
    /// The tile is in the mesh.
    added,
    /// Its data was empty (nothing walkable): any tile there of its owner went.
    removed,
    /// Another owner holds the tile: nothing changed (two volumes over one tile).
    conflict,
    /// Detour refused the data: it is damaged or from another version.
    rejected,
};

/// A tile two owners asked for: the one that holds it and the one refused.
struct nav_tile_conflict
{
    uint32_t agent_type = 0;
    nav_tile_coord coord;
    uint64_t holder = 0;
    uint64_t refused = 0;
};

/// The triangles of a tile's polygons of one area, for an overlay to draw.
struct nav_area_triangles
{
    /// The area, as the project's list numbers it.
    uint8_t area = 0;
    /// The island, when the triangles are grouped by island; 0 otherwise.
    uint32_t island = 0;
    std::vector<math::vec3> vertices;
    std::vector<uint32_t> indices;
};

/// How much the commit point does in one frame.
struct nav_sync_budget
{
    /// The most finished tiles swapped in.
    size_t max_tiles = 64;
    /// The most path requests answered.
    size_t max_requests = 64;
    /// Main-thread mode: the time spent building.
    std::chrono::microseconds build_time{2000};
};

/**
 * @class nav_world
 * @brief The navigation meshes of the loaded world: one Detour mesh per agent type, every one on the same grid of tiles
 * anchored at the world origin, so tiles of any volume and any scene stitch at their borders.
 *
 * Tiles change only at the commit point (sync), once a frame at frame_update_priority::navigation_sync: Detour links
 * neighbouring tiles as it adds one, so the mesh is not read while it changes. Builds run on the scheduler and are swapped
 * in there; nothing waits for a worker.
 *
 * Synchronous queries (nav_query.h) run on the world's own thread, the main thread, and inside the frame's parallel
 * loops it starts (nav_read_scope): neither runs beside the commit point. Any thread can ask for a path with
 * request_path; the commit point answers it.
 */
class ENGINE_EXPORT nav_world
{
public:
    nav_world();
    ~nav_world();
    nav_world(const nav_world&) = delete;
    auto operator=(const nav_world&) -> nav_world& = delete;

    /// Starts the scheduler in the threading mode the engine runs in. The nav system calls sync at the commit point.
    auto init(rtti::context& ctx) -> bool;
    auto deinit(rtti::context& ctx) -> bool;

    /**
     * @brief Sets the agent types and the tile size. When they change, every mesh is made again and every tile and
     * build dropped: tiles of another size or agent do not fit.
     */
    void configure(const std::vector<nav_agent_type>& agent_types, float tile_size);

    auto get_agent_types() const -> const std::vector<nav_agent_type>&;
    auto get_tile_size() const -> float;

    /**
     * @brief Sets the tile at @p coord of @p agent_type's mesh to @p data for @p owner, replacing the owner's tile there,
     * with its @p graph (made from the same data) for long searches. Empty data removes it. Main thread, outside any
     * query.
     */
    auto set_tile(uint32_t agent_type,
                  const nav_tile_coord& coord,
                  uint64_t owner,
                  std::vector<uint8_t> data,
                  uint64_t source_hash,
                  std::shared_ptr<const std::vector<uint8_t>> voxel_cache,
                  std::shared_ptr<const nav_tile_graph> graph = nullptr) -> nav_tile_commit;

    /// Removes @p owner's tile at @p coord; whether there was one.
    auto remove_tile(uint32_t agent_type, const nav_tile_coord& coord, uint64_t owner) -> bool;

    /// Removes every tile @p owner holds and cancels its builds; how many tiles went.
    auto remove_owner(uint64_t owner) -> size_t;

    /// Removes every tile and cancels every build.
    void clear();

    /// Whether the calling thread is the one the world was made on, where tiles change.
    auto is_own_thread() const -> bool;

    /// Sets what a metre of each of the project's areas costs, by area; an area past the list costs 1.
    void set_area_costs(std::vector<float> costs);
    /// What a metre of area @p area costs.
    auto get_area_cost(uint8_t area) const -> float;

    /**
     * @brief Turns the links of the Nav Link with id @p id (get_nav_link_id) on or off in every mesh, in place: no tile
     * is built again, and a tile added later takes the state. Changes the revision when a link changed.
     */
    void set_link_enabled(uint32_t id, bool enabled);
    auto is_link_enabled(uint32_t id) const -> bool;

    /// Sets the most polygons one search looks at (Detour's node pool, from 16 to 65535).
    void set_path_search_budget(uint32_t polygons);
    auto get_path_search_budget() const -> uint32_t;

    /**
     * @brief Gives the polygons of the meshes of @p agent_types whose middles @p mark holds the mark's area, for searches
     * alone: no tile is built again. A Not Walkable mark keeps searches off them. Replaces @p owner's mark.
     */
    void set_cost_overlay(uint64_t owner, const nav_area_mark& mark, uint32_t agent_types);
    void remove_cost_overlay(uint64_t owner);
    void clear_cost_overlays();
    auto get_cost_overlay_count() const -> size_t;

    /**
     * @brief The islands and overlay areas of @p agent_type's mesh. Made on the world's own thread when first asked
     * after the mesh or the overlays changed. Elsewhere only tables that are current: null until the world's thread has
     * made them, and null for a type that does not exist.
     */
    auto get_poly_index(uint32_t agent_type) const -> std::shared_ptr<const nav_poly_index>;

    /// Asks for a path from any thread: the commit point answers it.
    auto request_path(const math::vec3& from, const math::vec3& to, const nav_query_filter& filter)
        -> std::shared_ptr<nav_path_request>;

    /// The path requests waiting for the commit point.
    auto get_pending_request_count() const -> size_t;

    /// The tile at @p coord of @p agent_type's mesh; null without one.
    auto find_tile(uint32_t agent_type, const nav_tile_coord& coord) const -> const nav_world_tile*;

    /// The tiles of @p agent_type's mesh, by place.
    auto get_tiles(uint32_t agent_type) const -> const std::unordered_map<nav_tile_coord, nav_world_tile>&;

    /**
     * @brief The Detour mesh of @p agent_type; null for a type that does not exist.
     *
     * The mesh, a query made over it and the polygon refs read from it hold until get_mesh_epoch changes: a mesh whose
     * room for tiles fills is made again, larger, and configure makes every mesh again.
     */
    auto get_navmesh(uint32_t agent_type) const -> const dtNavMesh*;

    /// Counts every time a mesh was made again: a reader holding a mesh, a query or polygon refs takes them again when
    /// it changes.
    auto get_mesh_epoch() const -> uint64_t;

    /// The tiles refused because another owner held them, since the last clear_conflicts.
    auto get_conflicts() const -> const std::vector<nav_tile_conflict>&;
    void clear_conflicts();

    /// Forgets the tiles refused to @p owner that @p is_wanted says it no longer asks for: a volume moved off them.
    void forget_refused(uint64_t owner, const std::function<bool(uint32_t agent_type, const nav_tile_coord& coord)>& is_wanted);

    /// The places of @p owner's tiles of every agent type that @p is_kept does not keep: what a new plan or bake of
    /// the owner no longer has.
    auto find_owner_tiles_gone(uint64_t owner,
                               const std::function<bool(uint32_t agent_type, const nav_tile_coord& coord)>& is_kept) const
        -> std::vector<std::pair<uint32_t, nav_tile_coord>>;

    /// Counts every change of any tile: a reader that saw this number has seen every tile as it is.
    auto get_revision() const -> uint64_t;

    auto get_scheduler() -> nav_build_scheduler&;

    /// Replaces the scheduler, dropping what the old one was building: for a mode or worker count of its own.
    void set_scheduler_settings(const nav_scheduler_settings& settings);

    /**
     * @brief The commit point: in main-thread mode builds for the budget's time, then swaps in up to the budget's tiles
     * of the builds that finished, each first passed to on_tile_built, then answers up to the budget's path requests on
     * the frame's threads. Returns how many tiles it swapped in.
     */
    auto sync(const nav_sync_budget& budget) -> size_t;

    /// Raised at the commit point for each finished, current build, before its tile is set: what a bake writes to its
    /// file. The output's data is moved into the mesh after.
    hpp::event<void(const nav_build_result&)> on_tile_built;

private:
    struct mesh_slot;
    struct request_queue;
    struct cost_overlay
    {
        std::unique_ptr<nav_area_mark> mark;
        uint32_t agent_types = 0;
    };

    auto make_mesh(size_t capacity) const -> std::unique_ptr<dtNavMesh, void (*)(dtNavMesh*)>;
    auto grow(mesh_slot& slot) -> bool;
    void remove_from_mesh(mesh_slot& slot, const nav_tile_coord& coord);
    auto add_to_mesh(mesh_slot& slot, nav_world_tile& tile) -> bool;
    /// Sets the walk flag of the links in @p tile of @p slot's mesh: those of @p only alone, or all with id 0.
    auto apply_link_states(mesh_slot& slot, const nav_tile_coord& coord, uint32_t only) -> bool;
    /// Answers up to @p max path requests in a parallel loop.
    void answer_requests(size_t max);

    std::vector<nav_agent_type> agent_types_;
    float tile_size_ = NAV_DEFAULT_TILE_SIZE;
    std::vector<std::unique_ptr<mesh_slot>> meshes_;
    std::vector<nav_tile_conflict> conflicts_;
    uint64_t revision_ = 0;
    uint64_t mesh_epoch_ = 0;
    std::thread::id own_thread_;
    std::vector<float> area_costs_;
    /// The Nav Links turned off, by id.
    std::unordered_set<uint32_t> disabled_links_;
    uint32_t path_search_budget_ = 4096;
    std::unordered_map<uint64_t, cost_overlay> overlays_;
    uint64_t overlay_revision_ = 0;
    /// By agent type; made on first use and kept current after.
    mutable std::vector<std::shared_ptr<const nav_poly_index>> poly_indexes_;
    mutable std::vector<uint64_t> poly_index_overlay_revisions_;
    std::unique_ptr<request_queue> requests_;
    std::unique_ptr<nav_build_scheduler> scheduler_;
    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
};

/**
 * @brief Appends the triangles of the polygons of the tile at @p coord of @p agent_type's mesh in @p world to @p out,
 * raised @p lift metres: the detail mesh, which follows the ground closer than the polygons. One entry per area, a cost
 * overlay's area where @p index has one; with @p by_island, one entry per island of @p index instead.
 */
ENGINE_EXPORT void get_nav_tile_triangles(const nav_world& world,
                                          uint32_t agent_type,
                                          const nav_tile_coord& coord,
                                          float lift,
                                          std::vector<nav_area_triangles>& out,
                                          const nav_poly_index* index = nullptr,
                                          bool by_island = false);

} // namespace unravel
