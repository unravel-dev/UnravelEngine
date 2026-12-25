#pragma once
#include <engine/engine_export.h>

#include <chrono>
#include <cstdint>
#include <array>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <vector>
#include <memory>
#include <mutex>
#include <atomic>
#include <algorithm>
#include <type_traits>
#include <hpp/string_view.hpp>
#include <base/platform/thread.hpp>

namespace unravel
{

// ============================================================================
// sample_data - Rolling statistics buffer
// ============================================================================

class sample_data
{
public:
    static constexpr uint32_t num_samples = 500;

    sample_data()
    {
        reset(0.0f);
    }

    auto reset(float value) -> void
    {
        offset_ = 0;
        std::fill(values_.begin(), values_.end(), value);
        min_ = value;
        max_ = value;
        average_ = value;
        sum_ = value * static_cast<float>(num_samples);
        min_index_ = 0;
        max_index_ = 0;
        smart_init_samples_ = smart_init_samples_count;
    }

    auto push_sample(float value) -> void
    {
        if(smart_init_samples_ > 0 && offset_ > smart_init_samples_)
        {
            reset(value);
            smart_init_samples_ = -1;
            return;
        }

        const float old_value = values_[offset_];
        const int32_t current_index = offset_;

        sum_ = sum_ - old_value + value;
        values_[offset_] = value;
        offset_ = (offset_ + 1) % static_cast<int32_t>(num_samples);
        average_ = sum_ / static_cast<float>(num_samples);

        if(min_index_ == current_index)
        {
            min_index_ = 0;
            min_ = values_[0];
            for(int32_t i = 1; i < static_cast<int32_t>(num_samples); ++i)
            {
                if(values_[i] < min_)
                {
                    min_ = values_[i];
                    min_index_ = i;
                }
            }
        }
        else if(value < min_)
        {
            min_ = value;
            min_index_ = current_index;
        }

        if(max_index_ == current_index)
        {
            max_index_ = 0;
            max_ = values_[0];
            for(int32_t i = 1; i < static_cast<int32_t>(num_samples); ++i)
            {
                if(values_[i] > max_)
                {
                    max_ = values_[i];
                    max_index_ = i;
                }
            }
        }
        else if(value > max_)
        {
            max_ = value;
            max_index_ = current_index;
        }
    }

    auto get_values() const -> const float* { return values_.data(); }
    auto get_offset() const -> int32_t { return offset_; }
    auto get_min() const -> float { return min_; }
    auto get_max() const -> float { return max_; }
    auto get_average() const -> float { return average_; }

private:
    static constexpr int32_t smart_init_samples_count = 20;

    int32_t offset_{0};
    std::array<float, num_samples> values_{};
    float min_{0.0f};
    float max_{0.0f};
    float average_{0.0f};
    float sum_{0.0f};
    int32_t min_index_{0};
    int32_t max_index_{0};
    int32_t smart_init_samples_{-1};
};

// ============================================================================
// Timeline profiler data structures
// ============================================================================

constexpr auto fnv1a_hash(const char* str) -> uint32_t
{
    uint32_t hash = 2166136261u;
    for(; *str; ++str)
    {
        hash ^= static_cast<uint32_t>(*str);
        hash *= 16777619u;
    }
    return hash;
}

/// @brief A single profiling event captured during a frame.
struct profile_event
{
    /// String literal from native scopes; null if the label is stored in name_owned.
    const char* name_literal{};
    std::string name_owned{};
    int64_t start_ns{0};
    int64_t end_ns{0};
    int64_t cpu_start_ns{0};
    int64_t cpu_end_ns{0};
    /// Managed memory allocated on the thread while the scope was open. Only the scopes of scripts measure it.
    int64_t allocated_bytes{0};
    uint16_t depth{0};
    uint16_t thread_index{0};
    uint32_t color_hash{0};

