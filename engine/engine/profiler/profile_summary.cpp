#include "profile_summary.h"

#include <base/hash.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <limits>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace unravel
{

/// The rows of the summary, to which it adds one thread of one frame at a time.
class frames_adder::scope_rows
{
public:
    void add_thread(const frame_snapshot::thread_snapshot& thread)
    {
        for(auto& row : rows_)
        {
            row.counted_until_ns = NOT_COUNTED;
        }
        const uint32_t thread_name = find_thread_name(thread.name);
        list_events(thread);
        for(const profile_event* event : events_)
        {
            share_time_until(event->start_ns);
            scope_row& row = find_row(*event, thread_name);
            add_call(row, *event);
            open_.push_back({event->end_ns, &row});
        }
        share_time_until(std::numeric_limits<int64_t>::max());
    }

    auto take_scopes() -> std::vector<scope_summary>
    {
        std::vector<scope_summary> scopes;
        scopes.reserve(rows_.size());
        for(auto& row : rows_)
        {
            scopes.push_back(std::move(row.summary));
        }
        std::sort(scopes.begin(),
                  scopes.end(),
                  [](const scope_summary& lhs, const scope_summary& rhs)
                  {
                      return std::tie(lhs.name, lhs.thread) < std::tie(rhs.name, rhs.thread);
                  });
        return scopes;
    }

private:
    static constexpr int64_t NOT_COUNTED = std::numeric_limits<int64_t>::min();

    /// A scope of the threads of one name.
    struct scope_key
    {
        const char* name{};
        uint32_t name_hash{0};
        uint32_t thread_name{0};

        auto operator==(const scope_key& other) const -> bool
        {
            return name_hash == other.name_hash && thread_name == other.thread_name &&
                   std::strcmp(name, other.name) == 0;
        }
    };

    struct scope_key_hash
    {
        auto operator()(const scope_key& key) const -> size_t
        {
            size_t hash = key.name_hash;
            utils::hash_combine(hash, key.thread_name);
            return hash;
        }
    };

    struct scope_row
    {
        scope_summary summary;
        /// Up to where the calls of the thread being added are in the total.
        int64_t counted_until_ns{NOT_COUNTED};
    };

    struct open_event
    {
        int64_t end_ns{};
        scope_row* row{};
    };

    /// The thread's events, each before the ones it holds: a span is appended when it ends, after what ran in it.
    void list_events(const frame_snapshot::thread_snapshot& thread)
    {
        events_.clear();
        for(const auto& event : thread.events)
        {
            if(event.end_ns >= event.start_ns)
            {
                events_.push_back(&event);
            }
        }
        const auto is_before = [](const profile_event* lhs, const profile_event* rhs)
        {
            return std::tie(lhs->start_ns, rhs->end_ns, lhs->depth) < std::tie(rhs->start_ns, lhs->end_ns, rhs->depth);
        };
        if(!std::is_sorted(events_.begin(), events_.end(), is_before))
        {
            std::stable_sort(events_.begin(), events_.end(), is_before);
        }
    }

    auto find_thread_name(const std::string& name) -> uint32_t
    {
        const auto found = std::find(thread_names_.begin(), thread_names_.end(), name);
        if(found != thread_names_.end())
        {
            return uint32_t(found - thread_names_.begin());
        }
        thread_names_.push_back(name);
        return uint32_t(thread_names_.size() - 1);
    }

    auto find_row(const profile_event& event, uint32_t thread_name) -> scope_row&
    {
        scope_key key{event.name(), event.color_hash, thread_name};
        const auto found = row_of_scope_.find(key);
        if(found != row_of_scope_.end())
        {
            return *found->second;
        }
        auto& row = rows_.emplace_back();
        row.summary.name = event.name();
        row.summary.thread = thread_names_[thread_name];
        // The row's own copy: the event's name goes with its frame.
        key.name = row.summary.name.c_str();
        row_of_scope_.emplace(key, &row);
        return row;
    }

    static void add_call(scope_row& row, const profile_event& event)
    {
        const int64_t length_ns = event.end_ns - event.start_ns;
        auto& summary = row.summary;
        ++summary.calls;
        summary.max_ns = std::max(summary.max_ns, length_ns);
        if(event.end_ns <= row.counted_until_ns)
        {
            // Inside another call of the scope, which counts its time and memory.
            return;
        }
        const int64_t added_ns = event.end_ns - std::max(event.start_ns, row.counted_until_ns);
        summary.total_ns += added_ns;
        // When it allocated is not known: a call that overlaps another adds the share of its memory that it adds of
        // its time, for both measured what was allocated while they overlapped.
        summary.allocated_bytes += added_ns == length_ns ? event.allocated_bytes
                                                         : std::llround(double(event.allocated_bytes) *
                                                                        double(added_ns) / double(length_ns));
        row.counted_until_ns = event.end_ns;
    }

    /// Gives the thread's time since the last call to the open events, each moment to the one that began last: it is
    /// self time of one scope alone, also where spans overlap without one holding the other.
    void share_time_until(int64_t time_ns)
    {
        while(!open_.empty())
        {
            const open_event& last = open_.back();
            const int64_t end_ns = std::min(last.end_ns, time_ns);
            if(end_ns > shared_until_ns_)
            {
                last.row->summary.self_ns += end_ns - shared_until_ns_;
                shared_until_ns_ = end_ns;
            }
            if(last.end_ns > time_ns)
            {
                return;
            }
            open_.pop_back();
        }
        shared_until_ns_ = time_ns;
    }

    std::vector<std::string> thread_names_;
    /// A deque: the map and the open events point at its rows while more are added.
    std::deque<scope_row> rows_;
    std::unordered_map<scope_key, scope_row*, scope_key_hash> row_of_scope_;
    std::vector<const profile_event*> events_;
    /// The events that began before the moment reached, in that order. One that ended leaves once it is the last.
    std::vector<open_event> open_;
    int64_t shared_until_ns_{0};
};

frames_adder::frames_adder() = default;
frames_adder::~frames_adder() = default;
frames_adder::frames_adder(frames_adder&&) noexcept = default;
auto frames_adder::operator=(frames_adder&&) noexcept -> frames_adder& = default;

void frames_adder::add(const frame_snapshot& frame)
{
    if(!rows_)
    {
        rows_ = std::make_unique<scope_rows>();
    }
    ++totals_.frame_count;
    totals_.script_allocated_bytes += frame.script_allocated_bytes;
    totals_.gc_collections += frame.gc_collections;
    for(const auto& thread : frame.threads)
    {
        rows_->add_thread(thread);
    }
}

auto frames_adder::take() -> frames_summary
{
    auto summary = std::exchange(totals_, {});
    if(rows_)
    {
        summary.scopes = rows_->take_scopes();
        rows_.reset();
    }
    return summary;
}

auto summarize_frames(const std::vector<const frame_snapshot*>& frames) -> frames_summary
{
    frames_adder adder;
    for(const frame_snapshot* frame : frames)
    {
        adder.add(*frame);
    }
    return adder.take();
}

auto get_newest_frames(const performance_profiler& profiler, uint32_t count) -> std::vector<const frame_snapshot*>
{
    const uint32_t available = profiler.get_frame_count();
    std::vector<const frame_snapshot*> frames;
    for(uint32_t index = available - std::min(available, count); index < available; ++index)
    {
        frames.push_back(profiler.get_frame_snapshot(index));
    }
    return frames;
}

} // namespace unravel
