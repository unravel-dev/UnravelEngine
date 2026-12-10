#include "nav_build_scheduler.h"

#include <concurrency/concurrentqueue.h>
#include <concurrency/parallel.h>
#include <concurrency/threading_mode.h>

#include <algorithm>
#include <atomic>

namespace unravel
{

struct nav_build_scheduler::job_item
{
    tile_key key;
    uint64_t generation = 0;
    uint64_t source_hash = 0;
    nav_tile_job job;

    job_item(const tile_key& k, uint64_t g, uint64_t hash, nav_tile_input input)
        : key(k)
        , generation(g)
        , source_hash(hash)
        , job(std::move(input))
    {
    }

    auto make_result() -> nav_build_result
    {
        nav_build_result result;
        result.agent_type = key.agent_type;
        result.owner = key.owner;
        result.source_hash = source_hash;
        result.generation = generation;
        result.output = std::move(job.get_output());
        return result;
    }
};

/// What the workers share with the scheduler. Kept alive by every worker, so a scheduler that goes while tiles build
/// leaves them to finish into queues nobody reads.
struct nav_build_scheduler::shared_state
{
    moodycamel::ConcurrentQueue<std::unique_ptr<job_item>> ready;
    /// Built jobs, whole: their sources hold meshes and other assets, which are let go on the main thread.
    moodycamel::ConcurrentQueue<std::unique_ptr<job_item>> finished;
    /// Jobs in the ready queue: counted around each enqueue and dequeue, so a worker that is about to stop sees a job
    /// queued after its last look.
    std::atomic<int64_t> queued{0};
    std::atomic<uint32_t> active_workers{0};
    uint32_t max_workers = 1;
};

auto nav_scheduler_settings::make_default() -> nav_scheduler_settings
{
    nav_scheduler_settings settings;
    settings.mode = is_single_threaded() ? nav_schedule_mode::main_thread : nav_schedule_mode::workers;
    return settings;
}

auto nav_build_scheduler::tile_key_hash::operator()(const tile_key& key) const noexcept -> size_t
{
    size_t hash = std::hash<nav_tile_coord>{}(key.coord);
    hash ^= std::hash<uint64_t>{}(key.owner) + 0x9e3779b97f4a7c15ull + (hash << 6u) + (hash >> 2u);
    hash ^= std::hash<uint32_t>{}(key.agent_type) + 0x9e3779b97f4a7c15ull + (hash << 6u) + (hash >> 2u);
    return hash;
}

nav_build_scheduler::nav_build_scheduler(nav_scheduler_settings settings)
    : settings_(settings)
    , shared_(std::make_shared<shared_state>())
{
    // A process with no worker threads builds on the main thread whatever was asked.
    if(is_single_threaded())
    {
        settings_.mode = nav_schedule_mode::main_thread;
    }
    if(settings_.mode == nav_schedule_mode::workers)
    {
        const auto pool_threads = uint32_t(poolstl::get_background_pool().get_num_threads());
        shared_->max_workers = std::max(1u, settings_.max_workers > 0 ? std::min(settings_.max_workers, pool_threads)
                                                                       : pool_threads);
    }
}

nav_build_scheduler::~nav_build_scheduler() = default;

auto nav_build_scheduler::get_settings() const -> const nav_scheduler_settings&
{
    return settings_;
}

auto nav_build_scheduler::make_key(const nav_build_request& request) -> tile_key
{
    return {request.agent_type, request.owner, request.input.coord};
}

void nav_build_scheduler::request(nav_build_request request)
{
    const tile_key key = make_key(request);
    auto& slot = slots_[key];
    slot.generation = ++next_generation_;
    if(slot.running)
    {
        slot.waiting = std::make_unique<nav_build_request>(std::move(request));
        return;
    }
    slot.running = true;
    slot.running_generation = slot.generation;
    launch(key, slot.generation, std::move(request));
}

void nav_build_scheduler::launch(const tile_key& key, uint64_t generation, nav_build_request request)
{
    auto item = std::make_unique<job_item>(key, generation, request.source_hash, std::move(request.input));
    if(settings_.mode == nav_schedule_mode::main_thread)
    {
        main_queue_.push_back(std::move(item));
        return;
    }
    shared_->ready.enqueue(std::move(item));
    shared_->queued.fetch_add(1);
    start_workers();
}

void nav_build_scheduler::start_workers()
{
    auto& shared = *shared_;
    while(shared.queued.load() > 0)
    {
        uint32_t active = shared.active_workers.load();
        if(active >= shared.max_workers)
        {
            return;
        }
        if(!shared.active_workers.compare_exchange_weak(active, active + 1))
        {
            continue;
        }
        poolstl::get_background_pool().submit_detach(
            [state = shared_]()
            {
                run_worker(state);
            });
    }
}

void nav_build_scheduler::run_worker(const std::shared_ptr<shared_state>& shared)
{
    for(;;)
    {
        std::unique_ptr<job_item> item;
        while(shared->ready.try_dequeue(item))
        {
            shared->queued.fetch_sub(1);
            item->job.run();
            shared->finished.enqueue(std::move(item));
        }
        shared->active_workers.fetch_sub(1);
        // A job queued after the last look found every worker busy and started none: take it on.
        if(shared->queued.load() <= 0)
        {
            return;
        }
        uint32_t active = shared->active_workers.load();
        do
        {
            if(active >= shared->max_workers)
            {
                return;
            }
        } while(!shared->active_workers.compare_exchange_weak(active, active + 1));
    }
}

void nav_build_scheduler::cancel_owner(uint64_t owner)
{
    for(auto& [key, slot] : slots_)
    {
        if(key.owner == owner)
        {
            slot.generation = ++next_generation_;
            slot.waiting.reset();
        }
    }
    if(settings_.mode != nav_schedule_mode::main_thread)
    {
        return;
    }
    // On the main thread the owner's jobs leave the queue now, so their slots have nothing left to hand back.
    main_queue_.erase(std::remove_if(main_queue_.begin(),
                                     main_queue_.end(),
                                     [&](const std::unique_ptr<job_item>& item)
                                     {
                                         return item->key.owner == owner;
                                     }),
                      main_queue_.end());
    for(auto it = slots_.begin(); it != slots_.end();)
    {
        it = it->first.owner == owner ? slots_.erase(it) : std::next(it);
    }
}

void nav_build_scheduler::cancel_tile(uint32_t agent_type, uint64_t owner, const nav_tile_coord& coord)
{
    const tile_key key{agent_type, owner, coord};
    const auto found = slots_.find(key);
    if(found == slots_.end())
    {
        return;
    }
    found->second.generation = ++next_generation_;
    found->second.waiting.reset();
    if(settings_.mode != nav_schedule_mode::main_thread)
    {
        return;
    }
    main_queue_.erase(std::remove_if(main_queue_.begin(),
                                     main_queue_.end(),
                                     [&](const std::unique_ptr<job_item>& item)
                                     {
                                         return item->key == key;
                                     }),
                      main_queue_.end());
    slots_.erase(found);
}

void nav_build_scheduler::cancel_all()
{
    for(auto& [key, slot] : slots_)
    {
        slot.generation = ++next_generation_;
        slot.waiting.reset();
    }
    if(settings_.mode == nav_schedule_mode::main_thread)
    {
        main_queue_.clear();
        slots_.clear();
    }
}

void nav_build_scheduler::run_budget(std::chrono::microseconds budget)
{
    if(settings_.mode != nav_schedule_mode::main_thread)
    {
        return;
    }
    const auto deadline = std::chrono::steady_clock::now() + budget;
    while(!main_queue_.empty())
    {
        auto& item = main_queue_.front();
        if(!item->job.step())
        {
            shared_->finished.enqueue(std::move(item));
            main_queue_.pop_front();
        }
        if(std::chrono::steady_clock::now() >= deadline)
        {
            return;
        }
    }
}

auto nav_build_scheduler::take_finished(size_t max_count, std::vector<nav_build_result>& out) -> size_t
{
    size_t moved = 0;
    std::unique_ptr<job_item> item;
    while(moved < max_count && shared_->finished.try_dequeue(item))
    {
        const tile_key key = item->key;
        nav_build_result result = item->make_result();
        item.reset();
        const auto found = slots_.find(key);
        if(found == slots_.end())
        {
            continue;
        }
        auto& slot = found->second;
        if(!slot.running || result.generation != slot.running_generation)
        {
            // Built before a cancel that dropped its slot: the slot's own build is still to come.
            continue;
        }
        slot.running = false;
        const bool is_current = result.generation == slot.generation;
        if(is_current)
        {
            out.push_back(std::move(result));
            ++moved;
        }
        if(slot.waiting)
        {
            auto waiting = std::move(slot.waiting);
            slot.running = true;
            slot.running_generation = slot.generation;
            launch(key, slot.generation, std::move(*waiting));
        }
        else
        {
            // Nothing else of the tile is in flight: a newer request would be waiting.
            slots_.erase(found);
        }
    }
    return moved;
}

auto nav_build_scheduler::get_pending_count() const -> size_t
{
    size_t count = 0;
    for(const auto& [key, slot] : slots_)
    {
        count += slot.running ? 1 : 0;
    }
    return count;
}

auto nav_build_scheduler::is_idle() const -> bool
{
    return slots_.empty();
}

} // namespace unravel