    [[nodiscard]] auto name() const -> const char*
    {
        return name_literal ? name_literal : name_owned.c_str();
    }
};

/// @brief Per-thread profiling state: a ring of events the owning thread appends to and the main
/// thread takes from once a frame (take_events()). Neither side ever waits for the other: each
/// one only publishes how far it got. Each time its outermost scope closes, the owner publishes
/// that every event so far is finished; the main thread takes the events up to there and then
/// gives their slots back. A thread inside a scope when the events are taken - the render thread
/// runs out of step with the frame - hands that scope's events over at a later take, once the
/// scope has closed. New events are dropped while the main thread has a full ring left to take.
struct thread_profile_data
{
    /// A power of two, so a position maps to its slot with a mask.
    static constexpr uint32_t capacity = 65536;

    std::array<profile_event, capacity> events{};
    uint16_t thread_index{0};
    /// Owner only: the scopes open now.
    uint16_t depth{0};
    /// What runs in a span that began under more scopes than this stays on the span's own level.
    static constexpr uint32_t max_span_depth = 64;
    /// Owner only: the position of the scope open at each depth.
    std::array<uint64_t, max_span_depth> scope_positions{};
    /// Owner only: the position of the next event, counting every event since registration.
    uint64_t next_position{0};
    /// Owner -> main thread: every event before this position is finished.
    std::atomic<uint64_t> finished_position{0};
    /// Main thread -> owner: every event before this position is taken, so its slot can be filled again.
    std::atomic<uint64_t> taken_position{0};

    static constexpr auto get_slot(uint64_t position) -> uint32_t
    {
        return static_cast<uint32_t>(position & (capacity - 1));
    }

    /// Owner, with no scope open: hands every event so far to the main thread.
    void publish_finished()
    {
        finished_position.store(next_position, std::memory_order_release);
    }

    /// Main thread: calls @a visit with each event finished since the last take, in order, then
    /// gives their slots back to the owner.
    template<typename Visit>
    void take_events(Visit&& visit)
    {
        const uint64_t end = finished_position.load(std::memory_order_acquire);
        for(uint64_t position = taken_position.load(std::memory_order_relaxed); position < end; ++position)
        {
            const profile_event& event = events[get_slot(position)];
            visit(event);
        }
        taken_position.store(end, std::memory_order_release);
    }
};

// ============================================================================
// Frame snapshot and recording state
// ============================================================================

/// @brief Compacted copy of one frame's profiling data across all threads.
struct frame_snapshot
{
    int64_t frame_start_ns{0};
    int64_t frame_end_ns{0};
    int64_t event_min_ns{0};
    int64_t event_max_ns{0};
    /// Managed heap used (e.g. Mono GC) sampled at capture; bytes.
    int64_t cpu_heap_used_bytes{0};
    /// Total GPU memory reported by bgfx at capture; bytes.
    int64_t gpu_memory_used_bytes{0};
    /// Process resident set (RSS / working set) at capture; bytes.
    int64_t process_resident_bytes{0};
    /// Managed memory the script thread allocated since the frame before; bytes.
    int64_t script_allocated_bytes{0};
    /// Garbage collections since the frame before.
    int64_t gc_collections{0};
    /// Wall-clock frame duration in milliseconds (cached at capture for UI).
    float frame_wall_ms{0.0f};
    /// Main-thread busy time in milliseconds (Frame Loop CPU, or longest main root).
    float frame_busy_ms{0.0f};
    /// @c frame_busy_ms / @c frame_wall_ms - fraction of the frame the main thread was running.
    float frame_cpu_ratio{1.0f};

    struct thread_snapshot
    {
        uint16_t thread_index{0};
        std::string name;
        std::vector<profile_event> events;
    };

    std::vector<thread_snapshot> threads;
};

/// @brief What the script runtime counts since it started, read on the script thread.
struct script_memory_counters
{
    /// Managed memory the script thread allocated.
    int64_t allocated_bytes{0};
    int64_t gc_collections{0};
};

/// @brief Turns the script runtime's counters into what each recorded frame added.
class script_memory_meter
{
public:
    /// @brief Sets what reads the counters, or nothing without a runtime.
    void set_reader(std::function<script_memory_counters()> reader);

