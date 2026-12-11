#pragma once

#include <context/context.hpp>
#include <engine/frame_times.h>
#include <engine/navigation/nav_data.h>
#include <engine/navigation/nav_volume_build.h>

#include <entt/entity/entity.hpp>
#include <entt/entity/fwd.hpp>

#include <chrono>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace unravel
{
struct nav_build_result;

/// The volume plan a tile of the world is built from.
struct nav_tile_source
{
    entt::entity entity = entt::null;
    uint64_t owner = 0;
    std::shared_ptr<const nav_volume_plan> plan;
    /// The tile's entry in the plan.
    size_t index = 0;
    /// Why its last build failed; empty when it did not.
    std::string error;
};

/// Where a Nav Mesh Volume's bake stands.
enum class nav_volume_state : uint8_t
{
    /// Its mesh is built from the scene as it stands.
    ready,
    /// Tiles are building.
    building,
    /// The scene changed since its mesh was built and no build runs: Rebuild Automatically is off.
    stale,
    /// A tile failed to build.
    failed,
    /// It waits for assets its geometry needs to load.
    waiting,
    /// Its mesh was cleared and stays cleared until it is built.
    cleared,
    /// It is set to Bake In Game: the editor builds nothing for it.
    in_game,
    /// It covers no tile for any agent type.
    empty,
};

/// The name of @p state as the Navigation window shows it.
auto get_nav_volume_state_name(nav_volume_state state) -> const char*;

/// A Nav Mesh Volume of the scene as the Navigation window, the inspector and the MCP tools read it.
struct nav_volume_status
{
    uint64_t owner = 0;
    entt::entity entity = entt::null;
    std::string name;
    nav_volume_state state = nav_volume_state::stale;
    /// The bake key its component holds.
    uint64_t key = 0;
    /// The tiles it builds, for every agent type.
    size_t tiles = 0;
    /// Its tiles built from the scene as it stands.
    size_t tiles_built = 0;
    /// Its tiles requested and not back yet.
    size_t tiles_building = 0;
    /// What its tiles in the world hold.
    size_t polygons = 0;
    size_t mesh_bytes = 0;
    /// The tiles' graphs, for paths between tiles far apart.
    size_t graph_bytes = 0;
    size_t cache_bytes = 0;
    /// The agent types it builds for.
    std::vector<std::string> agent_types;
    /// How long its last build took, from the first tile requested to the file made.
    double last_build_ms = 0.0;
    /// The entities it waits for, whose assets still load.
    size_t waiting = 0;
    /// What is wrong with it, a sentence each.
    std::vector<std::string> problems;
};

/// One sentence on where @p status stands: "Ready: 4 tiles, 1234 polygons, 2.1 MiB."
auto describe_nav_volume_status(const nav_volume_status& status) -> std::string;

/**
 * @class nav_bake_service
 * @brief Keeps the main scene's Nav Mesh Volumes built as the scene stands, in edit mode.
 *
 * Every check it gathers what the volumes build from and plans each volume; a volume whose plan changed has the tiles
 * whose input changed built on the world's scheduler, and the world's commit point puts each in as it finishes, so the
 * mesh follows an edit a few tiles at a time. Once every tile of a plan is built the volume's file is made, the nav
 * system publishes it, and the volume's component takes its key without an undo step: the file is derived data. The
 * file is written to the compiled cache once the volume has held still for a moment.
 */
class nav_bake_service
{
public:
    nav_bake_service();
    ~nav_bake_service();
    nav_bake_service(const nav_bake_service&) = delete;
    auto operator=(const nav_bake_service&) -> nav_bake_service& = delete;

    auto init(rtti::context& ctx) -> bool;
    auto deinit(rtti::context& ctx) -> bool;

    /// The volumes of the main scene at the last check, by id.
    auto get_statuses() const -> const std::vector<nav_volume_status>&;

    /// Whether a tile of any volume is building or a volume waits for assets.
    auto is_busy() const -> bool;

    /**
     * @brief Whether every volume is ready, failed, cleared or built in game, and every tile of their files is in the
     * world: nothing will change until the scene does.
     */
    auto is_settled(rtti::context& ctx) const -> bool;

    /// How many checks ran to the end in edit mode: a change made before a count is in the plans of the next one.
    auto get_check_count() const -> uint64_t
    {
        return check_count_;
    }

    /// Makes the next frame check every volume and gather what they build from, rather than at the next interval.
    void request_check()
    {
        checked_ = {};
        wants_gather_ = true;
    }

    /// Whether volumes build by themselves when the scene changes.
    auto get_auto_rebuild() const -> bool
    {
        return auto_rebuild_;
    }
    void set_auto_rebuild(bool enabled);

    /// Builds every volume's changed tiles, cleared volumes too. Returns how many tiles it requested.
    auto build_all(rtti::context& ctx) -> size_t;

    /// Builds the changed tiles of the volume of @p owner, a cleared one too. Returns how many tiles it requested.
    auto build(rtti::context& ctx, uint64_t owner) -> size_t;

    /// Takes the mesh of the volume of @p owner out of the world and its key off its component; it stays without one
    /// until it is built.
    void clear(rtti::context& ctx, uint64_t owner);

    /**
     * @brief The plan the tile at @p coord of @p agent_type's mesh is built from: the one of @p owner when it plans the
     * tile, else the first volume's that does. None when no volume of the main scene plans it.
     */
    auto find_tile_source(uint32_t agent_type, const nav_tile_coord& coord, uint64_t owner) const
        -> hpp::optional<nav_tile_source>;

private:
    using tile_key = std::pair<uint32_t, nav_tile_coord>;

    struct volume_bake
    {
        entt::entity entity = entt::null;
        nav_volume_info info;
        /// What the plan was made from: alike, the plan stands.
        uint64_t signature = 0;
        std::shared_ptr<const nav_volume_plan> plan;
        /// The hash each tile of the plan is built from.
        std::map<tile_key, uint64_t> plan_hashes;
        nav_built_tiles built;
        /// The tiles requested and not back yet, with the hash each was requested with.
        std::map<tile_key, uint64_t> pending;
        std::map<tile_key, std::string> errors;
        /// Sources whose assets still load.
        uint32_t waiting = 0;
        /// Cleared by hand: nothing builds until a build is asked for.
        bool held = false;
        /// The key the saved scene names: its file is never removed.
        uint64_t saved_key = 0;
        /// A build was asked for by hand.
        bool wanted = false;
        /// The key of the plan whose file was made last.
        uint64_t assembled_key = 0;
        std::chrono::steady_clock::time_point build_started{};
        double last_build_ms = 0.0;
        /// A file not written yet, when it was made, and where it goes: resolved then, in the project it belongs to.
        std::shared_ptr<const nav_data> unwritten;
        std::chrono::steady_clock::time_point made{};
        fs::path unwritten_path;
        /// The files written for the volume this session, oldest first: older ones than the last two are removed,
        /// except the saved scene's.
        std::deque<uint64_t> written;
    };

    void on_frame_update(rtti::context& ctx, const frame_times& times);
    void on_tile_built(const nav_build_result& result);
    /// Plans every volume of the main scene and builds what changed.
    void check(rtti::context& ctx, std::chrono::steady_clock::time_point now);
    /// Whether the check at @p now gathers the sources of @p volumes again: after an edit, for a volume not planned
    /// or waiting for assets, when asked to, and once in a quiet interval.
    auto is_gather_due(rtti::context& ctx,
                       const std::vector<nav_volume_info>& volumes,
                       std::chrono::steady_clock::time_point now) const -> bool;
    /// Takes @p plan as the volume's plan: what is built from the old one and still holds stays.
    void take_plan(rtti::context& ctx, volume_bake& bake, std::shared_ptr<const nav_volume_plan> plan);
    /// Requests the tiles of @p bake's plan that are not built from their input; how many.
    auto request_tiles(rtti::context& ctx, volume_bake& bake) -> size_t;
    /// Makes the file of a plan whose every tile is built, and hands its key to the volume.
    void assemble(rtti::context& ctx, volume_bake& bake);
    /// Writes the files of volumes that held still long enough.
    void write_settled(std::chrono::steady_clock::time_point now);
    /// Writes @p bake's file now when it has one not written yet, and removes its older files but the saved scene's.
    static void write_file(volume_bake& bake);
    /// The statuses of every volume, from the bakes and the world.
    void update_statuses(rtti::context& ctx, const std::vector<nav_volume_info>& volumes);
    /// Sets the bake key of the volume's component, with no undo step.
    static void set_volume_key(rtti::context& ctx, const volume_bake& bake, uint64_t key);

    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
    std::unordered_map<uint64_t, volume_bake> bakes_;
    std::vector<nav_volume_status> statuses_;
    std::chrono::steady_clock::time_point checked_{};
    uint64_t check_count_ = 0;
    /// When the sources were gathered last, at which edit revision, and whether the next check gathers them anyway.
    std::chrono::steady_clock::time_point gathered_{};
    uint64_t gathered_revision_ = 0;
    bool wants_gather_ = true;
    bool auto_rebuild_ = true;
    /// Build All asked for every volume: the next check builds those it did not know yet.
    bool wants_all_ = false;
};

} // namespace unravel
