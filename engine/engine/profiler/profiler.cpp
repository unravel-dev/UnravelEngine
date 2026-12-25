#include "profiler.h"

#include <base/platform/process_memory.hpp>
#include <graphics/graphics.h>
#include <dotnetpp/dotnetpp.h>

#include <algorithm>
#include <cstring>
#include <sstream>
#include <thread>
#include <utility>

namespace unravel
{

namespace
{

constexpr const char* main_thread_lane_name = "Main Thread";
constexpr const char* frame_loop_scope_name = "Frame Loop";

struct main_thread_busy_metrics
{
    float busy_ms{0.0f};
    float busy_ratio{1.0f};
};

auto find_main_thread_snapshot(const frame_snapshot& snap) -> const frame_snapshot::thread_snapshot*
{
    for(const auto& ts : snap.threads)
    {
        if(ts.name == main_thread_lane_name)
        {
            return &ts;
        }
    }
    for(const auto& ts : snap.threads)
    {
        for(const auto& ev : ts.events)
        {
            if(ev.depth == 0 && std::strcmp(ev.name(), frame_loop_scope_name) == 0)
            {
                return &ts;
            }
        }
    }
    if(!snap.threads.empty())
    {
        return &snap.threads.front();
    }
    return nullptr;
}

/// Busy time of the main thread relative to frame wall (matches Frame Loop gray/busy split).
auto compute_main_thread_busy_metrics(const frame_snapshot& snap) -> main_thread_busy_metrics
{
    const float wall_ms = snap.frame_wall_ms;
    if(wall_ms <= 0.0f)
    {
        return {};
    }
    const frame_snapshot::thread_snapshot* main_ts = find_main_thread_snapshot(snap);
    if(main_ts == nullptr)
    {
        return {wall_ms, 1.0f};
    }
    const profile_event* chosen = nullptr;
    int64_t best_wall_ns = -1;
    for(const auto& ev : main_ts->events)
    {
        if(ev.depth != 0 || ev.end_ns <= ev.start_ns)
        {
            continue;
        }
        if(std::strcmp(ev.name(), frame_loop_scope_name) == 0)
        {
            chosen = &ev;
            break;
        }
        const int64_t wall_ns = ev.end_ns - ev.start_ns;
        if(wall_ns > best_wall_ns)
        {
            best_wall_ns = wall_ns;
            chosen = &ev;
        }
    }
    if(chosen == nullptr)
    {
        return {wall_ms, 1.0f};
    }
    const float busy_ms = std::clamp(
        static_cast<float>(std::max<int64_t>(0, chosen->cpu_end_ns - chosen->cpu_start_ns)) / 1'000'000.0f,
        0.0f,
        wall_ms);
    return {busy_ms, busy_ms / wall_ms};
}

} // namespace

auto get_app_profiler() -> performance_profiler*
{
    static performance_profiler profiler;
    return &profiler;
}

auto ensure_thread_registered(const char* thread_name) -> thread_profile_data*
{
    auto* profiler = get_app_profiler();
    if(!profiler)
    {
        return nullptr;
    }

    if(thread_name != nullptr && thread_name[0] != '\0')
    {
        return profiler->register_thread(thread_name);
    }

    std::ostringstream oss;
    oss << "Thread-" << std::this_thread::get_id();
    return profiler->register_thread(oss.str());
}

auto performance_profiler::register_thread(const std::string& name) -> thread_profile_data*
{
    // Built before the lock: a ring is megabytes, and swap() takes the lock every frame.
    auto data = std::make_unique<thread_profile_data>();
    auto* raw_ptr = data.get();

    std::lock_guard lock(registration_mutex_);
    data->thread_index = static_cast<uint16_t>(threads_.size());
    threads_.push_back({name, std::move(data)});
    return raw_ptr;
}

namespace
{
/// Appends a finished span of the calling thread under its open scopes.
void append_span(hpp::string_view name, const profile_time& start, const profile_time& end, int64_t allocated_bytes)
{
    auto* data = get_thread_profile_data();
    if(data == nullptr)
    {
        return;
    }
    const uint32_t idx = append_profile_event(*data, nullptr, name, start.wall_ns, start.cpu_ns);
    if(idx == UINT32_MAX)
    {
        return;
    }
    auto& event = data->events[idx];
    event.end_ns = end.wall_ns;
    event.cpu_end_ns = end.cpu_ns;
    event.allocated_bytes = allocated_bytes;
    if(data->depth == 0)
    {
        data->publish_finished();
    }
}

/// Whether the scope a span began in is still open. The thread's events since then are then not taken yet.
auto is_scope_open(const thread_profile_data& data, const profile_span_start& start) -> bool
{
    return start.depth > 0 && start.depth <= data.depth && start.depth <= thread_profile_data::max_span_depth &&
           data.scope_positions[start.depth - 1] == start.scope_position;
}

/// The events since the span began ran in it.
void move_events_into_span(thread_profile_data& data, const profile_span_start& start)
{
    for(uint64_t position = start.next_position; position < data.next_position; ++position)
    {
        ++data.events[thread_profile_data::get_slot(position)].depth;
    }
}
} // namespace

void performance_profiler::add_record(hpp::string_view name, float time_ms)
{
    if(time_ms < 0.0f || !profiler_process_capture_gate_load())
    {
        return;
    }
    // Only its length is known, so all of it counts as busy.
    const int64_t end_ns = get_time_ns();
    const int64_t start_ns = end_ns - static_cast<int64_t>(time_ms * 1'000'000.0f);
    append_span(name, {start_ns, start_ns}, {end_ns, end_ns}, 0);
}

auto performance_profiler::start_span() -> profile_span_start
{
    if(!profiler_process_capture_gate_load())
    {
        return {};
    }
    auto* data = get_thread_profile_data();
    if(data == nullptr)
    {
        return {};
    }
    profile_span_start start;
    start.next_position = data->next_position;
    start.depth = data->depth;
    if(start.depth > 0 && start.depth <= thread_profile_data::max_span_depth)
    {
        start.scope_position = data->scope_positions[start.depth - 1];
    }
    start.time.wall_ns = get_time_ns();
    start.time.cpu_ns = platform::get_thread_cpu_time_ns();
    return start;
}

void performance_profiler::add_span(hpp::string_view name, const profile_span_start& start, int64_t allocated_bytes)
{
    if(start.time.wall_ns == 0 || !profiler_process_capture_gate_load())
    {
        return;
    }
    const int64_t cpu_end_ns = platform::get_thread_cpu_time_ns();
    const profile_time end{get_time_ns(), cpu_end_ns};
    auto* data = get_thread_profile_data();
    if(data != nullptr && is_scope_open(*data, start))
    {
        move_events_into_span(*data, start);
    }
    append_span(name, start.time, end, allocated_bytes);
}

void performance_profiler::set_script_memory_reader(std::function<script_memory_counters()> reader)
{
    script_memory_.set_reader(std::move(reader));
}

void script_memory_meter::set_reader(std::function<script_memory_counters()> reader)
{
    reader_ = std::move(reader);
    start_.reset();
}

void script_memory_meter::start_frame()
{
    if(reader_)
    {
        start_ = reader_();
    }
}

void script_memory_meter::measure(frame_snapshot& snapshot) const
{
    if(!start_)
    {
        return;
    }
    const script_memory_counters counters = reader_();
    snapshot.script_allocated_bytes = std::max<int64_t>(0, counters.allocated_bytes - start_->allocated_bytes);
    snapshot.gc_collections = std::max<int64_t>(0, counters.gc_collections - start_->gc_collections);
}

void script_memory_meter::skip_frame()
{
    start_.reset();
}

void performance_profiler::swap()
{
    prev_frame_start_ns_ = frame_start_ns_;
    prev_frame_end_ns_ = get_time_ns();

    {
        std::lock_guard lock(registration_mutex_);
        threads_to_take_.clear();
        for(const auto& thread : threads_)
        {
            threads_to_take_.push_back(&thread);
        }
    }
    take_frame_events();

    frame_start_ns_ = get_time_ns();
}

void performance_profiler::take_frame_events()
{
    if(recording_state_ != recording_state::recording)
    {
        // Nothing records now; this frees the slots of scopes that closed after recording stopped.
        for(const thread_info* thread : threads_to_take_)
        {
            thread->data->take_events([](const profile_event&) {});
        }
        script_memory_.skip_frame();
        return;
    }

    frame_snapshot snapshot;
    snapshot.frame_start_ns = prev_frame_start_ns_;
    snapshot.frame_end_ns = prev_frame_end_ns_;
    snapshot.threads.reserve(threads_to_take_.size());

    int64_t emin = INT64_MAX;
    int64_t emax = INT64_MIN;

    for(const thread_info* thread : threads_to_take_)
    {
        frame_snapshot::thread_snapshot ts;
        thread->data->take_events(
            [&](const profile_event& src)
            {
                ts.events.push_back(src);
                if(src.end_ns > src.start_ns)
                {
                    emin = std::min(emin, src.start_ns);
                    emax = std::max(emax, src.end_ns);
                }
            });
        if(ts.events.empty())
        {
            continue;
        }
        ts.thread_index = thread->data->thread_index;
        ts.name = thread->name;
        snapshot.threads.push_back(std::move(ts));
    }

    snapshot.event_min_ns = (emin <= emax) ? emin : snapshot.frame_start_ns;
    snapshot.event_max_ns = (emin <= emax) ? emax : snapshot.frame_end_ns;

    script_memory_.measure(snapshot);
    snapshot.cpu_heap_used_bytes = dotnet::gc_get_used_size();
    script_memory_.start_frame();
    snapshot.process_resident_bytes = platform::get_process_resident_set_bytes();
    if(const auto* st = bgfx::getStats())
    {
        snapshot.gpu_memory_used_bytes = st->gpuMemoryUsed;
    }

    if(snapshot.frame_start_ns <= 0 && emin <= emax)
    {
        snapshot.frame_start_ns = emin;
    }

    if(snapshot.frame_end_ns > snapshot.frame_start_ns)
    {
        snapshot.frame_wall_ms =
            static_cast<float>(snapshot.frame_end_ns - snapshot.frame_start_ns) / 1'000'000.0f;
    }
    const main_thread_busy_metrics main_busy = compute_main_thread_busy_metrics(snapshot);
    snapshot.frame_busy_ms = main_busy.busy_ms;
    snapshot.frame_cpu_ratio = main_busy.busy_ratio;

    if(frame_history_.size() < max_frame_history_)
    {
        frame_history_.push_back(std::move(snapshot));
        history_count_ = static_cast<uint32_t>(frame_history_.size());
        history_write_idx_ = history_count_ % max_frame_history_;
    }
    else
    {
        frame_history_[history_write_idx_] = std::move(snapshot);
        history_write_idx_ = (history_write_idx_ + 1) % max_frame_history_;
        history_count_ = max_frame_history_;
    }
}

auto performance_profiler::get_threads() const -> const std::deque<thread_info>&
{
    return threads_;
}

auto performance_profiler::get_frame_start_ns() const -> int64_t
{
    return prev_frame_start_ns_;
}

auto performance_profiler::get_frame_end_ns() const -> int64_t
{
    return prev_frame_end_ns_;
}

void performance_profiler::sync_capture_active_to_threads()
{
    const uint8_t v = (recording_state_ == recording_state::recording) ? 1u : 0u;
    if(v != 0)
    {
        // The first thread CPU time read measures the cycle rate; read here, no scope pays for it.
        platform::get_thread_cpu_time_ns();
    }
    profiler_process_capture_gate_store(v);
}

void performance_profiler::set_recording_state(recording_state state)
{
    if(state == recording_state::stopped)
    {
        clear_history();
    }
    recording_state_ = state;
    std::lock_guard lock(registration_mutex_);
    sync_capture_active_to_threads();
}

auto performance_profiler::get_recording_state() const -> recording_state
{
    return recording_state_;
}

auto performance_profiler::get_frame_count() const -> uint32_t
{
    return history_count_;
}

auto performance_profiler::get_frame_snapshot(uint32_t index) const -> const frame_snapshot*
{
    if(index >= history_count_)
    {
        return nullptr;
    }

    if(history_count_ < max_frame_history_)
    {
        return &frame_history_[index];
    }

    uint32_t actual = (history_write_idx_ + index) % max_frame_history_;
    return &frame_history_[actual];
}

void performance_profiler::set_selected_frame(int32_t index)
{
    selected_frame_ = index;
}

auto performance_profiler::get_selected_frame() const -> int32_t
{
    return selected_frame_;
}

auto performance_profiler::get_max_frame_history() const -> uint32_t
{
    return max_frame_history_;
}

void performance_profiler::set_max_frame_history(uint32_t capacity)
{
    capacity = std::clamp(capacity, min_frame_history, max_frame_history_limit);
    if(capacity == max_frame_history_)
    {
        return;
    }
    const uint32_t keep = std::min(history_count_, capacity);
    const uint32_t start = history_count_ - keep;
    std::vector<frame_snapshot> kept;
    kept.reserve(keep);
    for(uint32_t i = 0; i < keep; ++i)
    {
        const frame_snapshot* snap = get_frame_snapshot(start + i);
        if(snap != nullptr)
        {
            kept.push_back(*snap);
        }
    }
    frame_history_ = std::move(kept);
    history_count_ = static_cast<uint32_t>(frame_history_.size());
    max_frame_history_ = capacity;
    if(history_count_ >= max_frame_history_)
    {
        history_write_idx_ = 0;
    }
    else
    {
        history_write_idx_ = history_count_;
    }
    if(selected_frame_ >= 0)
    {
        selected_frame_ = std::min(selected_frame_, static_cast<int32_t>(history_count_) - 1);
    }
}

void performance_profiler::clear_history()
{
    frame_history_.clear();
    history_write_idx_ = 0;
    history_count_ = 0;
    selected_frame_ = -1;
}

} // namespace unravel