    /// @brief The next frame counts from here: called after the profiler's own reads, which allocate managed memory
    /// that is no script's.
    void start_frame();

    /// @brief Fills what the frame added since start_frame(). The first frame after a gap has no start and adds
    /// nothing.
    void measure(frame_snapshot& snapshot) const;

    /// @brief A frame passes that is not recorded: nothing is read.
    void skip_frame();

private:
    std::function<script_memory_counters()> reader_;
    std::optional<script_memory_counters> start_;
};

/// @brief A moment on the profiler's clocks: the wall clock and the thread's processor time.
struct profile_time
{
    int64_t wall_ns{0};
    int64_t cpu_ns{0};
};

/// @brief Where a span another runtime measures began. Plain data, which C# keeps as its ProfilerSpanStart.
struct profile_span_start
{
    /// A wall time of 0 when nothing records.
    profile_time time;
    /// The thread's next event when it began: the first one inside the span.
    uint64_t next_position{0};
    /// The scope around it, and how many were open.
    uint64_t scope_position{0};
    uint32_t depth{0};
};

enum class recording_state : uint8_t
{
    stopped,
    recording,
    paused
};

// ============================================================================
// performance_profiler
// ============================================================================

class performance_profiler
{
public:
    struct thread_info
    {
        std::string name;
        std::unique_ptr<thread_profile_data> data;
    };

    /// @brief Adds a span of the calling thread that took @a time_ms and ends now.
    void add_record(hpp::string_view name, float time_ms);

    /// @brief Begins a span of the calling thread. Does nothing while nothing records.
    static auto start_span() -> profile_span_start;

    /// @brief Adds a span of the calling thread that began at @a start and ends now, and moves what ran in it one
    /// level deeper. It holds back no other event while it is open, so it may end in a later frame or never: once the
    /// scope it began in has closed, it holds nothing.
    /// @param allocated_bytes Managed memory allocated during the span.
    static void add_span(hpp::string_view name, const profile_span_start& start, int64_t allocated_bytes);

    /// @brief Sets what reads the script runtime's counters, or nothing without a runtime. swap() calls it once per
    /// recorded frame, on its own thread.
    void set_script_memory_reader(std::function<script_memory_counters()> reader);

    /// @brief End-of-frame: takes every thread's finished events, kept as a snapshot when recording.
    void swap();

    /// @brief Register the calling thread for timeline profiling.
    /// @return Pointer to the thread's profiling data (stable for the thread's lifetime).
    auto register_thread(const std::string& name) -> thread_profile_data*;

    /// @brief All registered threads and their profiling data.
    auto get_threads() const -> const std::deque<thread_info>&;

    /// @brief Frame boundary timestamps for the last completed frame.
    auto get_frame_start_ns() const -> int64_t;
    auto get_frame_end_ns() const -> int64_t;

    /// @brief Recording control.
    void set_recording_state(recording_state state);
    auto get_recording_state() const -> recording_state;

    /// @brief Number of captured frame snapshots available.
    auto get_frame_count() const -> uint32_t;

    /// @brief Access a captured frame snapshot.
    /// @param index 0 = oldest captured, get_frame_count()-1 = newest.
    auto get_frame_snapshot(uint32_t index) const -> const frame_snapshot*;

    /// @brief Selected frame index for UI inspection (-1 = live/latest).
    void set_selected_frame(int32_t index);
    auto get_selected_frame() const -> int32_t;

    /// @brief Clear all captured frame history.
    void clear_history();

    /// @brief Absolute upper bound for @ref set_max_frame_history.
    static constexpr uint32_t max_frame_history_limit = 2000;
    /// @brief Default ring-buffer capacity (keeps histogram/UI cost bounded).
    static constexpr uint32_t default_frame_history = 256;
    /// @brief Minimum allowed capacity.
    static constexpr uint32_t min_frame_history = 64;

