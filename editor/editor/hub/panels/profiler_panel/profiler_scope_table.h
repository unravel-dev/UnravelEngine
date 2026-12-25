#pragma once
#include <editor/imgui/integration/imgui.h>

#include <engine/profiler/profile_summary.h>
#include <engine/profiler/profiler.h>

#include <cstdint>
#include <vector>

namespace unravel
{

/// Captured frames that follow each other, by their index in the profiler's history.
struct frame_range
{
    uint32_t first{};
    uint32_t count{};
};

/// The profiler's table of what each scope cost: over the frames the histogram shows, or in the selected one. It
/// adds frames up only while it is drawn, and never many in one draw, which a running capture would show.
class profiler_scope_table
{
public:
    /// Draws the table. While the profiler records it shows the newest frames, a few times a second.
    void draw(const performance_profiler& profiler, const frame_range& shown, uint32_t selected_frame);

private:
    /// Which captured frames: how many, and when the first begins and the last ends.
    struct frames_id
    {
        uint32_t count{};
        int64_t start_ns{};
        int64_t end_ns{};

        auto operator==(const frames_id& other) const -> bool
        {
            return count == other.count && start_ns == other.start_ns && end_ns == other.end_ns;
        }
    };

    static auto identify(const performance_profiler& profiler, const frame_range& frames) -> frames_id;

    /// Adds the newest frame of a running capture. The sum is shown, and a new one started, twice a second.
    void add_newest_frame(const performance_profiler& profiler);
    /// Adds the next few of @p frames, and shows the sum once it holds them all.
    void add_frames(const performance_profiler& profiler, const frame_range& frames);
    void show_added_frames();

    void draw_strip(bool is_recording, uint32_t selected_frame);
    void draw_frame_choice(uint32_t selected_frame);
    void draw_totals() const;
    void draw_search();

    void draw_table();
    void draw_rows() const;
    void update_rows();
    void sort_rows(const ImGuiTableSortSpecs& specs);

    bool is_one_frame_{};
    ImGuiTextFilter filter_;

    frames_summary summary_;
    /// The scopes the filter keeps, as indices into the summary, in the order shown.
    std::vector<uint32_t> rows_;
    bool are_rows_stale_{true};

    /// The frames being added up for the next summary. Of a running capture: the newest one added.
    frames_adder adder_;
    frames_id adding_;
    uint32_t added_{};
    bool is_live_{};
    /// When the sum of a running capture is next shown, in ImGui's time.
    double next_live_update_{};
};

} // namespace unravel
