#include "bullet_task_scheduler.h"

#include <base/platform/thread.hpp>

#include <bx/cpu.h>

#include <algorithm>
#include <bitset>
#include <chrono>
#include <numeric>

namespace bullet
{

namespace
{
/// How long a worker looks for the next loop before it sleeps: a step starts loops one right after the other, and
/// waking a thread takes longer than most of them run.
constexpr auto WORKER_AWAKE_TIME = std::chrono::microseconds(100);

/// How long the thread that started a loop looks for the end of its last chunks before it lets other threads run on its
/// core: one of them may be the worker it waits for.
constexpr auto JOIN_SPIN_TIME = std::chrono::microseconds(20);
/// Pauses between two looks at the clock.
constexpr int PAUSES_PER_LOOK = 32;

/// Whether @p is_done came true while the thread looked for it for @p duration.
template<typename Predicate>
auto spin_until(std::chrono::microseconds duration, Predicate is_done) -> bool
{
    const auto give_up_at = std::chrono::steady_clock::now() + duration;
    do
    {
        for(int i = 0; i < PAUSES_PER_LOOK; ++i)
        {
            if(is_done())
            {
                return true;
            }
            bx::cpuRelax();
        }
    } while(std::chrono::steady_clock::now() < give_up_at);
    return false;
}

/// Cores that share a cache are too few to keep a loop on below this: most of it would be left to one thread.
constexpr int MIN_SHARED_CACHE_CORES = 4;

auto count_cores(uint64_t cores) -> int
{
    return int(std::bitset<64>(cores).count());
}

/// The cores the loops of a scheduler of @p thread_count threads stay on, 0 for any.
auto get_loop_cores(int thread_count) -> uint64_t
{
    const uint64_t cores = platform::get_shared_cache_cores();
    const bool has_room = count_cores(cores) >= std::min(thread_count, MIN_SHARED_CACHE_CORES);
    return thread_count > 1 && has_room ? cores : 0;
}

/// The chunks of @p grain_size iterations it takes to cover @p iteration_count.
auto get_chunk_count(int iteration_count, int grain_size) -> int
{
    return (iteration_count + grain_size - 1) / grain_size;
}
} // namespace

task_scheduler::task_scheduler(int thread_count)
    : btITaskScheduler("Unravel")
    , cores_(get_loop_cores(thread_count))
{
    start_workers(std::clamp(thread_count, 1, getMaxNumThreads()) - 1);
}

task_scheduler::~task_scheduler()
{
    stop_workers();
}

auto task_scheduler::get_cores() const -> uint64_t
{
    return cores_;
}

int task_scheduler::getMaxNumThreads() const
{
    const int room = int(BT_MAX_THREAD_COUNT);
    return cores_ == 0 ? room : std::min(room, count_cores(cores_));
}

int task_scheduler::getNumThreads() const
{
    return int(workers_.size()) + 1;
}

void task_scheduler::setNumThreads(int thread_count)
{
    const int count = std::clamp(thread_count, 1, getMaxNumThreads());
    if(count == getNumThreads())
    {
        return;
    }
    stop_workers();
    // Bullet numbers threads as they come and has room for BT_MAX_THREAD_COUNT: the new workers take the numbers of
    // the ones that ended.
    btResetThreadIndexCounter();
    start_workers(count - 1);
}

void task_scheduler::parallelFor(int begin, int end, int grain_size, const btIParallelForBody& body)
{
    const int chunk_count = get_chunk_count(end - begin, grain_size);
    if(!try_begin_loop(chunk_count))
    {
        body.forLoop(begin, end);
        return;
    }
    run_loop({begin, end, grain_size, chunk_count, &body, nullptr});
    end_loop();
}

btScalar task_scheduler::parallelSum(int begin, int end, int grain_size, const btIParallelSumBody& body)
{
    const int chunk_count = get_chunk_count(end - begin, grain_size);
    if(!try_begin_loop(chunk_count))
    {
        return body.sumLoop(begin, end);
    }
    chunk_sums_.assign(size_t(chunk_count), btScalar(0));
    run_loop({begin, end, grain_size, chunk_count, nullptr, &body});
    const btScalar sum = std::accumulate(chunk_sums_.begin(), chunk_sums_.end(), btScalar(0));
    end_loop();
    return sum;
}

void task_scheduler::sleepWorkerThreadsHint()
{
    is_step_over_ = true;
}

void task_scheduler::start_workers(int count)
{
    is_stopping_ = false;
    workers_.reserve(size_t(count));
    for(int i = 1; i <= count; ++i)
    {
        workers_.emplace_back(
            [this, i, loop_number = loop_number_.load()]()
            {
                platform::set_thread_cores(cores_);
                platform::set_pool_thread_name("physics", uint32_t(i));
                work(i, loop_number);
            });
    }
}

void task_scheduler::stop_workers()
{
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        is_stopping_ = true;
    }
    wake_.notify_all();
    for(auto& worker : workers_)
    {
        worker.join();
    }
    workers_.clear();
}