    /// @brief Current frame-history ring capacity.
    [[nodiscard]] auto get_max_frame_history() const -> uint32_t;
    /// @brief Resize history capacity, keeping the newest frames when shrinking.
    void set_max_frame_history(uint32_t capacity);

private:
    /// Registering never moves a thread already listed, so swap() reads them without the lock.
    std::deque<thread_info> threads_;
    std::mutex registration_mutex_;
    /// swap(): the threads registered when it began, listed under the lock.
    std::vector<const thread_info*> threads_to_take_;

    int64_t frame_start_ns_{0};
    int64_t frame_end_ns_{0};
    int64_t prev_frame_start_ns_{0};
    int64_t prev_frame_end_ns_{0};

    std::vector<frame_snapshot> frame_history_;
    uint32_t history_write_idx_{0};
    uint32_t history_count_{0};
    uint32_t max_frame_history_{default_frame_history};
    recording_state recording_state_{recording_state::stopped};
    int32_t selected_frame_{-1};
    script_memory_meter script_memory_;

    /// Sets the process-wide capture gate (@ref profiler_process_capture_gate_store).
    void sync_capture_active_to_threads();

    /// @brief Takes the finished events of threads_to_take_; while recording they become the
    /// frame's snapshot.
    void take_frame_events();
};

// ============================================================================
// Thread-local state and inline recording functions
// ============================================================================

inline thread_local thread_profile_data* t_profile_data = nullptr;

/// Process-wide capture flag set from @c performance_profiler::sync_capture_active_to_threads.
/// Checked before TLS in @c profile_begin so idle frames avoid @c get_thread_profile_data() per scope.
[[nodiscard]] inline auto profiler_process_capture_gate_ref() -> std::atomic<uint8_t>&
{
    static std::atomic<uint8_t> process_capture_gate{0};
    return process_capture_gate;
}

[[nodiscard]] inline auto profiler_process_capture_gate_load() -> bool
{
    return profiler_process_capture_gate_ref().load(std::memory_order_relaxed) != 0;
}

inline void profiler_process_capture_gate_store(uint8_t v)
{
    profiler_process_capture_gate_ref().store(v, std::memory_order_relaxed);
}

inline auto get_time_ns() -> int64_t
{
    using clock = std::chrono::high_resolution_clock;
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        clock::now().time_since_epoch())
        .count();
}

/// @brief Register the current thread on first use. @a thread_name if non-null and non-empty is
/// stored as the lane label; otherwise "Thread-{id}" is used. Called at most once per thread (TLS).
auto ensure_thread_registered(const char* thread_name = nullptr) -> thread_profile_data*;

inline auto get_thread_profile_data() -> thread_profile_data*
{
    if(!t_profile_data) [[unlikely]]
    {
        t_profile_data = ensure_thread_registered(nullptr);
    }
    return t_profile_data;
}

/// @brief Resolve TLS data, registering with @a thread_name only if this is the first profiler use
/// on this OS thread (subsequent calls ignore @a thread_name).
inline auto get_thread_profile_data(const char* thread_name) -> thread_profile_data*
{
    if(!t_profile_data) [[unlikely]]
    {
        t_profile_data = ensure_thread_registered(thread_name);
    }
    return t_profile_data;
}

/// @brief Owner: fills the next event of @a data under its open scopes, still open (no end time).
/// Returns its slot, or UINT32_MAX while the main thread has a full ring left to take.
inline auto append_profile_event(thread_profile_data& data,
                                 const char* name_literal,
                                 hpp::string_view name_owned,
                                 int64_t start_ns,
                                 int64_t cpu_start_ns) -> uint32_t
{
    // Acquire: the main thread has finished reading a slot before it is filled again.
    const uint64_t taken_position = data.taken_position.load(std::memory_order_acquire);
    if(data.next_position - taken_position >= thread_profile_data::capacity) [[unlikely]]
    {
        return UINT32_MAX;
    }
    const uint32_t idx = thread_profile_data::get_slot(data.next_position++);
    auto& ev = data.events[idx];
    ev.name_literal = name_literal;
    if(name_literal != nullptr)
    {
        ev.name_owned.clear();
    }
    else
    {
        ev.name_owned.assign(name_owned.data(), name_owned.size());
    }
    ev.start_ns = start_ns;
    ev.cpu_start_ns = cpu_start_ns;
    ev.end_ns = 0;
    ev.cpu_end_ns = 0;
    ev.allocated_bytes = 0;
    ev.depth = data.depth;
    ev.thread_index = data.thread_index;
    ev.color_hash = fnv1a_hash(ev.name());
    return idx;
}

