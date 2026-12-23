#pragma once

#include <LinearMath/btThreads.h>

#include <hpp/optional.hpp>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace bullet
{

/**
 * @brief Runs Bullet's parallel loops on worker threads of its own and on the thread that starts the loop.
 *
 * Takes the place of btCreateDefaultTaskScheduler(), which cannot be relied on in two ways. On Windows its threads
 * wait on named system events, which every process that runs Bullet shares: they take each other's wake-ups and hang.
 * And it returns from a loop after 100 ms even while a worker still runs a part of it. Here nothing is shared
 * between processes, and a loop returns once every part of it has run.
 *
 * Every thread takes its own share of a loop's chunks first, the same one in every loop of a size, so that the loops of
 * a step find their bodies and contacts in the caches of the cores that worked on them last. Then it takes what the
 * others did not get to. The workers stay on cores that share their last cache (get_cores()), where a system has
 * enough of them; whoever steps a world keeps its thread there for the step.
 *
 * One loop runs at a time. A loop started inside another one, or on a second thread meanwhile, runs inline.
 */
class task_scheduler final : public btITaskScheduler
{
public:
    /**
     * @brief Starts the workers. Make and destroy it on Bullet's main thread.
     * @param thread_count The threads that run a loop, the one that starts it included. At most getMaxNumThreads().
     */
    explicit task_scheduler(int thread_count);
    ~task_scheduler() override;

    task_scheduler(const task_scheduler&) = delete;
    auto operator=(const task_scheduler&) -> task_scheduler& = delete;

    /// The cores the workers stay on, a bit per core; 0 when they run anywhere (platform::thread_cores_scope).
    auto get_cores() const -> uint64_t;
    /// What Bullet has room for, or the cores the workers stay on where those are fewer.
    int getMaxNumThreads() const override;
    int getNumThreads() const override;
    /// Ends the workers and starts the ones asked for. Call it from Bullet's main thread, with no loop running.
    void setNumThreads(int thread_count) override;
    void parallelFor(int begin, int end, int grain_size, const btIParallelForBody& body) override;
    /// The parts are summed up in their order, so the same loop always gives the same sum.
    btScalar parallelSum(int begin, int end, int grain_size, const btIParallelSumBody& body) override;
    /// Bullet calls it after each step: the workers sleep at once instead of looking for another loop.
    void sleepWorkerThreadsHint() override;

private:
    /// The loop the threads run, cut into chunks of its grain size. One of the bodies is set.
    struct loop
    {
        int begin{};
        int end{};
        int grain_size{};
        int chunk_count{};
        const btIParallelForBody* for_body{};
        const btIParallelSumBody* sum_body{};
    };

    /// A share of the loop's chunks, on a cache line of its own.
    struct alignas(64) share
    {
        /// The chunks of the share nobody took yet. They go from the last one to the first.
        std::atomic<int> untaken{0};
    };

    void start_workers(int count);
    void stop_workers();
    /// What the worker of share @p index does until it is to end.
    void work(int index, uint32_t loop_number);
    /// Blocks until a loop after number @p seen starts and returns its number. Nothing when the workers are to end.
    auto wait_for_loop(uint32_t seen) -> hpp::optional<uint32_t>;
    /// Sleeps until a loop calls for the worker, unless @p is_over says that there is no reason to.
    template<typename Predicate>
    void sleep(Predicate is_over);
    /// Runs the chunks of share @p index, then the ones left in the others.
    void run_chunks(int index);
    void run_share(int index);
    void run_chunk(int chunk);
    /// The first chunk of share @p index. For the one after the last share, the count of all chunks.
    auto get_first_chunk(int index) const -> int;
    /// Runs @p next on every thread and returns when all its chunks have run.
    void run_loop(const loop& next);
    void wait_for_unfinished_chunks() const;
    void wake_workers(int count);
    /// Whether a loop of @p chunk_count chunks may run on the workers. Then it is the loop that runs, until end_loop().
    auto try_begin_loop(int chunk_count) -> bool;
    void end_loop();

    uint64_t cores_{};
    std::vector<std::thread> workers_;
    /// A loop runs: any other one runs inline.
    std::atomic<bool> is_looping_{false};
    /// Written only between loops, when no thread holds a chunk. A thread reads it only while it holds one.
    loop loop_{};
    /// What each chunk of a sum came to.
    std::vector<btScalar> chunk_sums_;

    /// The first is for the thread that starts the loops, the others are for the workers.
    std::array<share, BT_MAX_THREAD_COUNT> shares_;
    /// The shares the loop is cut into: one per thread, or per chunk where those are fewer.
    std::atomic<int> share_count_{1};
    /// Chunks that did not finish yet.
    alignas(64) std::atomic<int> unfinished_chunks_{0};
    /// The number of the loop that started last, which waiting workers look at.
    alignas(64) std::atomic<uint32_t> loop_number_{0};
    /// The step is over: looking for another loop is of no use until the next one.
    std::atomic<bool> is_step_over_{false};
    std::atomic<bool> is_stopping_{false};

    /// Workers asleep on wake_ that no loop called yet. Changes with the mutex held.
    alignas(64) std::atomic<int> sleeping_workers_{0};
    std::mutex mutex_;
    /// Calls for a worker that none answered yet. Read and changed with the mutex held.
    int called_workers_{0};
    std::condition_variable wake_;
};

} // namespace bullet
