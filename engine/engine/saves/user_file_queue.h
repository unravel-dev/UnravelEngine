#pragma once
#include <engine/engine_export.h>

#include <engine/frame_times.h>

#include <base/basetypes.hpp>
#include <context/context.hpp>
#include <threadpp/thread_pool.h>

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace unravel
{

/// Where a job of the user_file_queue is.
enum class user_file_state : uint8_t
{
    /// Waiting for the jobs asked for before it.
    queued,
    /// Running on a pool thread.
    working,
    /// Done as asked.
    done,
    /// Done: there was nothing to read or delete.
    not_found,
    /// Ended without doing what it was asked: the error says why.
    failed,
    /// Dropped before it ended (a read when play ends), or asked about after play forgot it.
    cancelled,
};

/// @p reason (a system's or a library's message) as a sentence of its own: trimmed, capitalized, ending with a
/// period. For the errors of file jobs, which a player or a developer reads.
ENGINE_EXPORT auto make_reason_sentence(std::string reason) -> std::string;

/// What a job of the user_file_queue ends with.
struct user_file_outcome
{
    user_file_state state{user_file_state::done};
    std::string error;
};

/**
 * @brief Runs the file work for the files a player keeps (preferences and saves) one job at a time, in the order it
 * was asked for, on the pool: a read asked for after a write reads what the write wrote.
 *
 * The main thread never waits on a job, except at two moments where it cannot be helped: when the app goes to the
 * background in the single-threaded mode (the browser stops the frames of a hidden page, so the queued jobs run there,
 * on the one thread), and at deinit, so that quitting never drops a write. With worker threads a job keeps running
 * while the app is in the background.
 */
class ENGINE_EXPORT user_file_queue
{
public:
    /// A job's work, run on a pool thread. A throw ends it failed, with the message as its error.
    using job = std::function<user_file_outcome()>;

    /// What happens to a job asked for during play when the play ends.
    enum class at_play_end : uint8_t
    {
        /// It still runs to its end: a write or a delete, which must not leave a file half done.
        finish,
        /// It is dropped, or its outcome is when it runs already: a read nobody waits for any more.
        cancel,
    };

    /// Connects to the frame, background and play events.
    auto init(rtti::context& ctx) -> bool;
    /// Runs every queued job to its end, and forgets every outcome.
    auto deinit(rtti::context& ctx) -> bool;

    /**
     * @brief Queues @p work. Main thread.
     * @param name The job's name in the profiler.
     * @param when_play_ends What the end of play does to a job asked for during it.
     * @param keeps_outcome Whether its state and error stay readable once it ended; a job nobody asks about (an
     *        internal write) leaves nothing behind.
     * @return The job's id, never 0 and never reused.
     */
    auto push(std::string name, at_play_end when_play_ends, bool keeps_outcome, job work) -> uint32_t;

    /// The state of the job @p id; cancelled for an id play forgot or one that keeps no outcome.
    auto get_state(uint32_t id) const -> user_file_state;
    /// Why the job @p id failed; empty otherwise.
    auto get_error(uint32_t id) const -> std::string;
    /// Whether the job @p id ended: done, not found, failed or cancelled.
    auto is_ended(uint32_t id) const -> bool;
    /// Whether no job is queued or running.
    auto is_idle() const -> bool;
    /// Drops what the queue keeps of the job @p id, once its caller read it or no longer waits: a job still queued or
    /// running runs to its end, and its outcome is not kept. Afterwards it reads cancelled.
    void forget(uint32_t id);

    /// Runs every queued job to its end now: in the single-threaded mode on this thread, otherwise waiting for the
    /// workers. For the moments the class comment names, and for tests. Main thread.
    void finish_all();

    /// Takes the outcome of the running job when it ended, and starts the next. Main thread.
    void on_frame_update(rtti::context& ctx, const frame_times& times);
    /// In the single-threaded mode, runs the queued jobs before the app stops its frames.
    void on_app_enter_background(rtti::context& ctx);
    /// Marks the jobs asked for from here on as the play's.
    void on_play_begin(rtti::context& ctx);
    /// Drops or finishes the play's jobs as each asked, and forgets their ids.
    void on_play_end(rtti::context& ctx);

private:
    struct entry
    {
        uint32_t id{};
        std::string name;
        at_play_end when_play_ends{};
        bool keeps_outcome{};
        /// Whether the end of play or a forget dropped it: it may still run, but its outcome reads cancelled.
        bool is_cancelled{};
        job work;
        tpp::job_future<user_file_outcome> future;
    };

    /// Starts the front job when none runs. Main thread.
    void start_front();
    /// Takes the front job's outcome when its future is ready, and pops it. Whether it did.
    auto take_front_if_ready() -> bool;
    /// Records how @p ended ended.
    void end(entry& ended, user_file_outcome outcome);
    auto is_forgotten(uint32_t id) const -> bool;

    /// The front job runs once started; the others wait in order.
    std::deque<entry> queue_;
    /// How the jobs that keep their outcome ended.
    std::map<uint32_t, user_file_outcome> ended_;
    /// The ids of past plays, first and last of each.
    std::vector<std::pair<uint32_t, uint32_t>> forgotten_;
    uint32_t last_id_{};
    /// The first id of the play running; past the last id outside play.
    uint32_t play_first_id_{1};
    bool is_playing_{};
    std::shared_ptr<int> sentinel_ = std::make_shared<int>(0);
};

} // namespace unravel