/// @brief Opens a scope on @a data: a string literal name, or a copied one when @a name_literal is null.
inline auto profile_begin_on(thread_profile_data& data, const char* name_literal, hpp::string_view name_owned) -> uint32_t
{
    // The wall clock before the CPU clock, so the CPU interval lies inside the wall interval.
    const int64_t start_ns = get_time_ns();
    const int64_t cpu_start_ns = platform::get_thread_cpu_time_ns();
    const uint32_t idx = append_profile_event(data, name_literal, name_owned, start_ns, cpu_start_ns);
    if(idx != UINT32_MAX)
    {
        if(data.depth < thread_profile_data::max_span_depth)
        {
            data.scope_positions[data.depth] = data.next_position - 1;
        }
        ++data.depth;
    }
    return idx;
}

/// @brief Begin a profiling scope. Returns an event index for profile_end().
inline auto profile_begin(const char* name) -> uint32_t
{
    if(!profiler_process_capture_gate_load()) [[likely]]
    {
        return UINT32_MAX;
    }
    auto* data = get_thread_profile_data();
    return data != nullptr ? profile_begin_on(*data, name, {}) : UINT32_MAX;
}

/// @brief Same as profile_begin(@a name), but the first profiler call on this thread uses
/// @a thread_name for the timeline lane label (e.g. @c "Render" / @c "JobPool-3").
inline auto profile_begin(const char* name, const char* thread_name) -> uint32_t
{
    if(!profiler_process_capture_gate_load()) [[likely]]
    {
        return UINT32_MAX;
    }
    auto* data = get_thread_profile_data(thread_name);
    return data != nullptr ? profile_begin_on(*data, name, {}) : UINT32_MAX;
}

/// @brief Like profile_begin() but copies the label into name_owned (script / dynamic names).
inline auto profile_begin_owned(hpp::string_view name) -> uint32_t
{
    if(!profiler_process_capture_gate_load()) [[likely]]
    {
        return UINT32_MAX;
    }
    auto* data = get_thread_profile_data();
    return data != nullptr ? profile_begin_on(*data, nullptr, name) : UINT32_MAX;
}

/// @brief profile_begin_owned(@a name) with optional lane label on first registration (see profile_begin two-arg).
inline auto profile_begin_owned(hpp::string_view name, const char* thread_name) -> uint32_t
{
    if(!profiler_process_capture_gate_load()) [[likely]]
    {
        return UINT32_MAX;
    }
    auto* data = get_thread_profile_data(thread_name);
    return data != nullptr ? profile_begin_on(*data, nullptr, name) : UINT32_MAX;
}

/// @brief End a profiling scope started by profile_begin(), which allocated @a allocated_bytes of managed memory.
inline void profile_end(uint32_t idx, int64_t allocated_bytes = 0)
{
    if(idx == UINT32_MAX) [[likely]]
    {
        return;
    }
    auto* data = get_thread_profile_data();
    if(!data) [[unlikely]]
    {
        return;
    }

    // The reverse of profile_begin(): the CPU interval lies inside the wall interval, so the busy
    // time can never come out longer than the wall time. Read the other way round, the CPU clock
    // (a system call) could sample after the wall clock and add up to a microsecond.
    const int64_t cpu_end_ns = platform::get_thread_cpu_time_ns();
    const int64_t end_ns = get_time_ns();
    auto& ev = data->events[idx];
    ev.cpu_end_ns = cpu_end_ns;
    ev.end_ns = end_ns;
    ev.allocated_bytes = allocated_bytes;
    if(--data->depth == 0)
    {
        data->publish_finished();
    }
}

// ============================================================================
// RAII scope timer
// ============================================================================

