/*
 * Suite for the threads Bullet's step runs on (engine/engine/physics/backend/bullet/bullet_task_scheduler.h).
 *
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "bullet task scheduler"
 *
 * These pin what Bullet relies on:
 *   - a loop runs each of its iterations once, whatever its size, its grain and the number of threads;
 *   - a loop returns only once every part of it has run, however long one takes;
 *   - a sum is the same each time;
 *   - workers that fell asleep between two loops come back for the next one;
 *   - a loop inside a loop runs inline;
 *   - the backend steps on this scheduler, never on Bullet's own, whose threads several processes would share.
 */

#include "../tests.h"

#include <base/platform/thread.hpp>
#include <concurrency/threading_mode.h>
#include <engine/physics/backend/bullet/bullet_task_scheduler.h>
#include <engine/physics/backend/physics_backend.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace unravel::test;
using namespace unravel;

namespace
{

/// More than the workers stay awake for after a loop.
constexpr auto WORKERS_SLEEP_AFTER = std::chrono::milliseconds(5);

/// A body made of a function of the iterations' range.
template<typename Function>
struct loop_body final : btIParallelForBody
{
    explicit loop_body(Function f) : function(std::move(f))
    {
    }

    void forLoop(int begin, int end) const override
    {
        function(begin, end);
    }

    Function function;
};

template<typename Function>
struct sum_body final : btIParallelSumBody
{
    explicit sum_body(Function f) : function(std::move(f))
    {
    }

    btScalar sumLoop(int begin, int end) const override
    {
        return function(begin, end);
    }

    Function function;
};

/// A scheduler Bullet uses while it lives, which makes the calling thread Bullet's main one.
struct installed_scheduler
{
    explicit installed_scheduler(int thread_count) : scheduler(thread_count)
    {
        btSetTaskScheduler(&scheduler);
    }

    ~installed_scheduler()
    {
        btSetTaskScheduler(nullptr);
    }

    bullet::task_scheduler scheduler;
};

/// Whether a loop of @p count iterations from @p begin runs each of them once.
auto runs_each_once(btITaskScheduler& scheduler, int begin, int count, int grain_size) -> bool
{
    std::vector<std::atomic<int>> runs(static_cast<size_t>(count));
    std::atomic<bool> is_inside{true};
    const loop_body body(
        [&](int from, int to)
        {
            for(int i = from; i < to; ++i)
            {
                if(i < begin || i >= begin + count)
                {
                    is_inside = false;
                    return;
                }
                ++runs[static_cast<size_t>(i - begin)];
            }
        });
    scheduler.parallelFor(begin, begin + count, grain_size, body);
    for(const auto& run : runs)
    {
        if(run != 1)
        {
            return false;
        }
    }
    return is_inside;
}

void test_each_iteration_runs_once()
{
    for(const int thread_count : {1, 2, 5, 16})
    {
        installed_scheduler installed(thread_count);
        bool is_right = true;
        for(int round = 0; round < 200; ++round)
        {
            for(const int count : {0, 1, 2, 3, 17, 64, 1000})
            {
                is_right = is_right && runs_each_once(installed.scheduler, round - 100, count, 1 + round % 7);
            }
        }
        check(is_right, std::to_string(thread_count) + " threads run each iteration of a loop once");
    }
}

void test_a_loop_waits_for_its_slowest_part()
{
    installed_scheduler installed(4);
    constexpr int PART_COUNT = 8;
    std::atomic<int> finished{0};
    const loop_body body(
        [&](int begin, int /*end*/)
        {
            // A part a busy machine holds back.
            if(begin % 4 == 1)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
            }
            ++finished;
        });
    installed.scheduler.parallelFor(0, PART_COUNT, 1, body);
    check_eq(finished.load(), PART_COUNT, "a loop returns once every part has run");
}

void test_a_sum_is_the_same_each_time()
{
    installed_scheduler installed(8);
    // Terms of very different sizes: another order of adding them gives another sum.
    const sum_body body(
        [](int begin, int end) -> btScalar
        {
            btScalar sum(0);
            for(int i = begin; i < end; ++i)
            {
                sum += btScalar(i % 2 == 0 ? 1.0e7 : 0.37) / btScalar(i + 1);
            }
            return sum;
        });
    constexpr int TERM_COUNT = 5000;
    constexpr int GRAIN_SIZE = 13;
    btScalar expected(0);
    for(int i = 0; i < TERM_COUNT; i += GRAIN_SIZE)
    {
        expected += body.sumLoop(i, std::min(i + GRAIN_SIZE, TERM_COUNT));
    }
    bool is_same = true;
    for(int round = 0; round < 500; ++round)
    {
        is_same = is_same && installed.scheduler.parallelSum(0, TERM_COUNT, GRAIN_SIZE, body) == expected;
    }
    check(is_same, "a sum adds its parts in their order every time");
}

/// Whether two threads are inside one loop at once: each part waits for another one to start.
auto is_shared_by_threads(btITaskScheduler& scheduler) -> bool
{
    std::atomic<int> inside{0};
    std::atomic<bool> is_shared{true};
    const loop_body body(
        [&](int /*begin*/, int /*end*/)
        {
            ++inside;
            // Looks again at once, as the pauses between the loops are to be what a test asks for.
            const auto give_up_at = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while(inside < 2 && is_shared)
            {
                is_shared = std::chrono::steady_clock::now() < give_up_at;
                std::this_thread::yield();
            }
        });
    scheduler.parallelFor(0, 2, 1, body);
    return is_shared;
}

