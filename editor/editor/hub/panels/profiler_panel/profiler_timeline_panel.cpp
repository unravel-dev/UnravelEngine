#include "profiler_timeline_panel.h"

#include "gpu_frame_stats_widgets.h"
#include "profiler_gpu_resources_section.h"
#include "profiler_eviction_section.h"
#include "../panel.h"
#include "../panel_section.h"
#include "../panel_toolbar.h"

#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>
#include <editor/format/format_bytes.h>
#include <editor/imgui/integration/fonts/icons/icons_material_design_icons.h>
#include <base/platform/process_memory.hpp>
#include <engine/settings/settings.h>
#include <graphics/graphics.h>
#include <dotnetpp/dotnetpp.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace unravel
{

namespace
{

constexpr float row_height = 20.0f;
/// Floor for the thread label column, which otherwise sizes itself to the widest
/// label. Keeps short names from cramping the lanes against the ruler.
constexpr float lane_header_min_width = 120.0f;
/// Keeps the thread labels off the border of the timeline child, which itself has no padding.
constexpr float lane_header_inset = 6.0f;
/// Total vertical space reserved for the frame histogram row (background + bars).
constexpr float frame_bar_height = 92.0f;
/// Stacked rows for managed heap and GPU memory (aligned to frame index axis).
constexpr float memory_hist_row_height = 72.0f;
constexpr float memory_hist_top_pad = 10.0f;
constexpr float kibibyte = 1024.0f;
constexpr float mebibyte = kibibyte * kibibyte;
/// The least of a row's height a bar takes, so that a small amount beside large ones still shows.
constexpr float memory_hist_min_bar = 0.02f;

/// A row of the histogram under the frame times: an amount of memory in each frame.
struct memory_row
{
    const char* id{};
    const char* label{};
    const char* tooltip{};
    ImU32 color{};
    /// The least the row's full height stands for, in bytes.
    float min_scale{};
    int64_t frame_snapshot::*frame_bytes{};
    /// The amount now, for the view before anything is recorded; null when only recorded frames have one.
    auto (*read_now)() -> int64_t {};
};

auto read_managed_heap() -> int64_t
{
    return dotnet::gc_get_used_size();
}

auto read_gpu_memory() -> int64_t
{
    const auto* stats = bgfx::getStats();
    return stats != nullptr ? stats->gpuMemoryUsed : 0;
}

auto read_process_memory() -> int64_t
{
    return static_cast<int64_t>(platform::get_process_resident_set_bytes());
}

constexpr std::array memory_rows{
    memory_row{"##script_allocations",
               "Script Allocations",
               "Shows the managed memory scripts allocated in each frame.",
               IM_COL32(224, 122, 158, 220),
               4.0f * kibibyte,
               &frame_snapshot::script_allocated_bytes,
               nullptr},
    memory_row{"##managed_heap",
               "Managed Heap",
               "Shows the managed heap in use in each frame.",
               IM_COL32(217, 156, 84, 220),
               mebibyte,
               &frame_snapshot::cpu_heap_used_bytes,
               read_managed_heap},
    memory_row{"##gpu_memory",
               "GPU Memory",
               "Shows the GPU memory in use in each frame.",
               IM_COL32(97, 158, 242, 220),
               mebibyte,
               &frame_snapshot::gpu_memory_used_bytes,
               read_gpu_memory},
    memory_row{"##process_rss",
               "Process RSS",
               "Shows the resident memory of the process in each frame.",
               IM_COL32(146, 204, 133, 220),
               mebibyte,
               &frame_snapshot::process_resident_bytes,
               read_process_memory},
};

auto get_row_bytes(const frame_snapshot* snapshot, const memory_row& row) -> float
{
    return snapshot != nullptr ? static_cast<float>(snapshot->*row.frame_bytes) : 0.0f;
}

/// What a row's full height stands for, so that the largest amount leaves some room above it.
auto get_row_scale(const memory_row& row, float largest_bytes) -> float
{
    constexpr float headroom = 1.1f;
    return std::max(largest_bytes, row.min_scale) * headroom;
}

auto memory_hist_inner_height() -> float
{
    return memory_hist_row_height - memory_hist_top_pad;
}

/// Empty band at the top of the histogram so the tallest bar does not touch the container edge.
constexpr float histogram_plot_top_pad = 14.0f;
/// Vertical span used to map @c scale_max ms to bar height (below the top pad).
constexpr float histogram_inner_height = frame_bar_height - histogram_plot_top_pad;
constexpr float ruler_height = 22.0f;
constexpr float min_visible_width_px = 1.0f;

constexpr float target_60fps_ms = 16.667f;
constexpr float target_30fps_ms = 33.333f;
/// How far over a budget a frame goes before it is colored as missed.
constexpr float frame_budget_tolerance = 1.05f;

/// Fill of the record toggle while it captures.
constexpr ImU32 recording_color = IM_COL32(200, 60, 60, 255);
/// One frame at 60 FPS: what Fit returns the timeline to.
constexpr double default_view_duration_ns = 20'000'000.0;
constexpr float section_gap_units = 0.35f;
constexpr float muted_text_alpha = 0.55f;

auto section_gap() -> float
{
    return ImFloor(ImGui::GetFontSize() * section_gap_units);
}

auto muted_color() -> ImU32
{
    return ImGui::GetColorU32(ImGuiCol_Text, muted_text_alpha);
}

constexpr double min_view_duration_ns = 100'000.0;
constexpr double max_view_duration_ns = 2'000'000'000.0;

/// Hard cap so a single lane cannot dominate the scroll range (bad profiler depth, etc.).
constexpr uint16_t max_timeline_lane_depth = 48;
constexpr float thread_lane_spacing = 4.0f;
constexpr float timeline_wheel_scroll_px = 40.0f;

auto lane_height_for_depth(uint16_t max_depth) -> float
{
    const uint16_t d = std::min(max_depth, max_timeline_lane_depth);
    return (static_cast<float>(d) + 1.0f) * row_height + 2.0f;
}

/// Max nesting depth for lane height from timestamps, not stored @c ev.depth.
/// Imbalanced profile_begin/end (e.g. GPU/gfx callbacks) can inflate @c buf.depth while intervals
/// still nest only a few levels; max(ev.depth) then reserves dozens of empty rows.
auto max_nesting_depth_for_thread_in_view(const std::vector<const frame_snapshot*>& frames,
                                          uint16_t thread_index,
                                          double view_start_ns,
                                          double view_end_ns) -> uint16_t
{
    struct span
    {
        int64_t s{};
        int64_t e{};
    };

    std::vector<span> spans;
    spans.reserve(512);

    for(const frame_snapshot* frame : frames)
    {
        if(!frame)
        {
            continue;
        }
        for(const auto& ts : frame->threads)
        {
            if(ts.thread_index != thread_index)
            {
                continue;
            }
            for(const auto& ev : ts.events)
            {
                if(ev.end_ns <= ev.start_ns)
                {
                    continue;
                }
                const double es = static_cast<double>(ev.start_ns);
                const double ee = static_cast<double>(ev.end_ns);
                if(ee < view_start_ns || es > view_end_ns)
                {
                    continue;
                }
                spans.push_back({ev.start_ns, ev.end_ns});
            }
        }
    }

    if(spans.empty())
    {
        return 0;
    }

    std::sort(spans.begin(), spans.end(), [](const span& a, const span& b) -> bool
        {
            if(a.s != b.s)
            {
                return a.s < b.s;
            }
            return a.e > b.e;
        });

    std::vector<int64_t> active_ends;
    active_ends.reserve(spans.size());
    uint16_t max_d = 0;

    for(const span& sp : spans)
    {
        while(!active_ends.empty() && active_ends.back() <= sp.s)
        {
            active_ends.pop_back();
        }
        const auto d = static_cast<uint16_t>(active_ends.size());
        if(d > max_d)
        {
            max_d = d;
        }
        active_ends.push_back(sp.e);
    }

    return max_d;
}

auto color_from_hash(uint32_t hash) -> ImU32
{
    float h = static_cast<float>(hash % 360) / 360.0f;
    float s = 0.5f + static_cast<float>((hash >> 12) % 30) / 100.0f;
    float v = 0.6f + static_cast<float>((hash >> 20) % 30) / 100.0f;

    float r{}, g{}, b{};
    ImGui::ColorConvertHSVtoRGB(h, s, v, r, g, b);
    return IM_COL32(
        static_cast<int>(r * 255),
        static_cast<int>(g * 255),
        static_cast<int>(b * 255),
        220);
}

auto dim_color(ImU32 col) -> ImU32
{
    int r = static_cast<int>((col >> IM_COL32_R_SHIFT) & 0xFF) * 2 / 5;
    int g = static_cast<int>((col >> IM_COL32_G_SHIFT) & 0xFF) * 2 / 5;
    int b = static_cast<int>((col >> IM_COL32_B_SHIFT) & 0xFF) * 2 / 5;
    return IM_COL32(r, g, b, 140);
}

constexpr int64_t nanoseconds_per_microsecond = 1'000;
constexpr int64_t nanoseconds_per_millisecond = 1'000'000;
/// The wall clock ticks at 10 MHz: a split time is shown no finer than that.
constexpr int64_t time_split_step_ns = 100;
constexpr int64_t permille_whole = 1'000;

/// A wall time split into busy and idle, as tooltip text. Formatted one by one, each picked its
/// own unit and rounding: 1.1037 ms of wall showed as 1.10 ms next to 1.10 ms busy and 3.7 us
/// idle. Here all three share the unit the wall time picks, wall and busy are rounded to its step
/// first, and idle is what the rounded busy time leaves of the rounded wall time.
struct time_split
{
    std::string wall;
    std::string busy;
    std::string idle;
    /// Tenths of a percent, so that the two shares add up to exactly 100.0%.
    int64_t busy_permille{};
    int64_t idle_permille{};
    bool has_idle{};
};

auto make_time_split(int64_t wall_ns, int64_t busy_ns) -> time_split
{
    struct time_unit
    {
        const char* name{};
        int64_t divisor{};
        int64_t step{};
        int decimals{};
    };
    const time_unit unit = wall_ns < nanoseconds_per_microsecond   ? time_unit{"ns", 1, 1, 0}
                           : wall_ns < nanoseconds_per_millisecond ? time_unit{"us", nanoseconds_per_microsecond, time_split_step_ns, 1}
                                                                   : time_unit{"ms", nanoseconds_per_millisecond, time_split_step_ns, 4};
    const auto to_steps = [&unit](int64_t ns) -> int64_t
    {
        return (std::max<int64_t>(0, ns) + unit.step / 2) / unit.step;
    };
    const auto format_steps = [&unit](int64_t steps) -> std::string
    {
        const double value = static_cast<double>(steps * unit.step) / static_cast<double>(unit.divisor);
        return fmt::format("{:.{}f} {}", value, unit.decimals, unit.name);
    };
    const int64_t wall_steps = to_steps(wall_ns);
    const int64_t busy_steps = to_steps(busy_ns);
    const int64_t idle_steps = std::max<int64_t>(0, wall_steps - busy_steps);
    time_split split{};
    split.wall = format_steps(wall_steps);
    split.busy = format_steps(busy_steps);
    split.idle = format_steps(idle_steps);
    split.busy_permille = wall_steps > 0 ? (busy_steps * permille_whole + wall_steps / 2) / wall_steps : permille_whole;
    split.idle_permille = std::max<int64_t>(0, permille_whole - split.busy_permille);
    split.has_idle = idle_steps > 0;
    return split;
}

auto to_percent(int64_t permille) -> float
{
    return static_cast<float>(permille) / 10.0f;
}

using lane_context = profiler_timeline_panel::lane_context;

struct event_lane_geom
{
    bool ok{};
    float x0{};
    float y0{};
    float x1{};
    float y1{};
};

auto compute_event_geom(const lane_context& lc, const profile_event& ev) -> event_lane_geom
{
    event_lane_geom g{};
    const double ev_start = static_cast<double>(ev.start_ns);
    const double ev_end = static_cast<double>(ev.end_ns);

    if(ev_end < lc.view_start_ns || ev_start > lc.view_end_ns)
    {
        return g;
    }

    g.x0 = lc.canvas_pos.x + static_cast<float>((ev_start - lc.view_start_ns) / lc.ns_per_pixel);
    g.x1 = lc.canvas_pos.x + static_cast<float>((ev_end - lc.view_start_ns) / lc.ns_per_pixel);
    g.x0 = std::max(g.x0, lc.canvas_pos.x);
    g.x1 = std::min(g.x1, lc.canvas_pos.x + lc.lane_content_width);

    if((g.x1 - g.x0) < min_visible_width_px)
    {
        return g;
    }
    // Whole pixels, so that events that touch meet without a line of the background between them.
    g.x0 = ImRoundSigned(g.x0);
    g.x1 = ImRoundSigned(g.x1);

    g.y0 = lc.canvas_pos.y + static_cast<float>(ev.depth) * row_height;
    g.y1 = g.y0 + row_height - 1.0f;
    g.ok = true;
    return g;
}

auto hist_index_of(performance_profiler* profiler, const frame_snapshot* snap) -> uint32_t
{
    if(!profiler || !snap)
    {
        return UINT32_MAX;
    }
    const uint32_t n = profiler->get_frame_count();
    for(uint32_t i = 0; i < n; ++i)
    {
        if(profiler->get_frame_snapshot(i) == snap)
        {
            return i;
        }
    }
    return UINT32_MAX;
}

constexpr ImU32 wait_color_selected = IM_COL32(50, 50, 55, 200);
constexpr ImU32 wait_color_dimmed = IM_COL32(30, 30, 35, 140);

auto compute_cpu_ratio(const profile_event& ev) -> float
{
    int64_t wall = ev.end_ns - ev.start_ns;
    int64_t cpu = ev.cpu_end_ns - ev.cpu_start_ns;
    if(wall <= 0 || cpu <= 0)
    {
        return 1.0f;
    }
    return std::clamp(static_cast<float>(cpu) / static_cast<float>(wall), 0.0f, 1.0f);
}

auto histogram_bar_color(float ms) -> ImU32
{
    // A tolerance over the target: at 60 FPS the frames land either side of 16.667 ms, and an
    // exact threshold made the histogram flicker green / amber frame by frame.
    if(ms > target_30fps_ms * frame_budget_tolerance)
    {
        return IM_COL32(242, 102, 102, 210);
    }
    if(ms > target_60fps_ms * frame_budget_tolerance)
    {
        return IM_COL32(242, 179, 64, 210);
    }
    return IM_COL32(115, 204, 115, 210);
}

/// Draw one histogram column (optionally with CPU/wait split and outline).
void draw_histogram_column(ImDrawList* draw_list,
                           float x0,
                           float x1,
                           float bottom_y,
                           float ms,
                           float cpu_ratio,
                           float scale_max,
                           bool draw_cpu_split,
                           bool draw_outline)
{
    if(ms <= 0.0f || scale_max <= 0.0f)
    {
        return;
    }
    const float h_frac = std::clamp(ms / scale_max, 0.01f, 1.0f);
    const float bar_h = histogram_inner_height * h_frac;
    // Whole pixels, so that neighbouring columns meet and the outline lies on the fill.
    x0 = ImRoundSigned(x0);
    x1 = ImRoundSigned(x1);
    const float y_top = ImRoundSigned(bottom_y - bar_h);
    const ImU32 cpu_col = histogram_bar_color(ms);
    // Full bar height = frame wall time. Base fill must contrast with the chart background
    // (30,30,30) so wait time is visible; the old wait color matched the bg and looked empty.
    constexpr ImU32 hist_wait_fill = IM_COL32(72, 72, 88, 255);
    if(draw_cpu_split)
    {
        draw_list->AddRectFilled(ImVec2(x0, y_top), ImVec2(x1, bottom_y), hist_wait_fill);
        const float cpu_h = bar_h * std::clamp(cpu_ratio, 0.0f, 1.0f);
        if(cpu_h >= min_visible_width_px)
        {
            draw_list->AddRectFilled(ImVec2(x0, ImRoundSigned(bottom_y - cpu_h)), ImVec2(x1, bottom_y), cpu_col);
        }
    }
    else
    {
        draw_list->AddRectFilled(ImVec2(x0, y_top), ImVec2(x1, bottom_y), cpu_col);
    }
    if(draw_outline && (x1 - x0) >= 2.0f)
    {
        draw_list->AddRect(ImVec2(x0, y_top), ImVec2(x1, bottom_y),
                           IM_COL32(140, 140, 160, 140), 0.0f, 1.0f);
    }
}

void render_histogram_bars(ImDrawList* draw_list,
                           performance_profiler* profiler,
                           int32_t first_frame,
                           int32_t last_frame,
                           ImVec2 canvas_pos,
                           float bottom_y,
                           float bar_width,
                           float hist_start,
                           float entry_w,
                           float scale_max)
{
    draw_list->PushClipRect(canvas_pos,
                            ImVec2(canvas_pos.x + bar_width, canvas_pos.y + frame_bar_height), true);

    // When many frames share a pixel, max-pool into one column so spikes stay visible
    // without emitting thousands of overlapping ImGui primitives.
    constexpr float min_column_px = 1.0f;
    const bool use_pixel_buckets = entry_w < min_column_px;
    // Always show busy vs wait (matches Frame Loop). Skip outlines when columns are thin.
    constexpr bool draw_cpu_split = true;
    const bool draw_outline = entry_w >= 4.0f;

    if(use_pixel_buckets && entry_w > 0.0f)
    {
        const int32_t col_count = std::max(1, static_cast<int32_t>(std::floor(bar_width)));
        for(int32_t col = 0; col < col_count; ++col)
        {
            const float i0f = hist_start + static_cast<float>(col) / entry_w;
            const float i1f = hist_start + static_cast<float>(col + 1) / entry_w;
            int32_t i0 = std::max(first_frame, static_cast<int32_t>(std::floor(i0f)));
            int32_t i1 = std::min(last_frame, static_cast<int32_t>(std::ceil(i1f)) - 1);
            if(i1 < i0)
            {
                continue;
            }
            float peak_ms = 0.0f;
            float peak_cpu = 1.0f;
            for(int32_t i = i0; i <= i1; ++i)
            {
                const auto* snap = profiler->get_frame_snapshot(static_cast<uint32_t>(i));
                if(snap == nullptr || snap->frame_wall_ms <= 0.0f)
                {
                    continue;
                }
                if(snap->frame_wall_ms > peak_ms)
                {
                    peak_ms = snap->frame_wall_ms;
                    peak_cpu = snap->frame_cpu_ratio;
                }
            }
            const float x0 = canvas_pos.x + static_cast<float>(col);
            const float x1 = canvas_pos.x + static_cast<float>(col + 1);
            draw_histogram_column(draw_list, x0, x1, bottom_y, peak_ms, peak_cpu, scale_max, draw_cpu_split, false);
        }
    }
    else
    {
        for(int32_t i = first_frame; i <= last_frame; ++i)
        {
            const auto* snap = profiler->get_frame_snapshot(static_cast<uint32_t>(i));
            if(snap == nullptr || snap->frame_wall_ms <= 0.0f)
            {
                continue;
            }
            const float x0 = canvas_pos.x + (static_cast<float>(i) - hist_start) * entry_w;
            const float x1 = canvas_pos.x + (static_cast<float>(i + 1) - hist_start) * entry_w;
            draw_histogram_column(draw_list,
                                  x0,
                                  x1,
                                  bottom_y,
                                  snap->frame_wall_ms,
                                  snap->frame_cpu_ratio,
                                  scale_max,
                                  draw_cpu_split,
                                  draw_outline);
        }
    }

    draw_list->PopClipRect();
}

/// The name of a guide line, at its right end so the bars stay clear of it.
void draw_guide_label(ImDrawList* draw_list, float right_x, float line_y, ImU32 color, const char* text)
{
    const ImVec2 text_size = ImGui::CalcTextSize(text);
    const ImVec2 pos(right_x - text_size.x - 4.0f, line_y - text_size.y - 1.0f);
    draw_list->AddText(pos, color, text);
}

void render_histogram_guides(ImDrawList* draw_list,
                              ImVec2 canvas_pos,
                              float bar_width,
                              float bottom_y,
                              float scale_max)
{
    float line_60_y = bottom_y - histogram_inner_height * (target_60fps_ms / scale_max);
    draw_list->AddLineH(canvas_pos.x, canvas_pos.x + bar_width, line_60_y,
                       IM_COL32(115, 204, 115, 90));
    draw_guide_label(draw_list, canvas_pos.x + bar_width, line_60_y, IM_COL32(115, 204, 115, 200), "60 FPS");

    if(target_30fps_ms < scale_max)
    {
        float line_30_y = bottom_y - histogram_inner_height * (target_30fps_ms / scale_max);
        draw_list->AddLineH(canvas_pos.x, canvas_pos.x + bar_width, line_30_y,
                           IM_COL32(242, 179, 64, 90));
        draw_guide_label(draw_list, canvas_pos.x + bar_width, line_30_y, IM_COL32(242, 179, 64, 200), "30 FPS");
    }
}

/// Horizontal scale guides for a memory row (same idea as @ref render_histogram_guides for frame ms).
void render_memory_histogram_guides(ImDrawList* draw_list,
                                    ImVec2 row_top_left,
                                    float bar_width,
                                    float scale_max)
{
    const float inner_h = memory_hist_inner_height();
    const float bottom_y = row_top_left.y + memory_hist_row_height;
    constexpr ImU32 line_col = IM_COL32(130, 130, 155, 95);
    constexpr ImU32 text_col = IM_COL32(200, 200, 220, 175);

    // Mid-scale reference (50% of current vertical max).
    {
        constexpr float frac = 0.5f;
        const float y = bottom_y - inner_h * frac;
        draw_list->AddLineH(row_top_left.x, row_top_left.x + bar_width, y, line_col);
        const auto pretty = format_bytes(static_cast<uint64_t>(scale_max * frac), 0);
        draw_list->AddText(ImVec2(row_top_left.x + 2.0f, y - 13.0f), text_col, pretty.c_str());
    }

    // Top of plot = max of scale (bars map to this row height).
    {
        const float y = bottom_y - inner_h;
        draw_list->AddLineH(row_top_left.x, row_top_left.x + bar_width, y, line_col);
        const auto pretty = format_bytes(static_cast<uint64_t>(scale_max), 0);
        const std::string label = fmt::format("max {}", pretty);
        const ImVec2 ts = ImGui::CalcTextSize(label.c_str());
        draw_list->AddText(ImVec2(row_top_left.x + bar_width - ts.x - 4.0f, y - 13.0f), text_col,
                           label.c_str());
    }
}

/// One bar of a memory row, from its bottom up. An amount of nothing has none.
void draw_memory_column(ImDrawList* draw_list,
                        float x0,
                        float x1,
                        float bottom_y,
                        float bytes,
                        float scale_max,
                        ImU32 color,
                        bool draw_outline)
{
    if(bytes <= 0.0f)
    {
        return;
    }
    const float bar_h = memory_hist_inner_height() * std::clamp(bytes / scale_max, memory_hist_min_bar, 1.0f);
    // Whole pixels, so that neighbouring columns meet and the outline lies on the fill.
    x0 = ImRoundSigned(x0);
    x1 = ImRoundSigned(x1);
    const float y_top = ImRoundSigned(bottom_y - bar_h);
    draw_list->AddRectFilled(ImVec2(x0, y_top), ImVec2(x1, bottom_y), color);
    if(draw_outline && (x1 - x0) >= 2.0f)
    {
        draw_list->AddRect(ImVec2(x0, y_top), ImVec2(x1, bottom_y),
                           IM_COL32(100, 100, 120, 100), 0.0f, 1.0f);
    }
}

void render_memory_row(ImDrawList* draw_list,
                       performance_profiler* profiler,
                       int32_t first_frame,
                       int32_t last_frame,
                       ImVec2 row_top_left,
                       float bar_width,
                       float hist_start,
                       float entry_w,
                       float scale_max,
                       const memory_row& row)
{
    const float bottom_y = row_top_left.y + memory_hist_row_height;
    draw_list->PushClipRect(row_top_left,
                            ImVec2(row_top_left.x + bar_width, row_top_left.y + memory_hist_row_height),
                            true);

    constexpr float min_column_px = 1.0f;
    const bool use_pixel_buckets = entry_w < min_column_px && entry_w > 0.0f;
    const bool draw_outline = entry_w >= 4.0f;

    const auto draw_column = [&](float x0, float x1, float bytes)
    {
        draw_memory_column(draw_list, x0, x1, bottom_y, bytes, scale_max, row.color, draw_outline);
    };

    if(use_pixel_buckets)
    {
        const int32_t col_count = std::max(1, static_cast<int32_t>(std::floor(bar_width)));
        for(int32_t col = 0; col < col_count; ++col)
        {
            const float i0f = hist_start + static_cast<float>(col) / entry_w;
            const float i1f = hist_start + static_cast<float>(col + 1) / entry_w;
            int32_t i0 = std::max(first_frame, static_cast<int32_t>(std::floor(i0f)));
            int32_t i1 = std::min(last_frame, static_cast<int32_t>(std::ceil(i1f)) - 1);
            if(i1 < i0)
            {
                continue;
            }
            float peak = 0.0f;
            for(int32_t i = i0; i <= i1; ++i)
            {
                peak = std::max(peak, get_row_bytes(profiler->get_frame_snapshot(static_cast<uint32_t>(i)), row));
            }
            draw_column(row_top_left.x + static_cast<float>(col), row_top_left.x + static_cast<float>(col + 1), peak);
        }
    }
    else
    {
        for(int32_t i = first_frame; i <= last_frame; ++i)
        {
            const auto* snap = profiler->get_frame_snapshot(static_cast<uint32_t>(i));
            if(snap == nullptr)
            {
                continue;
            }
            const float x0 = row_top_left.x + (static_cast<float>(i) - hist_start) * entry_w;
            const float x1 = row_top_left.x + (static_cast<float>(i + 1) - hist_start) * entry_w;
            draw_column(x0, x1, get_row_bytes(snap, row));
        }
    }

    draw_list->PopClipRect();
}

/// Drawn over the bars, which may fill the row.
void draw_memory_row_label(ImDrawList* draw_list, ImVec2 row_top_left, const memory_row& row)
{
    draw_list->AddText(ImVec2(row_top_left.x + 4, row_top_left.y + 2), IM_COL32(180, 180, 200, 200), row.label);
}

void render_live_sample_row(ImDrawList* draw_list,
                            ImVec2 row_top_left,
                            float bar_width,
                            const sample_data& samples,
                            float scale_max,
                            ImU32 fill_col,
                            bool is_frame_ms_row,
                            const sample_data* busy_samples = nullptr)
{
    const int n = static_cast<int>(sample_data::num_samples);
    if(n <= 0 || scale_max <= 0.0f)
    {
        return;
    }
    const float entry_w = bar_width / static_cast<float>(n);
    const float bottom_y = row_top_left.y + (is_frame_ms_row ? frame_bar_height : memory_hist_row_height);

    draw_list->PushClipRect(row_top_left,
                            ImVec2(row_top_left.x + bar_width,
                                   row_top_left.y + (is_frame_ms_row ? frame_bar_height : memory_hist_row_height)),
                            true);

    const ImU32 row_bg = is_frame_ms_row ? IM_COL32(30, 30, 30, 255) : IM_COL32(26, 26, 28, 255);
    draw_list->AddRectFilled(row_top_left, ImVec2(row_top_left.x + bar_width, bottom_y), row_bg);

    const int offset = samples.get_offset();
    const float* vals = samples.get_values();
    const float* busy_vals = (busy_samples != nullptr) ? busy_samples->get_values() : nullptr;
    const int busy_offset = (busy_samples != nullptr) ? busy_samples->get_offset() : 0;
    const bool draw_busy_split = is_frame_ms_row && busy_vals != nullptr;
    const bool draw_outline = entry_w >= 4.0f;
    const bool use_pixel_buckets = entry_w < 1.0f;

    auto busy_ratio_at = [&](int sample_col, float wall_ms) -> float
    {
        if(!draw_busy_split || wall_ms <= 0.001f)
        {
            return 1.0f;
        }
        const int bidx = (busy_offset + sample_col) % n;
        return std::clamp(busy_vals[bidx] / wall_ms, 0.0f, 1.0f);
    };

    if(use_pixel_buckets)
    {
        const int col_count = std::max(1, static_cast<int>(std::floor(bar_width)));
        const float samples_per_col = static_cast<float>(n) / static_cast<float>(col_count);
        for(int col = 0; col < col_count; ++col)
        {
            const int s0 = static_cast<int>(std::floor(static_cast<float>(col) * samples_per_col));
            int s1 = static_cast<int>(std::floor(static_cast<float>(col + 1) * samples_per_col)) - 1;
            s1 = std::max(s0, std::min(s1, n - 1));
            float peak = 0.0f;
            float peak_ratio = 1.0f;
            for(int s = s0; s <= s1; ++s)
            {
                const int idx = (offset + s) % n;
                const float v = vals[idx];
                if(v > peak)
                {
                    peak = v;
                    peak_ratio = busy_ratio_at(s, v);
                }
            }
            const float x0 = row_top_left.x + static_cast<float>(col);
            const float x1 = row_top_left.x + static_cast<float>(col + 1);
            if(is_frame_ms_row)
            {
                draw_histogram_column(draw_list, x0, x1, bottom_y, peak, peak_ratio, scale_max, draw_busy_split,
                                      false);
            }
            else
            {
                draw_memory_column(draw_list, x0, x1, bottom_y, peak, scale_max, fill_col, false);
            }
        }
    }
    else
    {
        for(int col = 0; col < n; ++col)
        {
            const int idx = (offset + col) % n;
            const float v = vals[idx];
            const float x0 = row_top_left.x + static_cast<float>(col) * entry_w;
            const float x1 = row_top_left.x + static_cast<float>(col + 1) * entry_w;
            if(is_frame_ms_row)
            {
                draw_histogram_column(draw_list,
                                      x0,
                                      x1,
                                      bottom_y,
                                      v,
                                      busy_ratio_at(col, v),
                                      scale_max,
                                      draw_busy_split,
                                      draw_outline);
            }
            else
            {
                draw_memory_column(draw_list, x0, x1, bottom_y, v, scale_max, fill_col, draw_outline);
            }
        }
    }

    draw_list->PopClipRect();
}

void render_histogram_cursor(ImDrawList* draw_list,
                              float plot_top_y,
                              float bottom_y,
                              float bar_width,
                              int32_t selected_idx,
                              float hist_start,
                              float entry_w,
                              float canvas_x)
{
    float cursor_x = canvas_x + (static_cast<float>(selected_idx) + 0.5f - hist_start) * entry_w;
    if(cursor_x < canvas_x - 10.0f || cursor_x > canvas_x + bar_width + 10.0f)
    {
        return;
    }

    draw_list->AddLineV(cursor_x, plot_top_y, bottom_y,
                       IM_COL32(255, 255, 255, 220), 1.5f, ImDrawFlags_StrokeCenterBiased);

    constexpr float tri_half = 5.0f;
    constexpr float tri_h = 7.0f;
    draw_list->AddTriangleFilled(
        ImVec2(cursor_x - tri_half, plot_top_y),
        ImVec2(cursor_x + tri_half, plot_top_y),
        ImVec2(cursor_x, plot_top_y + tri_h),
        IM_COL32(255, 255, 255, 230));
}

} // namespace

void profiler_timeline_panel::timeline_render_event_block(const lane_context& lc,
                                                          const profile_event& ev,
                                                          bool is_reference_frame,
                                                          const std::string& thread_name,
                                                          profiler_timeline_panel* panel,
                                                          uint32_t hist_frame_idx,
                                                          uint16_t thread_idx,
                                                          uint32_t event_idx)
{
    const event_lane_geom g = compute_event_geom(lc, ev);
    if(!g.ok)
    {
        return;
    }

    const float x0 = g.x0;
    const float y0 = g.y0;
    const float x1 = g.x1;
    const float y1 = g.y1;

    const bool is_scope_selected =
        panel != nullptr && panel->is_timeline_scope_selected(hist_frame_idx, thread_idx, event_idx);

    if(panel != nullptr && hist_frame_idx != UINT32_MAX &&
       ImGui::IsMouseClicked(ImGuiMouseButton_Left) && ImGui::IsWindowHovered(ImGuiHoveredFlags_None))
    {
        const ImVec2 mouse = ImGui::GetMousePos();
        if(mouse.x >= x0 && mouse.x <= x1 && mouse.y >= y0 && mouse.y <= y1)
        {
            panel->set_timeline_scope_selection(hist_frame_idx, thread_idx, event_idx, ev.name());
        }
    }

    ImDrawList* draw_list = ImGui::GetWindowDrawList();

    ImU32 cpu_color = color_from_hash(ev.color_hash);
    if(!is_reference_frame)
    {
        cpu_color = dim_color(cpu_color);
    }

    const float cpu_ratio = compute_cpu_ratio(ev);
    const float rect_w = x1 - x0;
    const float cpu_x1 = ImRoundSigned(x0 + rect_w * cpu_ratio);

    draw_list->AddRectFilled(ImVec2(x0, y0), ImVec2(cpu_x1, y1), cpu_color);

    if(cpu_ratio < 0.99f)
    {
        const ImU32 wait_col = is_reference_frame ? wait_color_selected : wait_color_dimmed;
        draw_list->AddRectFilled(ImVec2(cpu_x1, y0), ImVec2(x1, y1), wait_col);
    }

    draw_list->AddRect(ImVec2(x0, y0), ImVec2(x1, y1), IM_COL32(0, 0, 0, 80));

    if(is_scope_selected)
    {
        draw_list->AddRect(ImVec2(x0 - 1.0f, y0 - 1.0f), ImVec2(x1 + 1.0f, y1 + 1.0f),
                           IM_COL32(255, 230, 90, 255), 0.0f, 2.5f);
    }

    const float rect_h = y1 - y0;
    constexpr float min_text_width_px = 8.0f;
    if(rect_w > min_text_width_px)
    {
        ImVec2 text_size = ImGui::CalcTextSize(ev.name());
        float fit_ratio = std::clamp(rect_w / std::max(text_size.x + 4.0f, 1.0f), 0.0f, 1.0f);
        int base_alpha = is_reference_frame ? 240 : 180;
        int alpha = static_cast<int>(static_cast<float>(base_alpha) * fit_ratio);
        ImU32 text_col = is_reference_frame
            ? IM_COL32(255, 255, 255, alpha)
            : IM_COL32(180, 180, 180, alpha);

        float tx = x0 + std::max(0.0f, (rect_w - text_size.x) * 0.5f);
        float ty = y0 + (rect_h - text_size.y) * 0.5f;

        draw_list->PushClipRect(ImVec2(x0, y0), ImVec2(x1, y1), true);
        draw_list->AddText(ImVec2(tx, ty), text_col, ev.name());
        draw_list->PopClipRect();
    }

    const ImVec2 mouse = ImGui::GetMousePos();
    if(mouse.x >= x0 && mouse.x <= x1 && mouse.y >= y0 && mouse.y <= y1)
    {
        const time_split split = make_time_split(ev.end_ns - ev.start_ns, ev.cpu_end_ns - ev.cpu_start_ns);

        ImGui::SetNextWindowViewportToCurrent();
        ImGui::BeginTooltip();
        ImGui::Text("%s", ev.name());
        ImGui::Text("Wall:   %s", split.wall.c_str());
        ImGui::Text("Busy:   %s (%.1f%%)", split.busy.c_str(), to_percent(split.busy_permille));
        if(split.has_idle)
        {
            ImGui::Text("Idle:   %s (%.1f%%)", split.idle.c_str(), to_percent(split.idle_permille));
        }
        ImGui::Text("Depth:  %d", ev.depth);
        ImGui::Text("Thread: %s", thread_name.c_str());
        ImGui::EndTooltip();
    }
}

void profiler_timeline_panel::validate_timeline_scope_selection(uint32_t frame_count)
{
    if(!has_timeline_scope_selection_)
    {
        return;
    }
    if(frame_count == 0 || selected_scope_hist_frame_ >= frame_count)
    {
        has_timeline_scope_selection_ = false;
        selected_scope_label_.clear();
        return;
    }

    auto* profiler = get_app_profiler();
    const frame_snapshot* snap = profiler->get_frame_snapshot(selected_scope_hist_frame_);
    if(!snap)
    {
        has_timeline_scope_selection_ = false;
        selected_scope_label_.clear();
        return;
    }

    for(const auto& ts : snap->threads)
    {
        if(ts.thread_index != selected_scope_thread_index_)
        {
            continue;
        }
        if(selected_scope_event_index_ >= ts.events.size())
        {
            has_timeline_scope_selection_ = false;
            selected_scope_label_.clear();
        }
        return;
    }

    has_timeline_scope_selection_ = false;
    selected_scope_label_.clear();
}

profiler_timeline_panel::profiler_timeline_panel(imgui_panels* parent, const char* name)
    : name_(name)
    , parent_(parent)
{
}

void profiler_timeline_panel::on_frame_ui_render(rtti::context& ctx, const char* name)
{
    if(show_request_)
    {
        show_request_ = false;
        show_ = true;
    }

    if(!show_)
    {
        return;
    }

    // The size it first opens at, given again by a layout that has no place for it.
    ImGui::SetNextWindowSize(ImGui::GetMainViewport()->Size * 0.5f, ImGuiCond_FirstUseEver);
    if(ImGui::Begin(name, &show_))
    {
        draw_ui(ctx);
    }
    ImGui::End();
}

void profiler_timeline_panel::show(bool s)
{
    show_request_ = s;
}

void profiler_timeline_panel::draw_ui(rtti::context& ctx)
{
    draw_recording_toolbar();

    ImGui::Dummy(ImVec2(0.0f, section_gap()));

    draw_frame_selector_bar();

    if(view_ == view::scopes)
    {
        draw_scopes();
    }
    else
    {
        draw_timeline();
    }

    draw_profiler_bottom_sections(ctx);
}

void profiler_timeline_panel::draw_scopes()
{
    auto* profiler = get_app_profiler();
    const uint32_t frame_count = profiler->get_frame_count();
    const uint32_t selected = frame_count > 0 ? get_selected_frame(frame_count) : 0;
    scope_table_.draw(*profiler, get_shown_frames(frame_count), selected);
}

auto profiler_timeline_panel::get_histogram_view(uint32_t frame_count) const -> histogram_view
{
    const auto count = static_cast<float>(frame_count);
    const float range = hist_range_ <= 0.0f ? count : std::min(hist_range_, count);
    const float newest_start = count - range;
    return {auto_follow_ ? newest_start : std::clamp(hist_start_, 0.0f, newest_start), range};
}

auto profiler_timeline_panel::get_shown_frames(uint32_t frame_count) const -> frame_range
{
    const histogram_view shown = get_histogram_view(frame_count);
    const auto first = static_cast<uint32_t>(shown.start);
    const auto end = std::min(static_cast<uint32_t>(std::ceil(shown.start + shown.range)), frame_count);
    return {first, end - first};
}

auto profiler_timeline_panel::get_selected_frame(uint32_t frame_count) const -> uint32_t
{
    const uint32_t newest = frame_count - 1;
    return auto_follow_ ? newest : std::min(static_cast<uint32_t>(std::max(selected_frame_, 0)), newest);
}

void profiler_timeline_panel::draw_selected_scope() const
{
    if(has_timeline_scope_selection_ && !selected_scope_label_.empty())
    {
        ImGui::Dummy(ImVec2(0.0f, section_gap()));
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(muted_color()), "%s", "Selected");
        ImGui::SameLine();
        ImGui::TextUnformatted(selected_scope_label_.c_str());
    }
}

