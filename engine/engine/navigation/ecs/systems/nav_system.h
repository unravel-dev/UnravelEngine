#pragma once
#include <engine/engine_export.h>

#include <context/context.hpp>
#include <engine/frame_times.h>
#include <engine/navigation/nav_data.h>
#include <engine/navigation/nav_settings.h>
#include <engine/navigation/nav_volume_build.h>

#include <entt/entity/fwd.hpp>

#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace unravel
{
class nav_world;

/**
 * @class nav_system
 * @brief Keeps the nav world as the main scene's Nav Mesh Volumes stand, at the commit point
 * (frame_update_priority::navigation_sync): the project's agent types and tile size, each volume's baked tiles read
 * from its file in the compiled cache by its bake key, the tiles of volumes that went removed. Then it runs the world's
 * commit, which swaps in the tiles that finished building.
 *
 * It runs in edit mode and in play alike. While the game plays, a volume set to Bake In Game has no tiles until the game
 * builds them.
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
     * @brief Puts the baked tiles of @p registry's volumes in @p world, as their bake keys name them, and removes the tiles
     * of volumes no longer there. While @p is_playing, Bake In Game volumes start with no tiles. Main thread, at the
     * commit point.
     */
    void sync_volumes(entt::registry& registry, nav_world& world, bool is_playing);

    /// Forgets which data each volume has in the world: the next sync puts it in again.
    void reset_volumes();

    /**
     * @brief While @p is_game_running, gives the Nav Areas in Mark Volume mode that appeared, moved or changed since
     * the game started cost overlays in @p world: the baked tiles hold the areas as the game's first frame found them,
     * after any splash. The end of play takes the overlays away. Main thread, at the commit point.
     */
    void sync_area_overlays(entt::registry& registry, nav_world& world, bool is_game_running);

private:
    struct volume_state
    {
        uint64_t key = 0;
        std::shared_ptr<const nav_data> data;
        bool cleared_for_play = false;
    };

    void on_frame_update(rtti::context& ctx, const frame_times& times);
    /// Sets @p data's tiles in @p world for @p volume and removes the volume's tiles @p data does not have.
    static void apply(nav_world& world, const nav_volume_info& volume, const nav_data& data);

    std::unordered_map<uint64_t, volume_state> states_;
    std::vector<nav_volume_info> volumes_;
    /// Each Mark Volume area's hash when play started, by owner, and the hash of each overlay set since.
    std::unordered_map<uint64_t, uint64_t> play_start_areas_;
    std::unordered_map<uint64_t, uint64_t> overlaid_areas_;
    bool was_playing_ = false;
    /// The area costs last given to the world.
    std::vector<float> area_costs_;

    mutable std::mutex mutex_;
    std::unordered_map<uint64_t, std::weak_ptr<const nav_data>> known_;
    std::deque<std::shared_ptr<const nav_data>> recent_;
    std::unordered_set<uint64_t> unreadable_;

    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
};

} // namespace unravel
