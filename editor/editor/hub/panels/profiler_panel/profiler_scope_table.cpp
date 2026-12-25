#include "profiler_scope_table.h"

#include "../panel_hint.h"
#include "../panel_toolbar.h"
#include "profiler_statistics_utils.h"

#include <editor/format/format_bytes.h>
#include <editor/imgui/integration/fonts/icons/icons_material_design_icons.h>
#include <editor/imgui/screen_card.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace unravel
{

namespace
{
/// How long a running capture adds frames up before it shows them.
constexpr double SCOPE_TABLE_LIVE_SECONDS = 0.5;
/// The most frames one draw adds up.
constexpr uint32_t SCOPE_TABLE_FRAMES_PER_DRAW = 16;

/// The share of the panel's height left the table takes at first.
constexpr float SCOPE_TABLE_HEIGHT_SHARE = 0.65f;
// Sizes in font units.
constexpr float SCOPE_TABLE_MIN_HEIGHT = 12.0f;
constexpr float SCOPE_TABLE_SEARCH_MIN_WIDTH = 6.0f;
constexpr float SCOPE_TABLE_SEARCH_WIDTH = 16.0f;
constexpr float SCOPE_TABLE_THREAD_WIDTH = 9.0f;
constexpr float SCOPE_TABLE_NUMBER_WIDTH = 6.0f;

enum class scope_column : uint8_t
{
    name,
    thread,
    time,
    self,
    calls,
    longest,
    allocated,
    count
};

auto format_scope_time(double nanoseconds) -> std::string
{
    return fmt::format("{:.3f} ms", nanoseconds / 1'000'000.0);
}

auto format_scope_calls(double calls) -> std::string
{
    return calls == std::floor(calls) ? fmt::format("{:.0f}", calls) : fmt::format("{:.1f}", calls);
}

auto compare_scopes(const scope_summary& lhs, const scope_summary& rhs, scope_column column) -> int
{
    const auto compare = [](const auto& left, const auto& right)
    {
        return left < right ? -1 : right < left ? 1 : 0;
    };
    switch(column)
    {
        case scope_column::name:
            return compare(lhs.name, rhs.name);
        case scope_column::thread:
            return compare(lhs.thread, rhs.thread);
        case scope_column::self:
            return compare(lhs.self_ns, rhs.self_ns);
        case scope_column::calls:
            return compare(lhs.calls, rhs.calls);
        case scope_column::longest:
            return compare(lhs.max_ns, rhs.max_ns);
        case scope_column::allocated:
            return compare(lhs.allocated_bytes, rhs.allocated_bytes);
        case scope_column::time:
        default:
            return compare(lhs.total_ns, rhs.total_ns);
    }
}

void draw_scope_number(const std::string& text)
{
    ImGui::TableNextColumn();
    profiler_statistics_utils::draw_number_cell(text, ImGui::GetStyleColorVec4(ImGuiCol_Text));
}

void setup_scope_columns()
{
    // A first click on a measure puts the largest first.
    constexpr ImGuiTableColumnFlags number =
        ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending;
    const float number_width = screen_card::to_pixels(SCOPE_TABLE_NUMBER_WIDTH);
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Scope", ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_NoHide);
    ImGui::TableSetupColumn("Thread",
                            ImGuiTableColumnFlags_WidthFixed,
                            screen_card::to_pixels(SCOPE_TABLE_THREAD_WIDTH));
    ImGui::TableSetupColumn("Time", number | ImGuiTableColumnFlags_DefaultSort, number_width);
    ImGui::TableSetupColumn("Self", number, number_width);
    ImGui::TableSetupColumn("Calls", number, number_width);
    ImGui::TableSetupColumn("Max", number, number_width);
    ImGui::TableSetupColumn("Allocated", number, number_width);
}

/// The header row, with what each column means on hover.
void draw_scope_headers()
{
    static constexpr std::array<const char*, size_t(scope_column::count)> tooltips{
        "What was measured. Scripts have a scope for each type, such as Script/Update/Enemy.",
        "The thread that ran it. Threads of one name share a row.",
        "Time inside the scope, per frame.",
        "Time inside the scope and outside the scopes it holds, per frame.",
        "How often it ran, per frame.",
        "Its longest call.",
        "Managed memory allocated inside the scope, per frame. Only the scopes of scripts measure it."};
    ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
    for(int column = 0; column < int(scope_column::count); ++column)
    {
        if(!ImGui::TableSetColumnIndex(column))
        {
            continue;
        }
        ImGui::PushID(column);
        ImGui::TableHeader(ImGui::TableGetColumnName(column));
        ImGui::SetItemTooltipEx("%s", tooltips[size_t(column)]);
        ImGui::PopID();
    }
}

} // namespace

void profiler_scope_table::draw(const performance_profiler& profiler, const frame_range& shown, uint32_t selected_frame)
{
    const bool is_recording = profiler.get_recording_state() == recording_state::recording;
    if(is_recording)
    {
        add_newest_frame(profiler);
    }
    else
    {
        add_frames(profiler, is_one_frame_ ? frame_range{selected_frame, 1} : shown);
    }

    const float height = std::max(ImGui::GetContentRegionAvail().y * SCOPE_TABLE_HEIGHT_SHARE,
                                  screen_card::to_pixels(SCOPE_TABLE_MIN_HEIGHT));
    if(ImGui::BeginChild("##scope_table", ImVec2(0.0f, height), ImGuiChildFlags_ResizeY))
    {
        draw_strip(is_recording, selected_frame);
        draw_table();
    }
    ImGui::EndChild();
}

auto profiler_scope_table::identify(const performance_profiler& profiler, const frame_range& frames) -> frames_id
{
    const auto* first = profiler.get_frame_snapshot(frames.first);
    const auto* last = frames.count > 0 ? profiler.get_frame_snapshot(frames.first + frames.count - 1) : nullptr;
    if(first == nullptr || last == nullptr)
    {
        return {};
    }
    return {frames.count, first->frame_start_ns, last->frame_end_ns};
}

void profiler_scope_table::add_newest_frame(const performance_profiler& profiler)
{
    if(!is_live_)
    {
        // The first frame is shown at once.
        is_live_ = true;
        adder_ = {};
        adding_ = {};
        next_live_update_ = 0.0;
    }
    const uint32_t frame_count = profiler.get_frame_count();
    const frame_range newest{frame_count - std::min(frame_count, 1u), 1};
    const frames_id id = identify(profiler, newest);
    if(id.count > 0 && !(id == adding_))
    {
        adding_ = id;
        adder_.add(*profiler.get_frame_snapshot(newest.first));
    }
    if(ImGui::GetTime() >= next_live_update_)
    {
        next_live_update_ = ImGui::GetTime() + SCOPE_TABLE_LIVE_SECONDS;
        show_added_frames();
    }
}

void profiler_scope_table::add_frames(const performance_profiler& profiler, const frame_range& frames)
{
    const frames_id id = identify(profiler, frames);
    if(!is_live_ && id == adding_ && added_ == id.count)
    {
        return;
    }
    if(is_live_ || !(id == adding_))
    {
        is_live_ = false;
        adder_ = {};
        adding_ = id;
        added_ = 0;
    }
    const uint32_t end = std::min(id.count, added_ + SCOPE_TABLE_FRAMES_PER_DRAW);
    for(; added_ < end; ++added_)
    {
        adder_.add(*profiler.get_frame_snapshot(frames.first + added_));
    }
    if(added_ == id.count)
    {
        show_added_frames();
    }
}

void profiler_scope_table::show_added_frames()
{
    summary_ = adder_.take();
    are_rows_stale_ = true;
}

void profiler_scope_table::draw_strip(bool is_recording, uint32_t selected_frame)
{
    if(!panel_toolbar::begin_strip("##scope_table_strip"))
    {
        panel_toolbar::end_strip();
        return;
    }
    if(is_recording)
    {
        panel_toolbar::label(fmt::format("Newest {} frames, per frame", summary_.frame_count).c_str());
    }
    else
    {
        draw_frame_choice(selected_frame);
    }
    if(summary_.frame_count > 0)
    {
        draw_totals();
    }
    panel_toolbar::align_right();
    draw_search();
    panel_toolbar::end_strip();
}

void profiler_scope_table::draw_frame_choice(uint32_t selected_frame)
{
    panel_toolbar::begin_segment();
    if(panel_toolbar::toggle("##frames_shown",
                             "Frames Shown",
                             !is_one_frame_,
                             "Average over the frames the histogram shows. Ctrl + wheel over the histogram "
                             "changes how many it shows."))
    {
        is_one_frame_ = false;
    }
    if(panel_toolbar::toggle("##selected_frame",
                             "Selected Frame",
                             is_one_frame_,
                             "Show the frame selected in the histogram alone."))
    {
        is_one_frame_ = true;
    }
    panel_toolbar::end_segment();
    panel_toolbar::label(is_one_frame_ ? fmt::format("Frame {}", selected_frame + 1).c_str()
                                       : fmt::format("{} frames, per frame", summary_.frame_count).c_str());
}

void profiler_scope_table::draw_totals() const
{
    const std::string allocated = format_bytes(summary_.script_allocated_bytes / int64_t(summary_.frame_count), 1);
    panel_toolbar::separator();
    panel_toolbar::label(fmt::format("Scripts allocated {}", allocated).c_str());
    panel_toolbar::separator();
    panel_toolbar::label(fmt::format("Garbage collections: {}", summary_.gc_collections).c_str());
}

void profiler_scope_table::draw_search()
{
    const std::string searched = filter_.InputBuf;
    panel_toolbar::search_field(filter_,
                                ICON_MDI_MAGNIFY " Filter scopes...",
                                "Show the scopes whose name or thread holds this text.",
                                screen_card::to_pixels(SCOPE_TABLE_SEARCH_MIN_WIDTH),
                                screen_card::to_pixels(SCOPE_TABLE_SEARCH_WIDTH));
    are_rows_stale_ |= searched != filter_.InputBuf;
}

void profiler_scope_table::draw_table()
{
    if(summary_.scopes.empty())
    {
        panel_hint::draw_centered("No scopes", "Record some frames to see what their scopes cost.");
        return;
    }
    const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                                  ImGuiTableFlags_BordersOuterH | ImGuiTableFlags_Resizable |
                                  ImGuiTableFlags_Sortable | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Hideable;
    if(!ImGui::BeginTable("##scopes", int(scope_column::count), flags))
    {
        return;
    }
    setup_scope_columns();
    draw_scope_headers();
    update_rows();
    draw_rows();
    ImGui::EndTable();
}

void profiler_scope_table::draw_rows() const
{
    const double frame_share = 1.0 / double(summary_.frame_count);
    ImGuiListClipper clipper;
    clipper.Begin(int(rows_.size()));
    while(clipper.Step())
    {
        for(int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
        {
            const auto& scope = summary_.scopes[rows_[size_t(row)]];
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(scope.name.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(scope.thread.c_str());
            draw_scope_number(format_scope_time(double(scope.total_ns) * frame_share));
            draw_scope_number(format_scope_time(double(scope.self_ns) * frame_share));
            draw_scope_number(format_scope_calls(double(scope.calls) * frame_share));
            draw_scope_number(format_scope_time(double(scope.max_ns)));
            draw_scope_number(scope.allocated_bytes > 0
                                 ? format_bytes(uint64_t(double(scope.allocated_bytes) * frame_share), 1)
                                 : std::string());
        }
    }
}

void profiler_scope_table::update_rows()
{
    auto* specs = ImGui::TableGetSortSpecs();
    if(!are_rows_stale_ && !specs->SpecsDirty)
    {
        return;
    }
    are_rows_stale_ = false;
    specs->SpecsDirty = false;

    rows_.clear();
    for(uint32_t i = 0; i < uint32_t(summary_.scopes.size()); ++i)
    {
        const auto& scope = summary_.scopes[i];
        if(filter_.PassFilter(scope.name.c_str()) || filter_.PassFilter(scope.thread.c_str()))
        {
            rows_.push_back(i);
        }
    }
    sort_rows(*specs);
}

void profiler_scope_table::sort_rows(const ImGuiTableSortSpecs& specs)
{
    if(specs.SpecsCount == 0)
    {
        return;
    }
    const auto column = scope_column(specs.Specs[0].ColumnIndex);
    const bool is_ascending = specs.Specs[0].SortDirection == ImGuiSortDirection_Ascending;
    std::stable_sort(rows_.begin(),
                     rows_.end(),
                     [&](uint32_t lhs, uint32_t rhs)
                     {
                         const int order = compare_scopes(summary_.scopes[lhs], summary_.scopes[rhs], column);
                         return is_ascending ? order < 0 : order > 0;
                     });
}

} // namespace unravel