// ============================================================================
// Recording toolbar
// ============================================================================

void profiler_timeline_panel::draw_recording_toolbar()
{
    auto* profiler = get_app_profiler();
    const bool is_recording = profiler->get_recording_state() == recording_state::recording;
    const uint32_t frame_count = profiler->get_frame_count();

    if(!panel_toolbar::begin_strip("##profiler_toolbar"))
    {
        panel_toolbar::end_strip();
        return;
    }

    const char* record_text = is_recording ? ICON_MDI_PAUSE " Recording" : ICON_MDI_RECORD " Record";
    if(panel_toolbar::toggle("##record",
                             record_text,
                             is_recording,
                             is_recording ? "Pause the capture" : "Capture frames",
                             ICON_MDI_PAUSE " Recording",
                             recording_color))
    {
        if(is_recording)
        {
            profiler->set_recording_state(recording_state::paused);
            auto_follow_ = false;
            if(frame_count > 0)
            {
                selected_frame_ = static_cast<int32_t>(frame_count - 1);
                last_centered_frame_ = -2;
            }
        }
        else
        {
            profiler->set_recording_state(recording_state::recording);
            auto_follow_ = true;
            last_centered_frame_ = -2;
        }
    }

    if(panel_toolbar::button("##clear", ICON_MDI_DELETE " Clear", "Drop the captured frames"))
    {
        profiler->clear_history();
        selected_frame_ = -1;
        last_centered_frame_ = -2;
        has_timeline_scope_selection_ = false;
        selected_scope_label_.clear();
    }

    panel_toolbar::separator();

    if(panel_toolbar::button("##fit", ICON_MDI_FIT_TO_PAGE " Fit", "Show one frame of the timeline again"))
    {
        last_centered_frame_ = -2;
        view_duration_ns_ = default_view_duration_ns;
        hist_start_ = 0.0f;
        hist_range_ = 0.0f;
    }

    draw_history_dropdown(profiler);

    panel_toolbar::separator();
    draw_view_switch();
    panel_toolbar::separator();

    const std::string frames_text = frame_count > 0 ? fmt::format("{} frames", frame_count) : "No frames";
    panel_toolbar::label(frames_text.c_str());
    if(frame_count > 0)
    {
        const int32_t display_idx = auto_follow_ ? static_cast<int32_t>(frame_count - 1) : selected_frame_;
        if(display_idx >= 0)
        {
            panel_toolbar::separator();
            panel_toolbar::label(fmt::format("Frame {}", display_idx + 1).c_str());
        }
    }

    panel_toolbar::separator();
    const double visible_ms = view_duration_ns_ / 1'000'000.0;
    const std::string visible_text = visible_ms >= 1.0 ? fmt::format("{:.1f} ms visible", visible_ms)
                                                       : fmt::format("{:.0f} us visible", visible_ms * 1000.0);
    panel_toolbar::label(visible_text.c_str());

    panel_toolbar::align_right();
    draw_memory_row_filters();

    panel_toolbar::end_strip();
}