void task_scheduler::work(int index, uint32_t loop_number)
{
    while(const auto next = wait_for_loop(loop_number))
    {
        loop_number = *next;
        run_chunks(index);
    }
}

auto task_scheduler::wait_for_loop(uint32_t seen) -> hpp::optional<uint32_t>
{
    const auto is_over = [&]()
    {
        return loop_number_ != seen || is_stopping_;
    };
    spin_until(WORKER_AWAKE_TIME,
               [&]()
               {
                   return is_over() || is_step_over_;
               });
    if(!is_over())
    {
        sleep(is_over);
    }
    if(is_stopping_)
    {
        return {};
    }
    return loop_number_.load();
}

template<typename Predicate>
void task_scheduler::sleep(Predicate is_over)
{
    std::unique_lock<std::mutex> lock(mutex_);
    // Counted before the last look at the number: run_loop moves the number on before it looks at the count, so one of
    // the two always sees the other.
    ++sleeping_workers_;
    if(!is_over())
    {
        // Until a loop asks for one more worker, not for the number to move: any worker answers a call, and a call that
        // reached one which has run that loop already would be lost.
        wake_.wait(lock,
                   [this]()
                   {
                       return called_workers_ > 0 || is_stopping_;
                   });
    }
    // The loop that called took the worker off the count.
    if(called_workers_ > 0)
    {
        --called_workers_;
    }
    else
    {
        --sleeping_workers_;
    }
}

void task_scheduler::run_chunks(int index)
{
    const int share_count = share_count_;
    for(int i = 0; i < share_count; ++i)
    {
        run_share((index + i) % share_count);
    }
}

void task_scheduler::run_share(int index)
{
    auto& untaken = shares_[size_t(index)].untaken;
    int finished = 0;
    int count = untaken.load(std::memory_order_relaxed);
    while(count > 0)
    {
        if(untaken.compare_exchange_weak(count, count - 1, std::memory_order_acquire, std::memory_order_relaxed))
        {
            run_chunk(get_first_chunk(index) + count - 1);
            ++finished;
            count = untaken.load(std::memory_order_relaxed);
        }
    }
    // The loop cannot end before this, so the chunks taken above were all of the same one.
    if(finished > 0)
    {
        unfinished_chunks_.fetch_sub(finished, std::memory_order_release);
    }
}

void task_scheduler::run_chunk(int chunk)
{
    const int begin = loop_.begin + chunk * loop_.grain_size;
    const int end = std::min(begin + loop_.grain_size, loop_.end);
    if(loop_.for_body != nullptr)
    {
        loop_.for_body->forLoop(begin, end);
        return;
    }
    chunk_sums_[size_t(chunk)] = loop_.sum_body->sumLoop(begin, end);
}

auto task_scheduler::get_first_chunk(int index) const -> int
{
    return int(int64_t(loop_.chunk_count) * index / share_count_);
}

void task_scheduler::run_loop(const loop& next)
{
    loop_ = next;
    unfinished_chunks_.store(next.chunk_count, std::memory_order_relaxed);
    share_count_ = std::min(getNumThreads(), next.chunk_count);
    for(int i = 0; i < share_count_; ++i)
    {
        shares_[size_t(i)].untaken.store(get_first_chunk(i + 1) - get_first_chunk(i), std::memory_order_release);
    }
    if(is_step_over_)
    {
        is_step_over_ = false;
    }
    ++loop_number_;
    wake_workers(next.chunk_count - 1);
    run_chunks(0);
    wait_for_unfinished_chunks();
}

void task_scheduler::wait_for_unfinished_chunks() const
{
    const auto is_done = [this]()
    {
        return unfinished_chunks_.load(std::memory_order_acquire) == 0;
    };
    while(!spin_until(JOIN_SPIN_TIME, is_done))
    {
        std::this_thread::yield();
    }
}

void task_scheduler::wake_workers(int count)
{
    const auto get_missing = [&]()
    {
        const int sleeping = sleeping_workers_;
        const int awake = int(workers_.size()) - sleeping;
        return std::clamp(count - awake, 0, sleeping);
    };
    if(get_missing() == 0)
    {
        return;
    }
    int called = 0;
    {
        // Every worker on the count waits by now, as it holds the mutex until it does: the notifications reach them.
        const std::lock_guard<std::mutex> lock(mutex_);
        called = get_missing();
        sleeping_workers_ -= called;
        called_workers_ += called;
    }
    for(int i = 0; i < called; ++i)
    {
        wake_.notify_one();
    }
}

auto task_scheduler::try_begin_loop(int chunk_count) -> bool
{
    return chunk_count > 1 && !workers_.empty() && !is_looping_.exchange(true, std::memory_order_acquire);
}

void task_scheduler::end_loop()
{
    is_looping_.store(false, std::memory_order_release);
}

} // namespace bullet