void test_sleeping_workers_come_back()
{
    installed_scheduler installed(3);
    bool is_shared = true;
    for(int round = 0; round < 40 && is_shared; ++round)
    {
        std::this_thread::sleep_for(WORKERS_SLEEP_AFTER);
        is_shared = is_shared_by_threads(installed.scheduler);
    }
    check(is_shared, "workers asleep since the last loop take part in the next one");
}

/// Loops that start just when the workers fall asleep: none of them may be missed, whichever worker a wake-up reaches.
void test_no_wake_up_is_lost()
{
    installed_scheduler installed(3);
    const loop_body nothing([](int /*begin*/, int /*end*/) {});
    bool is_shared = true;
    for(int round = 0; round < 6000 && is_shared; ++round)
    {
        // Around the time a worker stays awake for.
        const auto start_at = std::chrono::steady_clock::now() + std::chrono::microseconds(80 + round % 60);
        while(std::chrono::steady_clock::now() < start_at)
        {
        }
        // One worker comes for the first loop. The second loop asks for both, and the one that is awake may run all of
        // it before the other one woke up. The third finds a worker whatever happened to the second one's calls.
        is_shared = is_shared_by_threads(installed.scheduler);
        installed.scheduler.parallelFor(0, 3, 1, nothing);
        is_shared = is_shared && is_shared_by_threads(installed.scheduler);
    }
    check(is_shared, "a loop that starts while the workers fall asleep gets its threads");
}

void test_a_loop_inside_a_loop_runs_inline()
{
    installed_scheduler installed(4);
    std::atomic<int> inner_runs{0};
    std::atomic<bool> is_inline{true};
    const loop_body outer(
        [&](int /*begin*/, int /*end*/)
        {
            const auto thread = std::this_thread::get_id();
            const loop_body inner(
                [&](int begin, int end)
                {
                    inner_runs += end - begin;
                    if(std::this_thread::get_id() != thread)
                    {
                        is_inline = false;
                    }
                });
            installed.scheduler.parallelFor(0, 100, 1, inner);
        });
    installed.scheduler.parallelFor(0, 20, 1, outer);
    check(is_inline, "a loop inside a loop stays on its thread");
    check_eq(inner_runs.load(), 2000, "a loop inside a loop runs whole");
}

void test_the_thread_count_changes()
{
    installed_scheduler installed(2);
    check_eq(installed.scheduler.getNumThreads(), 2, "the scheduler has the threads it was asked for");
    const int most = installed.scheduler.getMaxNumThreads();
    for(const int thread_count : {1, most, 2, 1000, 0})
    {
        installed.scheduler.setNumThreads(thread_count);
        check_eq(installed.scheduler.getNumThreads(), std::clamp(thread_count, 1, most), "the thread count is what was set, within the limits");
        check(runs_each_once(installed.scheduler, 0, 300, 2), "loops run whole after the thread count changed");
    }
}

/// The cores the calling thread may run on, 0 where the system does not say.
auto get_thread_cores() -> uint64_t
{
    const auto cores = platform::set_thread_cores(platform::get_shared_cache_cores());
    platform::set_thread_cores(cores);
    return cores;
}

void test_the_calling_thread_keeps_its_cores()
{
    const auto before = get_thread_cores();
    installed_scheduler installed(4);
    check_eq(get_thread_cores(), before, "the thread that makes a scheduler still runs where it did");
    {
        const platform::thread_cores_scope beside_workers(installed.scheduler.get_cores());
        const auto during = installed.scheduler.get_cores() != 0 ? installed.scheduler.get_cores() : before;
        check_eq(get_thread_cores(), during, "it stays beside the workers for a step");
    }
    check_eq(get_thread_cores(), before, "it runs where it did once the step is over");
}

void test_the_backend_steps_on_it()
{
    auto backend = create_physics_backend(physics_backend_type::bullet);
    backend->init();
    auto* used = btGetTaskScheduler();
    if(is_single_threaded())
    {
        check(used == btGetSequentialTaskScheduler(), "with no worker threads Bullet steps on the calling one");
    }
    else
    {
        check(dynamic_cast<bullet::task_scheduler*>(used) != nullptr, "Bullet steps on the engine's scheduler");
    }
    backend->deinit();
    check(btGetTaskScheduler() == nullptr, "the backend takes its scheduler along");
}

void run_bullet_task_scheduler_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_each_iteration_runs_once());
    RUN_CASE(test_a_loop_waits_for_its_slowest_part());
    RUN_CASE(test_a_sum_is_the_same_each_time());
    RUN_CASE(test_sleeping_workers_come_back());
    RUN_CASE(test_no_wake_up_is_lost());
    RUN_CASE(test_a_loop_inside_a_loop_runs_inline());
    RUN_CASE(test_the_thread_count_changes());
    RUN_CASE(test_the_calling_thread_keeps_its_cores());
    RUN_CASE(test_the_backend_steps_on_it());
}

} // namespace

REGISTER_TEST_SUITE("bullet task scheduler", run_bullet_task_scheduler_suite)