void profiler_timeline_panel::draw_view_switch()
{
    panel_toolbar::begin_segment();
    if(panel_toolbar::toggle("##timeline_view",
                             ICON_MDI_CHART_TIMELINE " Timeline",
                             view_ == view::timeline,
                             "Show when each scope ran on each thread."))
    {
        view_ = view::timeline;
    }
    if(panel_toolbar::toggle("##scopes_view",
                             ICON_MDI_TABLE " Scopes",
                             view_ == view::scopes,
                             "Show what each scope cost as a table, script types included."))
    {
        view_ = view::scopes;
    }
    panel_toolbar::end_segment();
}

/// The memory rows of the histogram, as filters: their own color when on, dimmed when off.
void profiler_timeline_panel::draw_memory_row_filters()
{
    static_assert(memory_rows.size() == memory_row_count, "Every memory row has its state in the panel.");
    for(size_t i = 0; i < memory_rows.size(); ++i)
    {
        const auto& row = memory_rows[i];
        if(panel_toolbar::filter_toggle(row.id, row.label, are_memory_rows_shown_[i], row.color, row.tooltip))
        {
            are_memory_rows_shown_[i] = !are_memory_rows_shown_[i];
        }
    }
}

/// The cap on captured frames, as a dropdown of the presets.
void profiler_timeline_panel::draw_history_dropdown(performance_profiler* profiler)
{
    static constexpr std::array<uint32_t, 6> history_presets{64, 128, 256, 512, 1024, 2000};
    const uint32_t current_cap = profiler->get_max_frame_history();
    const std::string text = fmt::format(ICON_MDI_HISTORY " {}", current_cap);
    if(!panel_toolbar::begin_dropdown("##history",
                                      text.c_str(),
                                      "Frames kept in the history. Fewer frames cost the histogram less."))
    {
        return;
    }
    ImGui::SeparatorText("History");
    for(const uint32_t preset : history_presets)
    {
        const std::string label = fmt::format("{} frames", preset);
        if(ImGui::Selectable(label.c_str(), preset == current_cap))
        {
            profiler->set_max_frame_history(preset);
            if(selected_frame_ >= 0)
            {
                const uint32_t count = profiler->get_frame_count();
                selected_frame_ = count == 0 ? -1 : std::min(selected_frame_, static_cast<int32_t>(count) - 1);
            }
            last_centered_frame_ = -2;
        }
    }
    panel_toolbar::end_dropdown();
}