/// @brief Concept to ensure only string literals (char arrays) are accepted.
/// With `const T&` parameter binding, T deduces as `char[N]`.
template<typename T>
concept string_literal = std::is_array_v<std::remove_reference_t<T>> &&
                         std::is_same_v<std::remove_const_t<std::remove_extent_t<std::remove_reference_t<T>>>, char>;

class scope_profile_timer
{
public:
    template<typename T>
        requires string_literal<T>
    explicit scope_profile_timer(const T& name)
        : index_(profile_begin(name))
    {
    }

    ~scope_profile_timer()
    {
        profile_end(index_);
    }

    scope_profile_timer(const scope_profile_timer&) = delete;
    scope_profile_timer(scope_profile_timer&&) = delete;
    auto operator=(const scope_profile_timer&) -> scope_profile_timer& = delete;
    auto operator=(scope_profile_timer&&) -> scope_profile_timer& = delete;

private:
    uint32_t index_;
};

class scope_profile_timer_owned
{
public:
    explicit scope_profile_timer_owned(hpp::string_view name)
        : index_(profile_begin_owned(name))
    {
    }

    ~scope_profile_timer_owned()
    {
        profile_end(index_);
    }

    scope_profile_timer_owned(const scope_profile_timer_owned&) = delete;
    scope_profile_timer_owned(scope_profile_timer_owned&&) = delete;
    auto operator=(const scope_profile_timer_owned&) -> scope_profile_timer_owned& = delete;
    auto operator=(scope_profile_timer_owned&&) -> scope_profile_timer_owned& = delete;

private:
    uint32_t index_;
};

/// @brief Like scope_profile_timer but registers the current OS thread with @a ThreadName on first use.
template<typename ScopeName, typename ThreadName>
    requires string_literal<ScopeName> && string_literal<ThreadName>
class scope_profile_timer_named_thread
{
public:
    explicit scope_profile_timer_named_thread(const ScopeName& scope_name, const ThreadName& thread_name)
        : index_(profile_begin(scope_name, thread_name))
    {
    }

    ~scope_profile_timer_named_thread()
    {
        profile_end(index_);
    }

    scope_profile_timer_named_thread(const scope_profile_timer_named_thread&) = delete;
    scope_profile_timer_named_thread(scope_profile_timer_named_thread&&) = delete;
    auto operator=(const scope_profile_timer_named_thread&) -> scope_profile_timer_named_thread& = delete;
    auto operator=(scope_profile_timer_named_thread&&) -> scope_profile_timer_named_thread& = delete;

private:
    uint32_t index_;
};

// ============================================================================
// Global accessor and macros
// ============================================================================

auto get_app_profiler() -> performance_profiler*;

#define APP_SCOPE_PERF_CONCATENATE_DETAIL(x, y) x##y
#define APP_SCOPE_PERF_CONCATENATE(x, y) APP_SCOPE_PERF_CONCATENATE_DETAIL(x, y)
#define APP_SCOPE_PERF_UNIQUE_VAR(prefix) APP_SCOPE_PERF_CONCATENATE(prefix, __LINE__)

/// @brief Create a scoped performance timer that records to the timeline profiler.
/// Only accepts string literals to ensure pointer lifetime safety.
#define APP_SCOPE_PERF(name_literal) \
    const ::unravel::scope_profile_timer APP_SCOPE_PERF_UNIQUE_VAR(timer)(name_literal)

/// @brief Create a scoped performance timer that records to the timeline profiler.
/// Only accepts string literals to ensure pointer lifetime safety.
#define APP_SCOPE_PERF_OWNED(name) \
    const ::unravel::scope_profile_timer_owned APP_SCOPE_PERF_UNIQUE_VAR(timer)(name)

/// @brief Scoped scope on a named thread lane (thread_name used only on first profiler use this thread).
#define APP_SCOPE_PERF_THREAD(scope_name_literal, thread_name_literal)                                           \
    const ::unravel::scope_profile_timer_named_thread APP_SCOPE_PERF_UNIQUE_VAR(timer_thread)(scope_name_literal, \
                                                                                              thread_name_literal)

} // namespace unravel
