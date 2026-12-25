#pragma once

#include <context/context.hpp>
#include <engine/frame_times.h>
#include <engine/terrain/terrain_bake.h>
#include <engine/terrain/terrain_modifiers.h>

#include <concurrency/concurrentqueue.h>
#include <entt/entity/fwd.hpp>

#include <chrono>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>

namespace unravel
{

class scene;

/**
 * @class terrain_bake_service
 * @brief Keeps every terrain of the editor's scenes baked as its modifiers stand.
 *
 * Each frame in edit mode it takes each terrain's bake request (its layout and modifiers, a cheap hash of their
 * settings); when that changed, it bakes on a worker thread - or finds the bake already made - and hands the result
 * back: the terrain system publishes it and the terrain's component takes its bake key. One bake per terrain runs at a
 * time; a change during it is baked when it ends. The baked file is written to the compiled cache once the terrain
 * has held still for a moment, so a drag writes one file, not one a frame.
 */
class terrain_bake_service
{
public:
    terrain_bake_service();
    ~terrain_bake_service();

    auto init(rtti::context& ctx) -> bool;
    auto deinit(rtti::context& ctx) -> bool;

    /// Whether a bake runs or waits for any terrain.
    auto is_busy() const -> bool;

    /// How many times every terrain's request was compared with none skipped for a bake still running: a change made
    /// before a count is in the bakes started by the next one.
    auto get_check_count() const -> uint64_t
    {
        return check_count_;
    }

    /// The images the bakes read, where the terrain brushes pin what they paint before it is written.
    auto get_image_cache() const -> const std::shared_ptr<terrain_image_cache>&
    {
        return images_;
    }

    /// Makes the next frame compare every terrain's request at once, rather than at the next interval: a brush's
    /// change shows without waiting.
    void request_check()
    {
        checked_ = {};
    }

private:
    void on_frame_update(rtti::context& ctx, const frame_times& times);
    /// Takes what finished bakes handed back.
    void take_finished(rtti::context& ctx);
    /// Starts a bake for each terrain of @p scn whose request changed and has none running. False when a terrain was
    /// skipped because its bake still runs.
    auto request_bakes(rtti::context& ctx, scene& scn) -> bool;
    /// Writes the files of bakes that held still long enough.
    void write_settled(std::chrono::steady_clock::time_point now);

    /// A terrain of a scene.
    using terrain_ref = std::pair<const scene*, entt::entity>;

    struct terrain_state
    {
        /// The signature of the request last baked or being baked.
        uint64_t signature = 0;
        /// Bumped by each bake started: a result of an older one is dropped.
        uint64_t generation = 0;
        bool in_flight = false;
        /// A bake whose file is not written yet, and when it was made.
        std::shared_ptr<const terrain_data> unwritten;
        std::chrono::steady_clock::time_point made{};
        /// The files written for the terrain this session, oldest first: older ones than the last two are removed.
        std::deque<uint64_t> written;
        /// The last bake and the prepared request it was made from: the next bake makes again only the tiles the
        /// change between the two requests reaches.
        std::shared_ptr<const terrain_bake_request> last_request;
        std::shared_ptr<const terrain_data> last_data;
    };

    struct finished_bake
    {
        terrain_ref terrain{};
        uint64_t generation = 0;
        std::shared_ptr<const terrain_data> data;
        /// The prepared request it was made from.
        std::shared_ptr<const terrain_bake_request> request;
        /// Whether the bake lies in its file. One found in memory may not: the terrain that was to write it can go
        /// first, as every entity does when its scene reloads.
        bool has_file = false;
    };

    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
    std::map<terrain_ref, terrain_state> states_;
    /// Shared with running bakes, which may outlive the service at shutdown.
    std::shared_ptr<moodycamel::ConcurrentQueue<finished_bake>> finished_ =
        std::make_shared<moodycamel::ConcurrentQueue<finished_bake>>();
    std::shared_ptr<terrain_image_cache> images_ = std::make_shared<terrain_image_cache>();
    /// When the terrains' requests were last compared: a request reads its images' file times.
    std::chrono::steady_clock::time_point checked_{};
    uint64_t check_count_ = 0;
};

} // namespace unravel