// ============================================================================
// Frame selector histogram
// ============================================================================

auto profiler_timeline_panel::histogram_stack_height() const -> float
{
    const auto shown = std::count(are_memory_rows_shown_.begin(), are_memory_rows_shown_.end(), true);
    return frame_bar_height + static_cast<float>(shown) * memory_hist_row_height;
}

void profiler_timeline_panel::draw_profiler_bottom_sections(rtti::context& ctx)
{
    if(parent_ == nullptr)
    {
        return;
    }
    ImGui::PushID("profiler_bottom");
    if(panel_section::draw_header("##render_passes", ICON_MDI_CHIP, "Render Passes", false).is_open)
    {
        draw_gpu_submit_profiler_ui(bgfx::getStats(), &parent_->gpu_profiler_enabled());
    }
    profiler_draw_gpu_resources_section();
    if(ctx.has<settings>())
    {
        profiler_draw_eviction_section(ctx.get<settings>().graphics.eviction);
    }
    ImGui::PopID();
}

void profiler_timeline_panel::draw_live_histogram_stack(float bar_width)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float max_ms = std::max(frame_time_history_.get_max(), target_60fps_ms) * 1.1f;

    render_live_sample_row(dl, pos, bar_width, frame_time_history_, max_ms, 0, true, &frame_busy_ms_history_);
    const float frame_bottom = pos.y + frame_bar_height;
    render_histogram_guides(dl, pos, bar_width, frame_bottom, max_ms);
    dl->AddText(ImVec2(pos.x + 4, pos.y + 2),
                IM_COL32(180, 180, 200, 200),
                "Frame wall (ms): color busy, gray wait");

    ImVec2 row_top(pos.x, frame_bottom);
    for(size_t i = 0; i < memory_rows.size(); ++i)
    {
        if(!are_memory_rows_shown_[i])
        {
            continue;
        }
        const auto& row = memory_rows[i];
        const auto& history = memory_row_histories_[i];
        const float scale_max = get_row_scale(row, history.get_max());
        render_live_sample_row(dl, row_top, bar_width, history, scale_max, row.color, false);
        draw_memory_row_label(dl, row_top, row);
        render_memory_histogram_guides(dl, row_top, bar_width, scale_max);
        row_top.y += memory_hist_row_height;
    }

    ImGui::Dummy(ImVec2(bar_width, histogram_stack_height()));
}

