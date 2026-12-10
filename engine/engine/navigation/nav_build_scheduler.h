#pragma once
#include <engine/engine_export.h>

#include <engine/navigation/nav_tile_builder.h>

#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <unordered_map>
#include <vector>

namespace unravel
{

/// A request to build one tile of one agent type's mesh for its owner (a volume).
struct nav_build_request
{
    uint32_t agent_type = 0;
    uint64_t owner = 0;
    /// What the tile is built from, recorded with the tile: a later build from the same hash would make the same bytes.
    uint64_t source_hash = 0;
    nav_tile_input input;
};

/// A finished build that is still the latest one asked for its tile.
struct nav_build_result
{
    uint32_t agent_type = 0;
    uint64_t owner = 0;
    uint64_t source_hash = 0;
    uint64_t generation = 0;
    nav_tile_output output;
};

/// Where tile builds run.
enum class nav_schedule_mode : uint8_t
{
    /// On the background pool, each worker building whole tiles.
    workers,
    /// On the main thread, a stage at a time within the budget run_budget is given: the single-threaded players.
    main_thread,
};

struct nav_scheduler_settings
{
    nav_schedule_mode mode = nav_schedule_mode::workers;
    /// The most tiles building at once on the background pool; 0 for one per thread of the pool.
    uint32_t max_workers = 0;

    /// Main thread in the single-threaded mode, workers otherwise.
    static auto make_default() -> nav_scheduler_settings;
};

/**
 * @class nav_build_scheduler
 * @brief Runs tile builds and hands the finished ones back without either side waiting.
 *
 * Every request takes the next generation of the scheduler: a new request for a tile makes every older build of it
 * stale, and a stale result is dropped when taken. A tile never builds twice at once: a request for a tile that is building waits for that build to
 * end, and only the latest waiting request runs. Requests, results and cancels belong to the main thread; workers
 * touch only the job and result queues.
 */
class ENGINE_EXPORT nav_build_scheduler
{
public:
    explicit nav_build_scheduler(nav_scheduler_settings settings = nav_scheduler_settings::make_default());
    ~nav_build_scheduler();
    nav_build_scheduler(const nav_build_scheduler&) = delete;
    auto operator=(const nav_build_scheduler&) -> nav_build_scheduler& = delete;

    auto get_settings() const -> const nav_scheduler_settings&;

    /// Queues a build of the request's tile, superseding every older request for it.
    void request(nav_build_request request);

    /// Makes every queued and running build of @p owner's tiles stale: none of them is handed back.
    void cancel_owner(uint64_t owner);

    /// Makes the queued and running builds of @p owner's tile at @p coord of @p agent_type stale.
    void cancel_tile(uint32_t agent_type, uint64_t owner, const nav_tile_coord& coord);

    /// Makes every queued and running build stale.
    void cancel_all();

    /// In main-thread mode, runs build stages until @p budget is spent, at least one stage when any is waiting. Does
    /// nothing in workers mode.
    void run_budget(std::chrono::microseconds budget);

    /// Moves up to @p max_count finished builds that are still current into @p out, in the order they finished, and
    /// starts the requests that waited for them. Returns how many it moved.
    auto take_finished(size_t max_count, std::vector<nav_build_result>& out) -> size_t;

    /// Tiles requested and not yet taken back (queued, building, or finished and not taken).
    auto get_pending_count() const -> size_t;

    /// Whether nothing is queued, building or waiting to be taken.
    auto is_idle() const -> bool;

private:
    struct tile_key
    {
        uint32_t agent_type = 0;
        uint64_t owner = 0;
        nav_tile_coord coord;

        friend auto operator==(const tile_key& lhs, const tile_key& rhs) -> bool = default;
    };
    struct tile_key_hash
    {
        auto operator()(const tile_key& key) const noexcept -> size_t;
    };
    struct tile_slot
    {
        /// The generation of the latest request for the tile.
        uint64_t generation = 0;
        /// The generation of the build in flight, while running: a result of any other is an orphan of a cancel.
        uint64_t running_generation = 0;
        bool running = false;
        std::unique_ptr<nav_build_request> waiting;
    };
    struct job_item;
    struct shared_state;

    static auto make_key(const nav_build_request& request) -> tile_key;
    void launch(const tile_key& key, uint64_t generation, nav_build_request request);
    void start_workers();
    static void run_worker(const std::shared_ptr<shared_state>& shared);

    nav_scheduler_settings settings_;
    /// Counts every request and cancel: a generation is never given twice, so a result from before a cancel never
    /// passes for a later request of its tile.
    uint64_t next_generation_ = 0;
    std::unordered_map<tile_key, tile_slot, tile_key_hash> slots_;
    /// Main-thread mode: the jobs waiting, the first one possibly part built.
    std::deque<std::unique_ptr<job_item>> main_queue_;
    std::shared_ptr<shared_state> shared_;
};

} // namespace unravel
