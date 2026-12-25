/*
 * Validation suite for the profiler's per-thread event buffers.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "profiler threads"
 *
 * Every thread records into its own ring and the main thread takes each thread's finished events
 * once a frame; neither waits for the other. The render thread is not in step with the frame: it
 * is usually inside a scope when the main thread takes the events.
 *
 * Also what scripts add (spans measured outside, the memory they allocated) and the summary of
 * frames the profiler's table shows.
 */

#include "../tests.h"

#include <engine/profiler/profile_summary.h>
#include <engine/profiler/profiler.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

using namespace unravel::test;

using namespace unravel;

namespace
{

/// Names longer than a short-string buffer, so a torn copy shows as a wrong name or a crash.
const std::string OUTER_SCOPE_NAME = "profiler threads test outer scope, an owned name";
const std::string INNER_SCOPE_NAME = "profiler threads test inner scope, an owned name";
constexpr int INNER_SCOPES = 8;
/// How long the writer records while the main thread keeps taking its events.
constexpr std::chrono::milliseconds TAKE_DURATION{1500};
/// The longest a step another thread takes right away may take before its wait fails.
constexpr std::chrono::seconds STEP_WAIT_LIMIT{30};

struct taken_events
{
    int count{};
    int outer{};
    int unfinished{};
    int misnamed{};
    int too_deep{};
};

void inspect(const profile_event& event, taken_events& taken)
{
    ++taken.count;
    taken.unfinished += event.end_ns < event.start_ns ? 1 : 0;
    taken.too_deep += event.depth > 1 ? 1 : 0;
    const std::string name = event.name();
    taken.outer += name == OUTER_SCOPE_NAME ? 1 : 0;
    taken.misnamed += name != OUTER_SCOPE_NAME && name != INNER_SCOPE_NAME ? 1 : 0;
}

void take_and_inspect(thread_profile_data& data, taken_events& taken)
{
    data.take_events([&](const profile_event& event) { inspect(event, taken); });
}

void test_taking_events_never_reads_a_buffer_being_written()
{
    std::printf("test_taking_events_never_reads_a_buffer_being_written\n");
    profiler_process_capture_gate_store(1);
    std::atomic<thread_profile_data*> writer_data{nullptr};
    std::atomic<bool> stop{false};
    // Like the render thread: inside a scope nearly all the time, out of step with the taker.
    std::thread writer(
        [&]()
        {
            writer_data.store(get_thread_profile_data("Profiler Threads Test Writer"));
            while(!stop.load(std::memory_order_relaxed))
            {
                const uint32_t outer = profile_begin_owned(OUTER_SCOPE_NAME);
                for(int i = 0; i < INNER_SCOPES; ++i)
                {
                    profile_end(profile_begin_owned(INNER_SCOPE_NAME));
                }
                profile_end(outer);
            }
        });
    const auto writer_deadline = std::chrono::steady_clock::now() + STEP_WAIT_LIMIT;
    while(writer_data.load() == nullptr)
    {
        if(std::chrono::steady_clock::now() >= writer_deadline)
        {
            check(false, "the writer thread starts within 30 seconds");
            stop.store(true);
            writer.join();
            profiler_process_capture_gate_store(0);
            return;
        }
        std::this_thread::yield();
    }
    auto& data = *writer_data.load();
    taken_events taken;
    const auto deadline = std::chrono::steady_clock::now() + TAKE_DURATION;
    while(std::chrono::steady_clock::now() < deadline)
    {
        // As the frame's swap does it.
        take_and_inspect(data, taken);
        std::this_thread::yield();
    }
    stop.store(true);
    writer.join();
    profiler_process_capture_gate_store(0);

    std::printf("  took %d events, %d of them outer scopes\n", taken.count, taken.outer);
    check(taken.count > 0, "events were taken");
    check(taken.outer > 0, "a thread inside a scope at the take hands its events over once the scope closes");
    char message[160];
    std::snprintf(message, sizeof(message), "every event taken is finished (%d of %d unfinished)", taken.unfinished, taken.count);
    check(taken.unfinished == 0, message);
    std::snprintf(message, sizeof(message), "every event taken has its name (%d of %d wrong)", taken.misnamed, taken.count);
    check(taken.misnamed == 0, message);
    std::snprintf(message, sizeof(message), "every event taken has its depth (%d of %d too deep)", taken.too_deep, taken.count);
    check(taken.too_deep == 0, message);
}

void test_an_idle_thread_hands_over_at_the_take()
{
    std::printf("test_an_idle_thread_hands_over_at_the_take\n");
    constexpr int SCOPES = 16;
    profiler_process_capture_gate_store(1);
    thread_profile_data* data = nullptr;
    // Like a pool thread: it records during the frame and is idle when the frame's events are taken.
    std::thread worker(
        [&]()
        {
            data = get_thread_profile_data("Profiler Threads Test Worker");
            for(int i = 0; i < SCOPES; ++i)
            {
                profile_end(profile_begin_owned(INNER_SCOPE_NAME));
            }
        });
    worker.join();
    profiler_process_capture_gate_store(0);
    taken_events taken;
    if(data != nullptr)
    {
        take_and_inspect(*data, taken);
    }
    check(taken.count == SCOPES, "an idle thread's events are taken at once, every one of them");
    check(taken.unfinished == 0 && taken.misnamed == 0, "they are finished and named");
}

/// Spins until `step` reaches `expected`, which another thread sets right away. A step that has not come after
/// STEP_WAIT_LIMIT is a failed check, and the wait ends.
void wait_for_step(const std::atomic<int>& step, int expected)
{
    const auto deadline = std::chrono::steady_clock::now() + STEP_WAIT_LIMIT;
    while(step.load() != expected)
    {
        if(std::chrono::steady_clock::now() >= deadline)
        {
            check(false, "step " + std::to_string(expected) + " comes within 30 seconds");
            return;
        }
        std::this_thread::yield();
    }
}

void test_a_full_ring_drops_new_events_until_taken()
{
    std::printf("test_a_full_ring_drops_new_events_until_taken\n");
    profiler_process_capture_gate_store(1);
    thread_profile_data* data = nullptr;
    std::atomic<int> step{0};
    bool is_dropped_while_full = false;
    bool is_recorded_after_take = false;
    std::thread worker(
        [&]()
        {
            data = get_thread_profile_data("Profiler Threads Test Filler");
            for(uint32_t i = 0; i < thread_profile_data::capacity; ++i)
            {
                profile_end(profile_begin("profiler threads test filler"));
            }
            const uint32_t dropped = profile_begin("profiler threads test filler");
            is_dropped_while_full = dropped == UINT32_MAX;
            profile_end(dropped);
            step.store(1);
            wait_for_step(step, 2);
            const uint32_t recorded = profile_begin("profiler threads test filler");
            is_recorded_after_take = recorded != UINT32_MAX;
            profile_end(recorded);
            step.store(3);
        });
    wait_for_step(step, 1);
    int taken_when_full = 0;
    data->take_events([&](const profile_event&) { ++taken_when_full; });
    step.store(2);
    wait_for_step(step, 3);
    int taken_after = 0;
    data->take_events([&](const profile_event&) { ++taken_after; });
    worker.join();
    profiler_process_capture_gate_store(0);
    check(is_dropped_while_full, "a thread with a full ring left to take drops its new events");
    check(taken_when_full == static_cast<int>(thread_profile_data::capacity), "the take gets the whole ring");
    check(is_recorded_after_take && taken_after == 1, "once taken, the ring records again");
}

/// The events a function records on a thread of its own, in the order the main thread takes them.
template<typename Record>
auto record_on_a_thread(Record&& record) -> std::vector<profile_event>
{
    thread_profile_data* data = nullptr;
    std::thread worker(
        [&]()
        {
            data = get_thread_profile_data("Profiler Threads Test Recorder");
            record(*data);
        });
    worker.join();
    std::vector<profile_event> events;
    data->take_events(
        [&](const profile_event& event)
        {
            events.push_back(event);
        });
    return events;
}

void test_a_span_is_added_when_it_ends()
{
    std::printf("test_a_span_is_added_when_it_ends\n");
    profiler_process_capture_gate_store(1);
    int finished_while_open = 0;
    const auto events = record_on_a_thread(
        [&](thread_profile_data& data)
        {
            // Never ended, as a script's scope that waits for something that never comes.
            performance_profiler::start_span();
            profile_end(profile_begin("before"));
            finished_while_open = int(data.finished_position.load());

            const uint32_t scope = profile_begin("scope");
            const auto outer = performance_profiler::start_span();
            const auto inner = performance_profiler::start_span();
            performance_profiler::add_span("inner span", inner, 24);
            performance_profiler::add_span("outer span", outer, 100);
            profile_end(scope);
        });
    profiler_process_capture_gate_store(0);

    check(finished_while_open == 1, "a span that is open holds back no other event");
    require(events.size() == 4, "every scope and span is recorded once");
    check(std::string(events[2].name()) == "inner span" && std::string(events[3].name()) == "outer span",
          "a span is added when it ends");
    check(events[1].depth == 0 && events[3].depth == 1 && events[2].depth == 2,
          "a span lies under the thread's open scopes and the spans around it");
    check(events[2].start_ns >= events[3].start_ns && events[2].end_ns <= events[3].end_ns &&
              events[3].start_ns >= events[1].start_ns && events[3].end_ns <= events[1].end_ns,
          "its times lie inside those of what holds it");
    check(events[2].allocated_bytes == 24 && events[3].allocated_bytes == 100, "it keeps the memory it allocated");
}

auto get_depth_of(const std::vector<profile_event>& events, const std::string& name) -> int
{
    for(const auto& event : events)
    {
        if(name == event.name())
        {
            return event.depth;
        }
    }
    check(false, "the event " + name + " is recorded");
    return -1;
}

void test_an_open_span_holds_what_runs_in_it()
{
    std::printf("test_an_open_span_holds_what_runs_in_it\n");
    profiler_process_capture_gate_store(1);
    const auto events = record_on_a_thread(
        [](thread_profile_data&)
        {
            const uint32_t frame = profile_begin("frame");
            const auto span = performance_profiler::start_span();
            profile_end(profile_begin("inside the span"));
            get_app_profiler()->add_record("record inside", 0.0f);
            performance_profiler::add_span("span", span, 0);
            profile_end(profile_begin("after the span"));

            // As a script's scope held across an await: its update ends first.
            const uint32_t update = profile_begin("update");
            const auto held = performance_profiler::start_span();
            const auto held_inside = performance_profiler::start_span();
            profile_end(profile_begin("the next script"));
            profile_end(update);
            profile_end(profile_begin("next update"));
            const auto other = performance_profiler::start_span();
            performance_profiler::add_span("held inside", held_inside, 0);
            performance_profiler::add_span("held", held, 0);
            performance_profiler::add_span("other", other, 0);
            performance_profiler::start_span();
            profile_end(frame);
            profile_end(profile_begin("next frame"));
        });
    profiler_process_capture_gate_store(0);

    check_eq(size_t(get_depth_of(events, "span")), 1, "a span lies under the scope around it");
    check_eq(size_t(get_depth_of(events, "inside the span")), 2, "a scope lies under the span open around it");
    check_eq(size_t(get_depth_of(events, "record inside")), 2, "and so does a record");
    check_eq(size_t(get_depth_of(events, "after the span")), 1, "a span that ended holds nothing after it");
    check_eq(size_t(get_depth_of(events, "the next script")), 2, "a span held past its scope moves nothing in it");
    check_eq(size_t(get_depth_of(events, "next update")), 1, "nor anything after it");
    check_eq(size_t(get_depth_of(events, "next frame")), 0, "a span that never ends stays in its frame");
}

void test_nothing_is_measured_while_nothing_records()
{
    std::printf("test_nothing_is_measured_while_nothing_records\n");
    profiler_process_capture_gate_store(0);
    const auto events = record_on_a_thread(
        [](thread_profile_data&)
        {
            const auto early = performance_profiler::start_span();
            check(early.time.wall_ns == 0, "a span that begins while nothing records has no start");
            profiler_process_capture_gate_store(1);
            performance_profiler::add_span("began before", early, 8);
            const auto late = performance_profiler::start_span();
            check(late.time.wall_ns != 0, "a span that begins while the profiler records has a start");
            profiler_process_capture_gate_store(0);
            performance_profiler::add_span("ended after", late, 8);
            get_app_profiler()->add_record("record", 1.0f);
        });
    check(events.empty(), "a span needs the profiler to record from its begin to its end");
}

void test_scopes_keep_the_memory_they_allocated()
{
    std::printf("test_scopes_keep_the_memory_they_allocated\n");
    profiler_process_capture_gate_store(1);
    const auto events = record_on_a_thread(
        [](thread_profile_data& data)
        {
            // Twice around the ring: the second round fills the slots the first one left memory in.
            for(uint32_t i = 0; i < thread_profile_data::capacity; ++i)
            {
                profile_end(profile_begin("allocates"), 32);
            }
            data.take_events([](const profile_event&) {});
            profile_end(profile_begin("allocates nothing"));
        });
    profiler_process_capture_gate_store(0);
    check(events.size() == 1 && events.front().allocated_bytes == 0, "a scope starts with no memory of an older one");
}

void test_script_memory_is_measured_per_recorded_frame()
{
    std::printf("test_script_memory_is_measured_per_recorded_frame\n");
    script_memory_counters counters{.allocated_bytes = 1000, .gc_collections = 5};
    int reads = 0;
    script_memory_meter meter;
    // What the profiler itself allocates between two frames is no frame's.
    const auto measure = [&]()
    {
        frame_snapshot snapshot;
        meter.measure(snapshot);
        counters.allocated_bytes += 288;
        meter.start_frame();
        return snapshot;
    };
    check(measure().script_allocated_bytes == 0, "without a script runtime there is nothing to measure");

    meter.set_reader(
        [&]()
        {
            ++reads;
            return counters;
        });
    auto frame = measure();
    check(frame.script_allocated_bytes == 0 && frame.gc_collections == 0,
          "the first frame does not count what came before it");
    counters.allocated_bytes += 240;
    counters.gc_collections += 1;
    frame = measure();
    check(frame.script_allocated_bytes == 240 && frame.gc_collections == 1, "a frame has what it added");
    check(measure().script_allocated_bytes == 0, "a frame that allocates nothing has none");

    reads = 0;
    meter.skip_frame();
    counters.allocated_bytes += 9000;
    counters.gc_collections += 20;
    check(reads == 0, "a frame that is not recorded reads nothing");
    frame = measure();
    check(frame.script_allocated_bytes == 0 && frame.gc_collections == 0,
          "the first frame after a pause does not count the pause");
}

/// A frame of one thread, its events given as {name, start, end, allocated bytes}.
struct test_event
{
    const char* name{};
    int64_t start_ns{};
    int64_t end_ns{};
    int64_t allocated_bytes{};
};

void add_thread(frame_snapshot& frame, const std::string& name, const std::vector<test_event>& events)
{
    auto& thread = frame.threads.emplace_back();
    thread.thread_index = uint16_t(frame.threads.size() - 1);
    thread.name = name;
    for(const auto& event : events)
    {
        auto& added = thread.events.emplace_back();
        added.name_owned = event.name;
        added.start_ns = event.start_ns;
        added.end_ns = event.end_ns;
        added.allocated_bytes = event.allocated_bytes;
        added.color_hash = fnv1a_hash(event.name);
    }
}

auto find_scope(const frames_summary& summary, const std::string& name, const std::string& thread) -> scope_summary
{
    for(const auto& scope : summary.scopes)
    {
        if(scope.name == name && scope.thread == thread)
        {
            return scope;
        }
    }
    check(false, "the summary has " + name + " on " + thread);
    return {};
}

void check_scope(const frames_summary& summary, const std::string& thread, const scope_summary& expected)
{
    const auto scope = find_scope(summary, expected.name, thread);
    const auto describe = [](const scope_summary& row)
    {
        return "total " + std::to_string(row.total_ns) + ", self " + std::to_string(row.self_ns) + ", max " +
               std::to_string(row.max_ns) + ", allocated " + std::to_string(row.allocated_bytes) + ", calls " +
               std::to_string(row.calls);
    };
    check_eq(describe(scope), describe(expected), expected.name + " on " + thread);
}

void test_the_summary_adds_up_scopes()
{
    std::printf("test_the_summary_adds_up_scopes\n");
    frame_snapshot first;
    first.script_allocated_bytes = 100;
    first.gc_collections = 1;
    add_thread(first,
               "Main",
               {{"loop", 0, 100}, {"update", 10, 40, 64}, {"draw", 40, 90}, {"batch", 50, 60}, {"batch", 60, 80}});
    // Two threads of a pool share a name, and so a row.
    add_thread(first, "Pool", {{"job", 0, 10}});
    add_thread(first, "Pool", {{"job", 5, 25}});
    frame_snapshot second;
    second.script_allocated_bytes = 50;
    add_thread(second, "Main", {{"loop", 200, 260}, {"update", 210, 220, 32}});

    const auto summary = summarize_frames({&first, &second});
    check(summary.frame_count == 2 && summary.script_allocated_bytes == 150 && summary.gc_collections == 1,
          "the frames' own totals are added up");
    check(summary.scopes.size() == 5, "a scope has one row per thread name");
    check_scope(summary, "Main", {.name = "loop", .total_ns = 160, .self_ns = 70, .max_ns = 100, .calls = 2});
    check_scope(summary,
                "Main",
                {.name = "update", .total_ns = 40, .self_ns = 40, .max_ns = 30, .allocated_bytes = 96, .calls = 2});
    check_scope(summary, "Main", {.name = "draw", .total_ns = 50, .self_ns = 20, .max_ns = 50, .calls = 1});
    check_scope(summary, "Main", {.name = "batch", .total_ns = 30, .self_ns = 30, .max_ns = 20, .calls = 2});
    check_scope(summary, "Pool", {.name = "job", .total_ns = 30, .self_ns = 30, .max_ns = 20, .calls = 2});
    check(summary.scopes.front().name == "batch" && summary.scopes.back().name == "update", "the rows go by name");
    check(summarize_frames({}).scopes.empty(), "no frames have no scopes");
}

void test_frames_are_added_one_at_a_time()
{
    std::printf("test_frames_are_added_one_at_a_time\n");
    // A running capture gives one frame at a time, whose place in the history the next ones take.
    frames_adder adder;
    for(int i = 0; i < 20; ++i)
    {
        frame_snapshot frame;
        frame.script_allocated_bytes = 5;
        const std::string scope = "a scope of an owned name, no. " + std::to_string(i % 10);
        add_thread(frame, "Main", {{"loop", 0, 100}, {scope.c_str(), 10, 20}});
        adder.add(frame);
    }
    const auto summary = adder.take();
    check(summary.frame_count == 20 && summary.script_allocated_bytes == 100, "every frame is in the sum");
    check_eq(summary.scopes.size(), 11, "a scope of later frames finds its row");
    check_scope(summary, "Main", {.name = "loop", .total_ns = 2000, .self_ns = 1800, .max_ns = 100, .calls = 20});
    check_scope(summary,
                "Main",
                {.name = "a scope of an owned name, no. 9", .total_ns = 20, .self_ns = 20, .max_ns = 10, .calls = 2});

    const auto rest = adder.take();
    check(rest.frame_count == 0 && rest.scopes.empty(), "a sum that is taken starts again");
    frame_snapshot frame;
    add_thread(frame, "Main", {{"loop", 0, 10}});
    adder.add(frame);
    check_scope(adder.take(), "Main", {.name = "loop", .total_ns = 10, .self_ns = 10, .max_ns = 10, .calls = 1});
}

void test_the_summary_counts_nested_calls_once()
{
    std::printf("test_the_summary_counts_nested_calls_once\n");
    frame_snapshot frame;
    // A scope that calls itself, and one that comes back later in the same thread.
    add_thread(frame,
               "Main",
               {{"walk", 0, 100, 80}, {"walk", 10, 50, 30}, {"walk", 20, 30, 10}, {"walk", 200, 210, 5}});
    const auto summary = summarize_frames({&frame});
    check_scope(summary,
                "Main",
                {.name = "walk", .total_ns = 110, .self_ns = 110, .max_ns = 100, .allocated_bytes = 85, .calls = 4});
}

void test_the_summary_places_spans_by_their_times()
{
    std::printf("test_the_summary_places_spans_by_their_times\n");
    frame_snapshot frame;
    // As recorded: a span comes after what ran in it, a scope before.
    add_thread(frame, "Main", {{"loop", 0, 100}, {"query", 30, 40}, {"span", 20, 60}});
    // A record only says how long something took: it may reach back over the scopes before it.
    add_thread(frame, "Worker", {{"loop", 0, 100}, {"step", 10, 30}, {"record", 20, 50}});
    // A scope held across an await began in an earlier frame.
    add_thread(frame, "Await", {{"loop", 100, 200}, {"step", 110, 120}, {"held", 40, 150}});
    const auto summary = summarize_frames({&frame});
    check_scope(summary, "Main", {.name = "loop", .total_ns = 100, .self_ns = 60, .max_ns = 100, .calls = 1});
    check_scope(summary, "Main", {.name = "span", .total_ns = 40, .self_ns = 30, .max_ns = 40, .calls = 1});
    check_scope(summary, "Main", {.name = "query", .total_ns = 10, .self_ns = 10, .max_ns = 10, .calls = 1});
    check_scope(summary, "Worker", {.name = "loop", .total_ns = 100, .self_ns = 60, .max_ns = 100, .calls = 1});
    check_scope(summary, "Worker", {.name = "step", .total_ns = 20, .self_ns = 10, .max_ns = 20, .calls = 1});
    check_scope(summary, "Worker", {.name = "record", .total_ns = 30, .self_ns = 30, .max_ns = 30, .calls = 1});
    check_scope(summary, "Await", {.name = "loop", .total_ns = 100, .self_ns = 90, .max_ns = 100, .calls = 1});
    check_scope(summary, "Await", {.name = "held", .total_ns = 110, .self_ns = 60, .max_ns = 110, .calls = 1});
}

void test_overlapping_spans_share_their_time_once()
{
    std::printf("test_overlapping_spans_share_their_time_once\n");
    // Many scripts each hold a scope from their update to the end of the frame.
    std::vector<test_event> events{{"loop", 0, 1000}, {"update", 0, 100}, {"draw", 200, 500}};
    for(int64_t script = 0; script < 100; ++script)
    {
        events.push_back({"fire", 1 + script, 900 + script, 1798});
    }
    frame_snapshot frame;
    add_thread(frame, "Main", events);
    const auto summary = summarize_frames({&frame});
    // Two bytes in each nanosecond, which every script's scope measured.
    check_scope(summary,
                "Main",
                {.name = "fire",
                 .total_ns = 998,
                 .self_ns = 698,
                 .max_ns = 899,
                 .allocated_bytes = 1996,
                 .calls = 100});
    check_scope(summary, "Main", {.name = "draw", .total_ns = 300, .self_ns = 300, .max_ns = 300, .calls = 1});
    check_scope(summary, "Main", {.name = "update", .total_ns = 100, .self_ns = 1, .max_ns = 100, .calls = 1});
    check_scope(summary, "Main", {.name = "loop", .total_ns = 1000, .self_ns = 1, .max_ns = 1000, .calls = 1});
}

void run_profiler_threads_suite(rtti::context& ctx)
{
    (void)ctx;
    RUN_CASE(test_taking_events_never_reads_a_buffer_being_written());
    RUN_CASE(test_an_idle_thread_hands_over_at_the_take());
    RUN_CASE(test_a_full_ring_drops_new_events_until_taken());
    RUN_CASE(test_a_span_is_added_when_it_ends());
    RUN_CASE(test_an_open_span_holds_what_runs_in_it());
    RUN_CASE(test_nothing_is_measured_while_nothing_records());
    RUN_CASE(test_scopes_keep_the_memory_they_allocated());
    RUN_CASE(test_script_memory_is_measured_per_recorded_frame());
    RUN_CASE(test_the_summary_adds_up_scopes());
    RUN_CASE(test_frames_are_added_one_at_a_time());
    RUN_CASE(test_the_summary_counts_nested_calls_once());
    RUN_CASE(test_the_summary_places_spans_by_their_times());
    RUN_CASE(test_overlapping_spans_share_their_time_once());
}

} // namespace

REGISTER_TEST_SUITE("profiler threads", run_profiler_threads_suite, {.lane = ::unravel::suite_lane::exclusive})