void profiler_timeline_panel::draw_frame_selector_bar()
{
    auto* profiler = get_app_profiler();

    auto frame_start = profiler->get_frame_start_ns();
    auto frame_end = profiler->get_frame_end_ns();
    float frame_ms = 0.0f;
    if(frame_end > frame_start)
    {
        frame_ms = static_cast<float>(frame_end - frame_start) / 1'000'000.0f;
    }
    frame_time_history_.push_sample(frame_ms);

    const uint32_t frame_count = profiler->get_frame_count();
    float frame_busy_ms = frame_ms;
    if(frame_count > 0)
    {
        const frame_snapshot* latest = profiler->get_frame_snapshot(frame_count - 1);
        if(latest != nullptr)
        {
            frame_busy_ms = latest->frame_busy_ms;
        }
    }
    frame_busy_ms_history_.push_sample(frame_busy_ms);

    // Use captured snapshots whenever available (recording and paused) so bar count
    // matches History capacity. Live rolling samples are only for the empty pre-record state.
    if(frame_count == 0)
    {
        for(size_t i = 0; i < memory_rows.size(); ++i)
        {
            if(are_memory_rows_shown_[i] && memory_rows[i].read_now != nullptr)
            {
                memory_row_histories_[i].push_sample(static_cast<float>(memory_rows[i].read_now()));
            }
        }
        auto region = ImGui::GetContentRegionAvail();
        draw_live_histogram_stack(region.x);
        return;
    }

    auto region = ImGui::GetContentRegionAvail();
    float bar_width = region.x;
    if(bar_width < 10.0f)
    {
        return;
    }

    draw_frame_histogram(profiler, frame_count, bar_width);
}

