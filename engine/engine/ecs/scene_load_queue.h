#pragma once
#include <engine/engine_export.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace unravel
{
class asset_load;
struct scene;

/**
 * @brief The scene switches and reloads asked for and not made yet, which take their turns in the order they were
 * pushed.
 *
 * One whose scene the next would remove at once is not made, so a scene is not loaded, and its scripts not started, for
 * nothing:
 *   - of the switches that wait together the last that can be made is made. One whose load has failed or was cancelled
 *     replaces nothing;
 *   - a reload behind a switch loads that switch's scene in its place, and of several reloads the last is made.
 *
 * Scenes added next to the open one do not go through here: they always load, since their scripts can make what they
 * bring survive a switch (scene::make_persistent). Main thread.
 */
class ENGINE_EXPORT scene_load_queue
{
public:
    /**
     * @brief Queues a switch to a prepared scene.
     * @param load A load of a scene from asset_loader::prepare. It is cancelled when a later switch replaces it.
     * @return The id to take the switch's turn with.
     */
    auto push_switch(std::shared_ptr<asset_load> load) -> uint32_t;

    /**
     * @brief Queues a reload of the scene that is open at its turn.
     * @return The id to take the reload's turn with.
     */
    auto push_reload() -> uint32_t;

    /**
     * @brief Makes a queued switch or reload, or leaves it to a later one by the rules above.
     *
     * To know whether a switch behind it can be made, that switch's load is waited for.
     * @param id The id it was queued under. One that was cleared does nothing.
     * @param target The scene to load into.
     * @param call_callbacks Whether to call the load callbacks.
     */
    void take_turn(uint32_t id, scene& target, bool call_callbacks = true);

    /// Forgets what waits, so its turns do nothing.
    void clear();

private:
    struct waiting_load
    {
        uint32_t id{};
        bool is_reload{};
        /// The scene to load. A reload has one only when a switch before it left its scene to it.
        std::shared_ptr<asset_load> load;
    };

    auto push(bool is_reload, std::shared_ptr<asset_load> load) -> uint32_t;
    auto is_replaced_by_switch(const waiting_load& turn) const -> bool;
    auto is_left_to_reload(const waiting_load& turn) -> bool;
    auto find_last_switch() const -> std::shared_ptr<asset_load>;

    /// In the order they were asked for.
    std::vector<waiting_load> waiting_;
    uint32_t last_id_{};
};

} // namespace unravel
