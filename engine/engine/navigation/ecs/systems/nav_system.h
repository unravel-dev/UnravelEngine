#pragma once
#include <engine/engine_export.h>

#include <context/context.hpp>
#include <engine/ecs/scene_group.h>
#include <engine/frame_times.h>
#include <engine/navigation/nav_data.h>
#include <engine/navigation/nav_runtime_builder.h>
#include <engine/navigation/nav_settings.h>
#include <engine/navigation/nav_volume_build.h>

#include <entt/entity/fwd.hpp>

#include <chrono>
#include <cstdint>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace unravel
{
class nav_world;
struct nav_sync_budget;

/// How one commit point puts the volumes' baked tiles in.
struct nav_volume_sync_options
{
    /// The most baked tiles put in, and the longest spent putting them in: a scene that streams in spreads its tiles
    /// over frames. The tiles nearest the views go first.
    size_t max_tiles = std::numeric_limits<size_t>::max();
    std::chrono::microseconds max_time = std::chrono::microseconds::max();
    std::vector<math::vec3> views;
    /// Whether a volume's file not read yet is read on the background pool, the volume waiting for it, rather than at
    /// once on the calling thread.
    bool load_in_background = false;
};

/**
 * @class nav_system
 * @brief Keeps the nav world as the main scene's Nav Mesh Volumes stand, at the commit point
 * (frame_update_priority::navigation_sync): the project's agent types and tile size, each volume's baked tiles read
 * from its file in the compiled cache by its bake key, the tiles of volumes that went removed. Then it runs the world's
 * commit, which swaps in the tiles that finished building.
 *
 * It runs in edit mode and in play alike. Play starts with the baked tiles of the scenes it starts with in place, read at
 * once when play begins, so their scripts find the mesh when they start, as they do in the editor; a scene loaded later
 * streams its tiles in over frames. While the game plays, a volume set to Bake In Game has no tiles until the game
 * builds them, and the runtime builder (nav_runtime_builder) rebuilds tiles for obstacles, areas and colliders that
 * change; when play ends, the baked tiles go back in.
 */
class ENGINE_EXPORT nav_system
{
public:
    nav_system();
    ~nav_system();
    nav_system(const nav_system&) = delete;
    auto operator=(const nav_system&) -> nav_system& = delete;

    auto init(rtti::context& ctx) -> bool;
    auto deinit(rtti::context& ctx) -> bool;

    /// Makes @p data found by its key before its file is written: a bake just made.
    void publish(std::shared_ptr<const nav_data> data);

    /// The data of @p key: one published, or read from its file in the compiled cache; null without either.
    auto find(uint64_t key) -> std::shared_ptr<const nav_data>;

    /// The baked data the volume of @p owner has in the world; null while it has none.
    auto find_applied(uint64_t owner) const -> std::shared_ptr<const nav_data>;

    /// The volumes of the main scene at the last commit, by id.
    auto get_volumes() const -> const std::vector<nav_volume_info>&;

    /**
     * @brief Sets @p world's agent types and tile size to @p agent_types and @p tile_size when they differ. Returns
     * whether they did: every tile then went.
     */
    static auto configure_world(nav_world& world, const std::vector<nav_agent_type>& agent_types, float tile_size) -> bool;

    /**
     * @brief Puts the baked tiles of @p registry's volumes in @p world, as their bake keys name them, within the budget
     * of @p options, and removes the tiles of volumes no longer there at once. While @p is_playing, Bake In Game volumes
     * start with no tiles. Main thread, at the commit point.
     */
    void sync_volumes(entt::registry& registry, nav_world& world, bool is_playing, const nav_volume_sync_options& options = {});

    /// Forgets which data each volume has in the world: the next sync puts it in again.
    void reset_volumes();

    /// The baked tiles waiting for a commit point's budget to go in.
    auto get_pending_tile_count() const -> size_t;

    /// The volume files being read on the background pool.
    auto get_loading_count() const -> size_t;

    /**
     * @brief While @p is_game_running, gathers the frame's Nav Areas in Mark Volume mode and Nav Links, and gives the
     * areas that appeared, moved or changed since the game started cost overlays in @p world. The baked tiles hold the
     * areas and links as the game's first frame found them, after any splash, and a scene loaded in play with volumes
     * of its own brings its areas and links as those were baked with them: the runtime builder reads the same record.
     * The end of play takes the overlays away. Main thread, at the commit point, after sync_volumes.
     */
    void sync_area_overlays(entt::registry& registry, nav_world& world, bool is_game_running);

    /**
     * @brief Turns the links of @p registry's Nav Links on or off in @p world as their Enabled says, in edit and in
     * play, and notes the entity of each link.
     */
    void sync_links(entt::registry& registry, nav_world& world);

    /// The entity of the Nav Link of @p id as the last sync_links found it; null for none.
    auto find_link_entity(uint32_t id) const -> entt::entity;

    /**
     * @brief Runs one frame of the runtime builder over @p registry's volumes, areas and links, @p dt game seconds
     * after the last; @p views are where builds matter first. Main thread, at the commit point, after
     * sync_area_overlays.
     */
    void update_runtime(entt::registry& registry, nav_world& world, float dt, std::vector<math::vec3> views);

    /// Ends the runtime builder's play: the baked tiles of the volumes it changed go back in at the next sync_volumes.
    void end_runtime(nav_world& world);

    /// The builder of tiles while the game plays.
    auto get_runtime() -> nav_runtime_builder&;
    auto get_runtime() const -> const nav_runtime_builder&;

private:
    struct volume_state
    {
        uint64_t key = 0;
        std::shared_ptr<const nav_data> data;
        bool cleared_for_play = false;
    };

    /// A baked tile waiting to go in.
    struct pending_tile
    {
        uint64_t owner = 0;
        /// The world's agent type, and the tile's place in the data's lists.
        uint32_t agent_type = 0;
        size_t data_agent = 0;
        size_t data_tile = 0;
        std::shared_ptr<const nav_data> data;
        float distance = 0.0f;
    };
    struct load_queue;

    void on_frame_update(rtti::context& ctx, const frame_times& times);
    void on_play_begin(rtti::context& ctx);
    /// The scenes whose volumes came since the last call in this play: none when @p is_play_start.
    auto take_loaded_volume_groups(entt::registry& registry, bool is_play_start) -> std::unordered_set<scene_group_id>;
    /**
     * @brief Gathers the frame's areas and links; at @p is_play_start all of them are what the baked tiles hold, later
     * those of a scene that arrived with volumes of its own join them.
     */
    void gather_play_marks(entt::registry& registry, bool is_play_start);
    /// The area of @p id as the baked tiles hold it; null when they hold none.
    auto find_baked_area(const hpp::uuid& id) const -> const nav_area_volume*;
    /// Hands the runtime builder the world it hears finished builds from.
    void connect_runtime(nav_world& world);
    /// Gives @p world the project's agent types, tile size, search budget and area costs; returns the commit's budget.
    auto apply_settings(rtti::context& ctx, nav_world& world) -> nav_sync_budget;
    /// The cameras and the first agents of @p registry: where builds matter first.
    static auto get_build_views(entt::registry& registry) -> std::vector<math::vec3>;
    /**
     * @brief Removes the volume's tiles @p data does not have from @p world at once, and queues those it has that the
     * world does not hold as built.
     */
    void apply(nav_world& world, const nav_volume_info& volume, const std::shared_ptr<const nav_data>& data);
    /// Puts queued tiles in, nearest the views first, within the budget of @p options.
    void put_pending(nav_world& world, const nav_volume_sync_options& options);
    /**
     * @brief Whether the queued tiles are still in order for @p views: none came since they were sorted, and each view
     * moved less than a quarter of a tile of @p tile_size since.
     */
    auto is_pending_order_current(const std::vector<math::vec3>& views, float tile_size) const -> bool;
    /// Drops the queued tiles of @p owner.
    void drop_pending(uint64_t owner);
    /// The data of @p key when it is at hand; otherwise reads it, at once or on the background pool.
    auto take_data(uint64_t key, bool in_background) -> std::shared_ptr<const nav_data>;
    /// Takes the files the background pool finished reading.
    void take_loaded();
    /// The data of bake @p key read before and still held; none when it is not, with @p unreadable set when its file
    /// could not be read.
    auto find_known(uint64_t key, bool& unreadable) -> std::shared_ptr<const nav_data>;
    /// Keeps what reading bake @p key gave: @p data, or none when the file could not be read or holds another bake.
    auto remember_read(uint64_t key, std::shared_ptr<const nav_data> data) -> std::shared_ptr<const nav_data>;

    std::unordered_map<uint64_t, volume_state> states_;
    std::vector<pending_tile> pending_;
    /// Whether pending_ is in order for pending_views_, the views it was last sorted for.
    bool is_pending_sorted_ = false;
    std::vector<math::vec3> pending_views_;
    std::shared_ptr<load_queue> loads_;
    /// The keys being read, and the files read and not yet taken by a volume.
    std::unordered_set<uint64_t> loading_;
    std::unordered_map<uint64_t, std::shared_ptr<const nav_data>> loaded_;
    std::vector<nav_volume_info> volumes_;
    /// The Mark Volume areas and the links of the frame in play, and those the baked tiles were built with (when play
    /// started, or when their scene loaded): areas by id, links in the order get_nav_link_sources gives.
    std::vector<nav_area_volume> play_areas_;
    std::vector<nav_link_source> play_links_;
    std::vector<nav_area_volume> baked_areas_;
    std::map<hpp::uuid, nav_link_source> baked_link_map_;
    std::vector<nav_link_source> baked_links_;
    /// The hash of each overlay set, by owner.
    std::unordered_map<uint64_t, uint64_t> overlaid_areas_;
    /// The scenes whose volumes the overlays last saw.
    std::unordered_set<scene_group_id> overlay_volume_groups_;
    bool was_playing_ = false;
    /// The area costs last given to the world.
    std::vector<float> area_costs_;
    /// The entity of each Nav Link, by link id, at the last sync_links.
    std::unordered_map<uint32_t, entt::entity> link_entities_;
    nav_runtime_builder runtime_;
    /// The world whose finished builds the runtime builder hears of.
    nav_world* runtime_world_ = nullptr;

    mutable std::mutex mutex_;
    std::unordered_map<uint64_t, std::weak_ptr<const nav_data>> known_;
    std::deque<std::shared_ptr<const nav_data>> recent_;
    std::unordered_set<uint64_t> unreadable_;

    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
};

} // namespace unravel