void profiler_timeline_panel::draw_frame_histogram(performance_profiler* profiler,
                                                    uint32_t frame_count,
                                                    float bar_width)
{
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    ImVec2 canvas_pos = ImGui::GetCursorScreenPos();
    const float frame_bottom_y = canvas_pos.y + frame_bar_height;

    const histogram_view shown = get_histogram_view(frame_count);
    const float eff_range = shown.range;
    const float eff_start = shown.start;
    if(auto_follow_)
    {
        hist_start_ = eff_start;
    }

    float entry_w = bar_width / eff_range;

    const frame_range visible = get_shown_frames(frame_count);
    const auto first_vis = static_cast<int32_t>(visible.first);
    const auto last_vis = static_cast<int32_t>(visible.first + visible.count) - 1;

    draw_list->AddRectFilled(canvas_pos,
                             ImVec2(canvas_pos.x + bar_width, frame_bottom_y),
                             IM_COL32(30, 30, 30, 255));

    float max_frame_ms = target_60fps_ms;
    std::array<float, memory_row_count> largest_bytes{};
    for(int32_t i = first_vis; i <= last_vis; ++i)
    {
        const auto* snap = profiler->get_frame_snapshot(static_cast<uint32_t>(i));
        if(snap == nullptr)
        {
            continue;
        }
        max_frame_ms = std::max(max_frame_ms, snap->frame_wall_ms);
        for(size_t row = 0; row < memory_rows.size(); ++row)
        {
            largest_bytes[row] = std::max(largest_bytes[row], get_row_bytes(snap, memory_rows[row]));
        }
    }
    float scale_max = max_frame_ms * 1.1f;

    draw_list->AddText(ImVec2(canvas_pos.x + 4, canvas_pos.y + 2),
                       IM_COL32(180, 180, 200, 200),
                       "Frame wall (ms): color busy, gray wait");

    render_histogram_bars(draw_list, profiler, first_vis, last_vis,
                          canvas_pos, frame_bottom_y, bar_width, eff_start, entry_w, scale_max);
    render_histogram_guides(draw_list, canvas_pos, bar_width, frame_bottom_y, scale_max);

    ImVec2 row_top(canvas_pos.x, frame_bottom_y);
    for(size_t i = 0; i < memory_rows.size(); ++i)
    {
        if(!are_memory_rows_shown_[i])
        {
            continue;
        }
        const auto& row = memory_rows[i];
        const float row_scale = get_row_scale(row, largest_bytes[i]);
        draw_list->AddRectFilled(row_top,
                                 ImVec2(row_top.x + bar_width, row_top.y + memory_hist_row_height),
                                 IM_COL32(26, 26, 28, 255));
        render_memory_row(draw_list,
                          profiler,
                          first_vis,
                          last_vis,
                          row_top,
                          bar_width,
                          eff_start,
                          entry_w,
                          row_scale,
                          row);
        draw_memory_row_label(draw_list, row_top, row);
        render_memory_histogram_guides(draw_list, row_top, bar_width, row_scale);
        row_top.y += memory_hist_row_height;
    }

    const float stack_bottom_y = canvas_pos.y + histogram_stack_height();
    const float plot_top_y = canvas_pos.y + histogram_plot_top_pad;
    render_histogram_cursor(draw_list, plot_top_y, stack_bottom_y, bar_width,
                            static_cast<int32_t>(get_selected_frame(frame_count)), eff_start, entry_w, canvas_pos.x);

    ImGui::InvisibleButton("##frame_histogram", ImVec2(bar_width, this->histogram_stack_height()));

    handle_histogram_input(profiler, frame_count, canvas_pos, bar_width, eff_start, eff_range);
}

void profiler_timeline_panel::handle_histogram_input(performance_profiler* profiler,
                                                      uint32_t frame_count,
                                                      ImVec2 canvas_pos,
                                                      float bar_width,
                                                      float eff_start,
                                                      float eff_range)
{
    float entry_w = bar_width / eff_range;

    handle_histogram_zoom_pan(frame_count, canvas_pos, bar_width, eff_start, eff_range);

    bool hovered = ImGui::IsItemHovered();
    bool active = ImGui::IsItemActive();

    if(hovered || active)
    {
        float mouse_x = ImGui::GetMousePos().x - canvas_pos.x;
        int32_t hover_idx = static_cast<int32_t>(eff_start + mouse_x / entry_w);
        hover_idx = std::clamp(hover_idx, 0, static_cast<int32_t>(frame_count) - 1);

        if(hovered)
        {
            const auto* hsnap = profiler->get_frame_snapshot(static_cast<uint32_t>(hover_idx));
            if(hsnap && hsnap->frame_wall_ms > 0.0f)
            {
                const float hms = hsnap->frame_wall_ms;
                const auto to_ns = [](float ms) -> int64_t
                {
                    return std::llround(static_cast<double>(ms) * static_cast<double>(nanoseconds_per_millisecond));
                };
                const time_split split = make_time_split(to_ns(hms), to_ns(hsnap->frame_busy_ms));

                ImGui::SetNextWindowViewportToCurrent();
                ImGui::BeginTooltip();
                ImGui::Text("Frame %d / %u", hover_idx + 1, frame_count);
                ImGui::Text("Wall:  %s (%.0f FPS)", split.wall.c_str(), hms > 0.001f ? 1000.0f / hms : 0.0f);
                ImGui::Text("Busy:  %s (%.1f%%)", split.busy.c_str(), to_percent(split.busy_permille));
                if(split.has_idle)
                {
                    ImGui::Text("Wait:  %s (%.1f%%)", split.idle.c_str(), to_percent(split.idle_permille));
                }
                for(size_t row = 0; row < memory_rows.size(); ++row)
                {
                    if(are_memory_rows_shown_[row])
                    {
                        const std::string amount = format_bytes(hsnap->*memory_rows[row].frame_bytes, 1);
                        ImGui::Text("%s: %s", memory_rows[row].label, amount.c_str());
                    }
                }
                if(hsnap->gc_collections > 0)
                {
                    ImGui::Text("Garbage collections: %lld", static_cast<long long>(hsnap->gc_collections));
                }
                ImGui::EndTooltip();
            }
        }

        if(ImGui::IsMouseClicked(ImGuiMouseButton_Left) || is_dragging_cursor_)
        {
            selected_frame_ = hover_idx;
            auto_follow_ = false;
            last_centered_frame_ = -2;
            is_dragging_cursor_ = true;
        }
    }

    if(is_dragging_cursor_ && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
    {
        is_dragging_cursor_ = false;
    }

    if(ImGui::IsItemFocused())
    {
        if(ImGui::IsKeyPressed(ImGuiKey_LeftArrow) && selected_frame_ > 0)
        {
            selected_frame_--;
            auto_follow_ = false;
            last_centered_frame_ = -2;
        }
        if(ImGui::IsKeyPressed(ImGuiKey_RightArrow) &&
           selected_frame_ < static_cast<int32_t>(frame_count) - 1)
        {
            selected_frame_++;
            auto_follow_ = false;
            last_centered_frame_ = -2;
        }
    }
}

void profiler_timeline_panel::handle_histogram_zoom_pan(uint32_t frame_count,
                                                         ImVec2 canvas_pos,
                                                         float bar_width,
                                                         float eff_start,
                                                         float eff_range)
{
    if(!ImGui::IsItemHovered())
    {
        return;
    }

    float fc_f = static_cast<float>(frame_count);
    float mouse_x = ImGui::GetMousePos().x - canvas_pos.x;
    float mouse_frac = std::clamp(mouse_x / bar_width, 0.0f, 1.0f);

    float wheel = ImGui::GetIO().MouseWheel;
    if(wheel != 0.0f)
    {
        if(ImGui::GetIO().KeyCtrl)
        {
            float mouse_frame = eff_start + mouse_frac * eff_range;
            float new_range = eff_range * (1.0f - wheel * 0.15f);
            new_range = std::clamp(new_range, 10.0f, fc_f);

            hist_start_ = mouse_frame - mouse_frac * new_range;
            hist_start_ = std::clamp(hist_start_, 0.0f, std::max(0.0f, fc_f - new_range));
            hist_range_ = new_range;
        }
    }

    if(ImGui::IsMouseDragging(ImGuiMouseButton_Middle))
    {
        float frames_per_px = eff_range / bar_width;
        hist_start_ -= ImGui::GetIO().MouseDelta.x * frames_per_px;
        hist_start_ = std::clamp(hist_start_, 0.0f, std::max(0.0f, fc_f - eff_range));
    }
}

// ============================================================================
// Time ruler
// ============================================================================

void profiler_timeline_panel::draw_time_ruler(double view_start_ns,
                                               double reference_ns,
                                               double ns_per_pixel,
                                               float ruler_width,
                                               ImVec2 canvas_pos)
{
    ImDrawList* draw_list = ImGui::GetWindowDrawList();

    draw_list->AddRectFilled(canvas_pos,
                             ImVec2(canvas_pos.x + ruler_width, canvas_pos.y + ruler_height),
                             IM_COL32(40, 40, 40, 255));

    double view_end_ns = view_start_ns + static_cast<double>(ruler_width) * ns_per_pixel;
    double visible_ms = (view_end_ns - view_start_ns) / 1'000'000.0;
    double raw_interval = visible_ms / 10.0;

    static constexpr std::array nice_intervals = {
        0.001, 0.002, 0.005, 0.01, 0.02, 0.05,
        0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0, 20.0, 50.0, 100.0, 200.0, 500.0};

    double tick_ms = nice_intervals.back();
    for(double ni : nice_intervals)
    {
        if(ni >= raw_interval)
        {
            tick_ms = ni;
            break;
        }
    }

    double tick_ns = tick_ms * 1'000'000.0;

    double ref_offset = view_start_ns - reference_ns;
    double first_tick_offset = std::ceil(ref_offset / tick_ns) * tick_ns;

    for(double offset = first_tick_offset; ; offset += tick_ns)
    {
        double abs_ns = reference_ns + offset;
        if(abs_ns > view_end_ns)
        {
            break;
        }

        float x = canvas_pos.x + static_cast<float>((abs_ns - view_start_ns) / ns_per_pixel);
        if(x < canvas_pos.x)
        {
            continue;
        }

        draw_list->AddLineV(x, canvas_pos.y + ruler_height * 0.5f, canvas_pos.y + ruler_height,
                           IM_COL32(200, 200, 200, 180));

        double label_ms = offset / 1'000'000.0;
        std::string label;
        if(tick_ms >= 1.0)
        {
            label = fmt::format("{:.0f}ms", label_ms);
        }
        else if(tick_ms >= 0.01)
        {
            label = fmt::format("{:.2f}ms", label_ms);
        }
        else
        {
            label = fmt::format("{:.3f}ms", label_ms);
        }

        draw_list->AddText(ImVec2(x + 2.0f, canvas_pos.y + 2.0f),
                           IM_COL32(200, 200, 200, 220),
                           label.c_str());
    }
}

// ============================================================================
// Timeline (multi-frame, shared time axis)
// ============================================================================

void profiler_timeline_panel::draw_timeline()
{
    auto* profiler = get_app_profiler();
    uint32_t frame_count = profiler->get_frame_count();
    validate_timeline_scope_selection(frame_count);
    draw_selected_scope();
    if(profiler->get_recording_state() == recording_state::recording)
    {
        ImGui::TextDisabled("Recording...");
        return;
    }
    if(frame_count == 0)
    {
        ImGui::TextDisabled("No frame data to display");
        return;
    }

    const auto frame_idx = static_cast<int32_t>(get_selected_frame(frame_count));
    const frame_snapshot* selected_snap = profiler->get_frame_snapshot(static_cast<uint32_t>(frame_idx));
    if(!selected_snap || selected_snap->frame_end_ns <= selected_snap->frame_start_ns)
    {
        ImGui::TextDisabled("No valid frame data");
        return;
    }

    double sel_start = static_cast<double>(selected_snap->frame_start_ns);
    double sel_end = static_cast<double>(selected_snap->frame_end_ns);
    const double sel_duration_ns = sel_end - sel_start;
    const bool selection_changed = (frame_idx != last_centered_frame_);

    // -- View positioning ------------------------------------------------
    if(selection_changed)
    {
        // Grow the visible window to fit a longer frame; do not shrink for short ones
        // (preserves manual zoom-out and avoids fighting zoom-in every redraw).
        constexpr double frame_fit_padding = 1.1;
        if(sel_duration_ns > view_duration_ns_)
        {
            view_duration_ns_ = std::clamp(sel_duration_ns * frame_fit_padding,
                                           min_view_duration_ns,
                                           max_view_duration_ns);
        }
        last_centered_frame_ = frame_idx;
    }
    if(auto_follow_)
    {
        view_start_ns_ = sel_end - view_duration_ns_ * 0.85;
    }
    else if(selection_changed)
    {
        const double center = (sel_start + sel_end) / 2.0;
        view_start_ns_ = center - view_duration_ns_ / 2.0;
    }

    // -- Gather visible frames -------------------------------------------
    std::vector<const frame_snapshot*> visible_frames;
    gather_visible_frames(profiler, frame_count, selected_snap, visible_frames);
    std::vector<uint32_t> visible_hist_indices;
    visible_hist_indices.reserve(visible_frames.size());
    for(const frame_snapshot* f : visible_frames)
    {
        visible_hist_indices.push_back(hist_index_of(profiler, f));
    }

    // -- Collect unique threads across visible frames --------------------
    std::vector<thread_entry> threads;
    collect_unique_threads(visible_frames, threads);

    if(threads.empty())
    {
        ImGui::TextDisabled("No thread data");
        return;
    }

    // Threads sharing a name collapse into one row, so a worker pool does not push
    // everything under it off screen. Collected before layout because the label column
    // sizes itself to them.
    std::vector<thread_group> groups;
    group_threads_by_name(threads, groups);

    // -- Layout ----------------------------------------------------------
    auto region = ImGui::GetContentRegionAvail();

    // Size the label column to the widest label rather than hoping a fixed width fits:
    // a pool label carries an arrow and a member count on top of the thread name, and
    // "Physics Thread (15)" does not fit in the old 120px.
    float widest_label = 0.0f;
    for(const auto& group : groups)
    {
        // Always measured with the expanded arrow so the column does not jump width
        // when a group is toggled.
        const std::string label = group.members.size() > 1
                                      ? fmt::format("v {} ({})", group.name, group.members.size())
                                      : threads[group.members.front()].name;
        widest_label = std::max(widest_label, ImGui::CalcTextSize(label.c_str()).x);
    }

    const float header_padding = ImGui::GetStyle().FramePadding.x * 2.0f + ImGui::GetStyle().ItemSpacing.x + 6.0f;
    // Upper bound keeps one long thread name from eating the timeline; the max() around
    // it keeps the clamp well-formed in a very narrow panel.
    const float header_width_max = std::max(lane_header_min_width, region.x * 0.35f);
    const float header_width =
        std::clamp(widest_label + header_padding, lane_header_min_width, header_width_max);

    float lane_content_width = region.x - header_width;
    if(lane_content_width < 10.0f)
    {
        return;
    }

    double ns_per_pixel = view_duration_ns_ / static_cast<double>(lane_content_width);
    double view_end_ns = view_start_ns_ + view_duration_ns_;

    // Depth is derived from timestamps and is not cheap; compute it once per thread and
    // reuse it for both the height pass and the draw pass. Scopes held side by side across an
    // await overlap in time without lying deeper, so the bars' own depth bounds it.
    std::vector<float> lane_heights(threads.size(), 0.0f);
    for(size_t i = 0; i < threads.size(); ++i)
    {
        const uint16_t layout_depth =
            max_nesting_depth_for_thread_in_view(visible_frames, threads[i].index, view_start_ns_, view_end_ns);
        lane_heights[i] = lane_height_for_depth(std::min(layout_depth, threads[i].max_depth));
    }

    // A group's summary strip is a single row; individual lanes keep their own depth.
    const float merged_lane_height = lane_height_for_depth(0);

    // -- Compute total height (must match layout below + spacing between lanes) --
    float total_height = ruler_height;
    size_t drawn_rows = 0;
    for(const auto& group : groups)
    {
        if(group.members.size() > 1)
        {
            total_height += merged_lane_height;
            ++drawn_rows;

            if(is_group_expanded(group.name))
            {
                for(const size_t member : group.members)
                {
                    total_height += lane_heights[member];
                    ++drawn_rows;
                }
            }
        }
        else
        {
            total_height += lane_heights[group.members.front()];
            ++drawn_rows;
        }
    }
    if(drawn_rows > 1)
    {
        total_height += thread_lane_spacing * static_cast<float>(drawn_rows - 1);
    }

    float timeline_height = std::min(region.y * 0.65f,
                                     std::max(total_height + 10.0f, 100.0f));

    // -- Begin scrollable child ------------------------------------------
    // The ruler, the lanes and the height above are laid out against the child's own edges. A
    // bordered child takes the window padding as soon as the theme gives children a border size,
    // which would shift the ruler off the lanes, so the padding is ruled out here.
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::BeginChild("##timeline_scroll", ImVec2(0, timeline_height), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeY,
                      ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();

    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    ImVec2 base_pos = ImGui::GetCursorScreenPos();

    // Time ruler
    draw_time_ruler(view_start_ns_, sel_start, ns_per_pixel,
                    lane_content_width,
                    ImVec2(base_pos.x + header_width, base_pos.y));
    ImGui::Dummy(ImVec2(0, ruler_height));
    // Only the labels move: the lanes are placed by an absolute offset.
    ImGui::Indent(lane_header_inset);

    // -- Thread lanes ----------------------------------------------------
    size_t row_index = 0;
    const auto begin_row = [&](float lane_height) -> lane_context
    {
        ImGui::SameLine(header_width);
        ImVec2 canvas_pos = ImGui::GetCursorScreenPos();
        draw_list->AddRectFilled(canvas_pos,
                                 ImVec2(canvas_pos.x + lane_content_width, canvas_pos.y + lane_height),
                                 IM_COL32(30, 30, 30, 255));
        return lane_context{canvas_pos, lane_content_width, lane_height,
                            view_start_ns_, view_end_ns, ns_per_pixel};
    };
    const auto end_row = [&](float lane_height)
    {
        ImGui::Dummy(ImVec2(0, lane_height));
        ++row_index;
        if(row_index < drawn_rows)
        {
            ImGui::Dummy(ImVec2(0, thread_lane_spacing));
        }
    };

    for(const auto& group : groups)
    {
        const bool is_pool = group.members.size() > 1;

        if(!is_pool)
        {
            const auto& thread = threads[group.members.front()];
            const float lane_height = lane_heights[group.members.front()];

            ImGui::Text("%s", thread.name.c_str());

            const lane_context lc = begin_row(lane_height);
            draw_list->PushClipRect(lc.canvas_pos,
                                    ImVec2(lc.canvas_pos.x + lane_content_width, lc.canvas_pos.y + lane_height),
                                    true);
            draw_lane_events(lc, visible_frames, visible_hist_indices, selected_snap,
                             thread.index, thread.name);
            draw_lane_frame_boundaries(lc, visible_frames, selected_snap);
            draw_list->PopClipRect();

            end_row(lane_height);
            continue;
        }

        // Group header row: clicking anywhere in the label column toggles it, and the
        // lane beside it always shows the combined activity so a collapsed pool still
        // reads at a glance.
        const bool expanded = is_group_expanded(group.name);
        ImGui::PushID(group.name.c_str());
        
        const std::string header = fmt::format("{} {} ({})", expanded ? ICON_MDI_CHEVRON_DOWN : ICON_MDI_CHEVRON_RIGHT, group.name, group.members.size());
        if(ImGui::Selectable(header.c_str(), false, ImGuiSelectableFlags_None,
                             ImVec2(header_width - 4.0f - lane_header_inset, 0.0f)))
        {
            toggle_group_expanded(group.name);
        }
        ImGui::PopID();
        if(ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("%zu threads named \"%s\".\nClick to %s.\nThe strip shows how many were busy.",
                              group.members.size(),
                              group.name.c_str(),
                              expanded ? "collapse" : "expand");
        }

        const lane_context group_lc = begin_row(merged_lane_height);
        draw_list->PushClipRect(group_lc.canvas_pos,
                                ImVec2(group_lc.canvas_pos.x + lane_content_width,
                                       group_lc.canvas_pos.y + merged_lane_height),
                                true);
        draw_merged_lane(group_lc, visible_frames, threads, group);
        draw_lane_frame_boundaries(group_lc, visible_frames, selected_snap);
        draw_list->PopClipRect();
        end_row(merged_lane_height);

        if(!expanded)
        {
            continue;
        }

        for(size_t mi = 0; mi < group.members.size(); ++mi)
        {
            const auto& thread = threads[group.members[mi]];
            const float lane_height = lane_heights[group.members[mi]];

            // Every thread in a pool carries the same name, so the ordinal is the only
            // thing that tells them apart.
            ImGui::TextDisabled("  %zu", mi);

            const lane_context lc = begin_row(lane_height);
            draw_list->PushClipRect(lc.canvas_pos,
                                    ImVec2(lc.canvas_pos.x + lane_content_width, lc.canvas_pos.y + lane_height),
                                    true);
            draw_lane_events(lc, visible_frames, visible_hist_indices, selected_snap,
                             thread.index, thread.name);
            draw_lane_frame_boundaries(lc, visible_frames, selected_snap);
            draw_list->PopClipRect();

            end_row(lane_height);
        }
    }

    // Input while timeline child is active (correct scroll + zoom coordinates)
    ImGuiIO& io = ImGui::GetIO();
    if(ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup))
    {
        if(ImGui::IsMouseDragging(ImGuiMouseButton_Middle))
        {
            ImGui::SetScrollY(ImGui::GetScrollY() - io.MouseDelta.y);
            if(lane_content_width > 0)
            {
                const double ns_per_px = view_duration_ns_ / static_cast<double>(lane_content_width);
                view_start_ns_ -= static_cast<double>(io.MouseDelta.x) * ns_per_px;
            }
        }

        const float wheel = io.MouseWheel;
        if(wheel != 0.0f)
        {
            if(io.KeyCtrl)
            {
                const ImGuiWindow* win = ImGui::GetCurrentWindowRead();
                const double graph_left_d =
                    win != nullptr
                        ? static_cast<double>(win->InnerRect.Min.x + header_width)
                        : static_cast<double>(io.MousePos.x);
                double mouse_x = static_cast<double>(io.MousePos.x) - graph_left_d;
                mouse_x = std::clamp(mouse_x, 0.0, static_cast<double>(lane_content_width));
                const double mouse_frac = mouse_x / static_cast<double>(lane_content_width);
                const double mouse_time = view_start_ns_ + mouse_frac * view_duration_ns_;

                view_duration_ns_ *= (1.0 - static_cast<double>(wheel) * 0.15);
                view_duration_ns_ =
                    std::clamp(view_duration_ns_, min_view_duration_ns, max_view_duration_ns);
                view_start_ns_ = mouse_time - mouse_frac * view_duration_ns_;
            }
            else
            {
                ImGui::SetScrollY(ImGui::GetScrollY() - wheel * timeline_wheel_scroll_px);
            }
        }
    }

    ImGui::Unindent(lane_header_inset);
    ImGui::EndChild();

    if(ImGui::IsItemHovered())
    {
        if(ImGui::IsKeyPressed(ImGuiKey_Escape) && has_timeline_scope_selection_)
        {
            has_timeline_scope_selection_ = false;
            selected_scope_label_.clear();
        }
    }
}

// ============================================================================
// Timeline helpers
// ============================================================================

void profiler_timeline_panel::gather_visible_frames(performance_profiler* profiler,
                                                     uint32_t frame_count,
                                                     const frame_snapshot* selected_snap,
                                                     std::vector<const frame_snapshot*>& out)
{
    double view_end_ns = view_start_ns_ + view_duration_ns_;
    out.reserve(32);

    for(uint32_t i = 0; i < frame_count; ++i)
    {
        const auto* snap = profiler->get_frame_snapshot(i);
        if(!snap || snap->frame_end_ns <= snap->frame_start_ns)
        {
            continue;
        }
        double snap_start = static_cast<double>(snap->frame_start_ns);
        double snap_end = static_cast<double>(snap->frame_end_ns);
        if(snap_end >= view_start_ns_ && snap_start <= view_end_ns)
        {
            out.push_back(snap);
        }
    }

    if(out.empty())
    {
        out.push_back(selected_snap);
    }
}

void profiler_timeline_panel::collect_unique_threads(
    const std::vector<const frame_snapshot*>& frames,
    std::vector<thread_entry>& out)
{
    for(const auto* frame : frames)
    {
        for(const auto& ts : frame->threads)
        {
            uint16_t local_max = 0;
            for(const auto& ev : ts.events)
            {
                if(ev.end_ns > ev.start_ns)
                {
                    local_max = std::max(local_max, ev.depth);
                }
            }

            auto it = std::find_if(out.begin(), out.end(),
                [&](const thread_entry& e) -> bool { return e.index == ts.thread_index; });

            if(it != out.end())
            {
                it->max_depth = std::max(it->max_depth, local_max);
            }
            else
            {
                out.push_back({ts.name, ts.thread_index, local_max});
            }
        }
    }
}

void profiler_timeline_panel::group_threads_by_name(const std::vector<thread_entry>& threads,
                                                    std::vector<thread_group>& out)
{
    out.reserve(threads.size());

    for(size_t i = 0; i < threads.size(); ++i)
    {
        auto it = std::find_if(out.begin(),
                               out.end(),
                               [&](const thread_group& g) -> bool
                               {
                                   return g.name == threads[i].name;
                               });

        if(it != out.end())
        {
            it->members.push_back(i);
        }
        else
        {
            out.push_back(thread_group{threads[i].name, {i}});
        }
    }
}

void profiler_timeline_panel::draw_merged_lane(const lane_context& lc,
                                               const std::vector<const frame_snapshot*>& visible_frames,
                                               const std::vector<thread_entry>& threads,
                                               const thread_group& group)
{
    const int columns = std::max(1, static_cast<int>(lc.lane_content_width));
    merged_lane_occupancy_.assign(static_cast<size_t>(columns), 0);

    for(const frame_snapshot* frame : visible_frames)
    {
        if(frame == nullptr)
        {
            continue;
        }

        for(const auto& ts : frame->threads)
        {
            const bool in_group = std::any_of(group.members.begin(),
                                              group.members.end(),
                                              [&](size_t m) -> bool
                                              {
                                                  return threads[m].index == ts.thread_index;
                                              });
            if(!in_group)
            {
                continue;
            }

            for(const auto& ev : ts.events)
            {
                // Top level only: a nested scope describes time the thread was already
                // counted as busy for, and would push the column over the thread count.
                if(ev.depth != 0 || ev.end_ns <= ev.start_ns)
                {
                    continue;
                }

                // Clamped as doubles before narrowing: a visible frame can still hold
                // events far outside the view, and converting an out-of-range double to
                // int is undefined rather than merely wrong.
                const double max_column = static_cast<double>(columns);
                const double x0 =
                    std::clamp((static_cast<double>(ev.start_ns) - lc.view_start_ns) / lc.ns_per_pixel,
                               -1.0,
                               max_column + 1.0);
                const double x1 =
                    std::clamp((static_cast<double>(ev.end_ns) - lc.view_start_ns) / lc.ns_per_pixel,
                               -1.0,
                               max_column + 1.0);

                const int first = std::clamp(static_cast<int>(std::floor(x0)), 0, columns);
                const int last = std::clamp(static_cast<int>(std::ceil(x1)), 0, columns);

                for(int c = first; c < last; ++c)
                {
                    ++merged_lane_occupancy_[static_cast<size_t>(c)];
                }
            }
        }
    }

    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    const auto member_count = static_cast<float>(group.members.size());

    // Runs of equal occupancy become one rect; a busy pool is otherwise a thousand
    // one-pixel draws per frame.
    int run_start = 0;
    while(run_start < columns)
    {
        const uint16_t busy = merged_lane_occupancy_[static_cast<size_t>(run_start)];
        int run_end = run_start + 1;
        while(run_end < columns && merged_lane_occupancy_[static_cast<size_t>(run_end)] == busy)
        {
            ++run_end;
        }

        if(busy > 0)
        {
            const float frac = std::min(1.0f, static_cast<float>(busy) / member_count);
            const float height = std::max(2.0f, lc.lane_height * frac);
            const auto alpha = static_cast<int>(110.0f + 130.0f * frac);

            draw_list->AddRectFilled(
                ImVec2(lc.canvas_pos.x + static_cast<float>(run_start), lc.canvas_pos.y + lc.lane_height - height),
                ImVec2(lc.canvas_pos.x + static_cast<float>(run_end), lc.canvas_pos.y + lc.lane_height),
                IM_COL32(90, 170, 110, alpha));
        }

        run_start = run_end;
    }
}

void profiler_timeline_panel::draw_lane_events(
    const lane_context& lc,
    const std::vector<const frame_snapshot*>& visible_frames,
    const std::vector<uint32_t>& visible_hist_indices,
    const frame_snapshot* selected_snap,
    uint16_t thread_index,
    const std::string& thread_name)
{
    for(size_t fi = 0; fi < visible_frames.size(); ++fi)
    {
        const frame_snapshot* frame = visible_frames[fi];
        const uint32_t hidx =
            fi < visible_hist_indices.size() ? visible_hist_indices[fi] : UINT32_MAX;
        const bool is_reference_frame = (frame == selected_snap);

        for(const auto& ts : frame->threads)
        {
            if(ts.thread_index != thread_index)
            {
                continue;
            }

            for(uint32_t event_idx = 0; event_idx < ts.events.size(); ++event_idx)
            {
                const profile_event& ev = ts.events[event_idx];
                if(ev.end_ns > ev.start_ns)
                {
                    timeline_render_event_block(lc, ev, is_reference_frame, thread_name, this, hidx,
                                                thread_index, event_idx);
                }
            }
        }
    }
}

void profiler_timeline_panel::draw_lane_frame_boundaries(
    const lane_context& lc,
    const std::vector<const frame_snapshot*>& visible_frames,
    const frame_snapshot* selected_snap)
{
    ImDrawList* draw_list = ImGui::GetWindowDrawList();

    for(const auto* frame : visible_frames)
    {
        double boundary = static_cast<double>(frame->frame_end_ns);
        float bx = lc.canvas_pos.x + static_cast<float>(
            (boundary - lc.view_start_ns) / lc.ns_per_pixel);

        if(bx > lc.canvas_pos.x && bx < lc.canvas_pos.x + lc.lane_content_width)
        {
            ImU32 line_col = (frame == selected_snap)
                ? IM_COL32(255, 200, 50, 100)
                : IM_COL32(255, 255, 255, 40);
            draw_list->AddLineV(bx, lc.canvas_pos.y, lc.canvas_pos.y + lc.lane_height,
                               line_col);
        }
    }
}

} // namespace unravel
