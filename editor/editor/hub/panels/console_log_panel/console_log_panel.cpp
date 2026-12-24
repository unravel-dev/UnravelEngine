#include "console_log_panel.h"
#include "../panel_hint.h"
#include "../panel_toolbar.h"
#include "../panels_defs.h"

#include <deploy/android.h>
#include <editor/editing/editor_actions.h>
#include <editor/format/format_timestamp.h>
#include <editor/shortcuts.h>
#include <editor/imgui/integration/imgui_context_menu_style.h>
#include <editor/system/project_manager.h>
#include <editor/imgui/integration/imgui_notify.h>
#include <editor/imgui/integration/imgui_style.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/engine.h>

#include <dotnetpp/dotnetpp.h>

#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>
#include <imgui_widgets/utils.h>

#include <filesystem/filesystem.h>
#include <algorithm>
#include <sstream>

namespace unravel
{
namespace
{
struct log_level_style
{
    const char* icon;
    const char* name;
    ImU32 color;
};

// Indexed by level::level_enum.
constexpr std::array<log_level_style, size_t(level::n_levels)> LOG_LEVEL_STYLES{{
    {ICON_MDI_DOTS_HORIZONTAL, "Trace", IM_COL32(150, 150, 150, 255)},
    {ICON_MDI_BUG_OUTLINE, "Debug", IM_COL32(120, 170, 230, 255)},
    {ICON_MDI_INFORMATION, "Info", IM_COL32(215, 215, 215, 255)},
    {ICON_MDI_ALERT, "Warning", IM_COL32(255, 190, 60, 255)},
    {ICON_MDI_ALERT_OCTAGON, "Error", IM_COL32(255, 95, 95, 255)},
    {ICON_MDI_ALERT_OCTAGON, "Critical", IM_COL32(255, 60, 60, 255)},
    {ICON_MDI_INFORMATION, "", IM_COL32(215, 215, 215, 255)},
}};

// The levels with a toggle on the toolbar, mildest first so the errors end up at the edge.
constexpr std::array<level::level_enum, 5> LOG_FILTERED_LEVELS{level::trace,
                                                               level::debug,
                                                               level::info,
                                                               level::warn,
                                                               level::err};
// Trace and debug are the chatty levels: their toggles stay small and keep the count for the tooltip.
constexpr level::level_enum LOG_FIRST_COUNTED_LEVEL = level::info;

// The device system toggle's color while it shows those lines.
constexpr ImU32 DEVICE_SYSTEM_FILTER_COLOR = IM_COL32(150, 200, 120, 255);

constexpr float CONSOLE_SEARCH_FIELD_WIDTH = 220.0f;
constexpr float CONSOLE_SEARCH_FIELD_MIN_WIDTH = 70.0f;
// Share of the panel the list starts with; the splitter under it can be dragged.
constexpr float CONSOLE_LIST_HEIGHT_SHARE = 0.75f;
constexpr float CONSOLE_LIST_MIN_HEIGHT = 60.0f;
constexpr float CONSOLE_DETAILS_MIN_HEIGHT = 60.0f;
constexpr int CONSOLE_ERROR_TOAST_MILLISECONDS = 2000;
// A repeated error asks for a toast again once it was not logged for this long.
constexpr std::chrono::seconds CONSOLE_REPEAT_QUIET_TIME{5};
constexpr ImU32 CONSOLE_REPEATS_TOGGLE_COLOR = IM_COL32(215, 215, 215, 255);

// A row, in units of the font size.
constexpr float LOG_ROW_PADDING_X = 0.45f;
constexpr float LOG_ROW_ICON_COLUMN = 1.75f;
// Narrower than this a row drops the source location and leaves the room to the message.
constexpr float LOG_ROW_MIN_WIDTH_WITH_SOURCE = 40.0f;
constexpr ImU32 LOG_ROW_STRIPE_COLOR = IM_COL32(255, 255, 255, 7);
constexpr float LOG_ROW_HOVERED_ALPHA = 0.45f;
// The selection wears the accent of the toolbars; the theme's header color is too close to a stripe.
constexpr float LOG_ROW_SELECTED_ALPHA = 0.55f;
constexpr float LOG_SOURCE_TEXT_ALPHA = 0.45f;
constexpr float LOG_COUNT_FILL_ALPHA = 0.25f;

// What goes before each message, "[14:03:22] ", and its length.
constexpr const char* LOG_PATTERN = "[%H:%M:%S] %v";
constexpr size_t LOG_TIME_LENGTH = 11;

auto get_first_log_line(hpp::string_view text) -> hpp::string_view
{
    return text.substr(0, text.find('\n'));
}

auto is_log_problem(level::level_enum log_level) -> bool
{
    return log_level >= level::warn && log_level <= level::critical;
}

auto get_log_message_color(level::level_enum log_level) -> ImU32
{
    // Only a problem is colored; the bulk of the log stays in the quiet text color.
    return is_log_problem(log_level) ? LOG_LEVEL_STYLES[size_t(log_level)].color : ImGui::GetColorU32(ImGuiCol_Text);
}

/// The time and the whole message, without the line end.
auto get_log_text(const console_log_panel::log_entry& entry) -> std::string
{
    std::string text(entry.formatted.data(), entry.formatted.size());
    text.erase(text.find_last_not_of("\r\n") + 1);
    return text;
}

/// What the repeats of a log share: all it says but its time.
auto make_log_repeat_key(const console_log_panel::log_entry& entry) -> std::string
{
    return fmt::format("{}:{}:{}:{}",
                       int(entry.level),
                       entry.source.filename,
                       entry.source.line,
                       get_log_text(entry).substr(LOG_TIME_LENGTH));
}

/// Whether the file a log names is a script. By its name's end alone: every line logged asks.
auto is_script_source(hpp::string_view file) -> bool
{
    static const std::string extension = ex::get_format<script>();
    return file.ends_with(extension);
}

/// Where the message was logged, the engine's own code included.
auto make_log_source(const details::log_msg& msg) -> console_log_panel::log_source
{
    return {msg.source.filename != nullptr ? msg.source.filename : "",
            msg.source.funcname != nullptr ? msg.source.funcname : "",
            int(msg.source.line)};
}

/// The log as Copy gives it: its time, the whole message and the script line that logged it.
auto make_log_text(const console_log_panel::log_entry& entry) -> std::string
{
    std::string text = get_log_text(entry);
    if(!entry.source.filename.empty())
    {
        text += fmt::format("\n{}() (at {}:{})", entry.source.funcname, entry.source.filename, entry.source.line);
    }
    return text;
}

/// The count of a row that stands for repeats, on a soft fill at the right end; the width it takes.
auto draw_log_count(const console_log_panel::log_entry& entry, const ImRect& rect) -> float
{
    if(entry.repeat_count < 2)
    {
        return 0.0f;
    }
    const std::string count = std::to_string(entry.repeat_count);
    const float font_size = ImGui::GetFontSize();
    const float padding_x = font_size * LOG_ROW_PADDING_X;
    const ImVec2 text_size = ImGui::CalcTextSize(count.c_str());
    const ImVec2 fill_max(rect.Max.x - padding_x, ImFloor(rect.GetCenter().y + text_size.y * 0.5f));
    const ImVec2 fill_min(fill_max.x - text_size.x - padding_x * 2.0f, fill_max.y - text_size.y);
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    const ImVec4 color = ImGui::ColorConvertU32ToFloat4(get_log_message_color(entry.level));
    const ImU32 fill_color = ImGui::GetColorU32(ImVec4(color.x, color.y, color.z, LOG_COUNT_FILL_ALPHA));
    draw_list->AddRectFilled(fill_min, fill_max, fill_color, text_size.y * 0.5f);
    draw_list->AddText(ImVec2(fill_min.x + padding_x, fill_min.y), get_log_message_color(entry.level), count.c_str());
    return fill_max.x - fill_min.x + padding_x;
}

auto make_log_source_label(const console_log_panel::log_source& source) -> std::string
{
    if(source.filename.empty())
    {
        return {};
    }
    return fmt::format("{}:{}", fs::path(source.filename).filename().string(), source.line);
}

/// One log on one line: level icon, the first line of the message, and at the right end how often it repeated and,
/// when there is room for it, the script line that logged it.
void draw_log_line(const console_log_panel::log_entry& entry, const ImRect& line_rect)
{
    ImRect rect = line_rect;
    rect.Max.x -= draw_log_count(entry, line_rect);
    const log_level_style& style = LOG_LEVEL_STYLES[size_t(entry.level)];
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    const float font_size = ImGui::GetFontSize();
    const float padding_x = font_size * LOG_ROW_PADDING_X;
    const float text_y = ImFloor(rect.Min.y + (rect.GetHeight() - font_size) * 0.5f);
    draw_list->AddText(ImVec2(rect.Min.x + padding_x, text_y), style.color, style.icon);
    const bool has_room_for_source = rect.GetWidth() > font_size * LOG_ROW_MIN_WIDTH_WITH_SOURCE;
    const std::string source_label = has_room_for_source ? make_log_source_label(entry.source) : std::string{};
    const float source_width = source_label.empty() ? 0.0f : ImGui::CalcTextSize(source_label.c_str()).x + padding_x;
    const ImVec2 message_min(rect.Min.x + font_size * LOG_ROW_ICON_COLUMN, text_y);
    const ImVec2 message_max(rect.Max.x - padding_x - source_width, rect.Max.y);
    const hpp::string_view message = get_first_log_line({entry.formatted.data(), entry.formatted.size()});
    ImGui::PushStyleColor(ImGuiCol_Text, get_log_message_color(entry.level));
    ImGui::RenderTextEllipsis(draw_list,
                              message_min,
                              message_max,
                              message_max.x,
                              message.data(),
                              message.data() + message.size(),
                              nullptr);
    ImGui::PopStyleColor();
    if(!source_label.empty())
    {
        const ImVec2 source_pos(rect.Max.x - source_width, text_y);
        draw_list->AddText(source_pos, ImGui::GetColorU32(ImGuiCol_Text, LOG_SOURCE_TEXT_ALPHA), source_label.c_str());
    }
}

void draw_log_row_background(const ImRect& rect, int row_index, bool is_selected, bool is_hovered)
{
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    if(is_selected)
    {
        ImVec4 selected_color = imgui_style::get_accent_color();
        selected_color.w *= LOG_ROW_SELECTED_ALPHA;
        draw_list->AddRectFilled(rect.Min, rect.Max, ImGui::GetColorU32(selected_color));
        return;
    }
    if(is_hovered)
    {
        draw_list->AddRectFilled(rect.Min, rect.Max, ImGui::GetColorU32(ImGuiCol_HeaderHovered, LOG_ROW_HOVERED_ALPHA));
        return;
    }
    const bool is_striped = row_index % 2 == 1;
    if(is_striped)
    {
        draw_list->AddRectFilled(rect.Min, rect.Max, LOG_ROW_STRIPE_COLOR);
    }
}

void draw_empty_log_list_hint(bool has_logs)
{
    if(has_logs)
    {
        panel_hint::draw_centered("No log matches", "Change the search or the filters to see the other logs.");
        return;
    }
    panel_hint::draw_centered("No logs yet", "Messages from the scripts and the editor show here.");
}

/// Opens the script at its line in the workspace; a log no script made has none.
void open_script_source(const console_log_panel::log_source& source)
{
    if(!source.filename.empty())
    {
        editor_actions::open_workspace_on_file(fs::path(source.filename), source.line);
    }
}
} // namespace

console_log_panel::console_log_panel(const char* name) : panel_base(name)
{
    set_pattern(LOG_PATTERN);

    enabled_categories_.fill(true);
    enabled_categories_[level::trace] = false;
    enabled_categories_[level::debug] = false;
}

void console_log_panel::sink_it_(const details::log_msg& msg)
{
    {
        std::lock_guard<std::recursive_mutex> lock(entries_mutex_);

        auto log_msg = msg;
        log_msg.color_range_start = 0;
        log_msg.color_range_end = 0;
        log_msg.source = {};
        memory_buf_t formatted;
        formatter_->format(log_msg, formatted);
        log_entry entry;
        entry.formatted.resize(formatted.size());
        std::memcpy(entry.formatted.data(), formatted.data(), formatted.size() * sizeof(char));

        auto source = make_log_source(msg);
        if(is_script_source(source.filename))
        {
            entry.source = source;
        }
        entry.level = msg.level;
        const hpp::string_view payload(msg.payload.data(), msg.payload.size());
        entry.is_device_system = payload.compare(0, hpp::string_view(deployment::DEVICE_SYSTEM_LOG_PREFIX).size(),
                                                 deployment::DEVICE_SYSTEM_LOG_PREFIX) == 0;

        entry.id = current_id_++;
        entry.notice_id = entry.id;
        entry.last_logged_at = msg.time;

        if(first_unnotified_id_ == NO_ENTRY_ID)
        {
            first_unnotified_id_ = int64_t(entry.id);
        }
        log_snapshot_entry snap;
        snap.id = entry.id;
        snap.level = entry.level;
        snap.text.assign(entry.formatted.begin(), entry.formatted.end());
        snap.filename = std::move(source.filename);
        snap.funcname = std::move(source.funcname);
        snap.line = source.line;
        snap.is_device_system = entry.is_device_system;
        history_.push_back(std::move(snap));
        if(history_.size() > MAX_HISTORY_ENTRIES)
        {
            history_.pop_front();
        }
        add_grouped(entry);
        entries_.emplace_back(std::move(entry));
    }
    has_new_entries_ = true;
}

void console_log_panel::add_grouped(const log_entry& entry)
{
    const bool can_repeat = is_log_problem(entry.level);
    const std::string key = can_repeat ? make_log_repeat_key(entry) : std::string{};
    if(const auto known = repeat_rows_.find(key); can_repeat && known != repeat_rows_.end())
    {
        log_entry& row = *known->second;
        const bool was_quiet = entry.last_logged_at - row.last_logged_at > CONSOLE_REPEAT_QUIET_TIME;
        row.notice_id = was_quiet ? entry.id : row.notice_id;
        row.last_logged_at = entry.last_logged_at;
        ++row.repeat_count;
        return;
    }
    // A deque's elements stay where they are while others are added at its end and leave at its front.
    grouped_.push_back(entry);
    if(can_repeat)
    {
        repeat_rows_[key] = &grouped_.back();
    }
    if(grouped_.size() > MAX_GROUPED_ENTRIES)
    {
        if(is_log_problem(grouped_.front().level))
        {
            repeat_rows_.erase(make_log_repeat_key(grouped_.front()));
        }
        grouped_.pop_front();
    }
}

auto console_log_panel::find_grouped(const log_entry& entry) const -> const log_entry*
{
    const auto row = is_log_problem(entry.level) ? repeat_rows_.find(make_log_repeat_key(entry)) : repeat_rows_.end();
    return row != repeat_rows_.end() && row->second->id == entry.id ? row->second : nullptr;
}

void console_log_panel::flush_()
{
}

auto console_log_panel::snapshot_logs(level::level_enum min_level, size_t max_count, uint64_t after_id) const
    -> std::vector<log_snapshot_entry>
{
    std::lock_guard<std::recursive_mutex> lock(entries_mutex_);
    std::vector<log_snapshot_entry> matched;
    matched.reserve(std::min(max_count, history_.size()));
    for(const auto& entry : history_)
    {
        if(entry.id > after_id && entry.level >= min_level)
        {
            matched.push_back(entry);
        }
    }
    if(matched.size() > max_count)
    {
        matched.erase(matched.begin(), matched.end() - static_cast<std::ptrdiff_t>(max_count));
    }
    return matched;
}

void console_log_panel::clear_log()
{
    {
        std::lock_guard<std::recursive_mutex> lock(entries_mutex_);
        entries_.clear();
        grouped_.clear();
        repeat_rows_.clear();
        selected_log_ = {};
        selected_lines_.clear();
    }
    has_new_entries_ = false;
}

auto console_log_panel::has_new_entries() const -> bool
{
    return has_new_entries_;
}

void console_log_panel::set_has_new_entries(bool val)
{
    has_new_entries_ = val;
}

auto console_log_panel::is_entry_visible(const log_entry& entry) const -> bool
{
    if(!is_source_shown(entry) || !enabled_categories_[entry.level])
    {
        return false;
    }
    return filter_.PassFilter(entry.formatted.data(), entry.formatted.data() + entry.formatted.size());
}

auto console_log_panel::is_source_shown(const log_entry& entry) const -> bool
{
    return shows_device_system_ || !entry.is_device_system;
}

auto console_log_panel::collect_visible_entries() -> display_entries_t
{
    display_entries_t visible_entries;
    level_counts_.fill(0);
    device_system_count_ = 0;
    const auto collect = [&](const auto& entries)
    {
        for(const log_entry& entry : entries)
        {
            device_system_count_ += entry.is_device_system ? entry.repeat_count : 0;
            level_counts_[entry.level] += is_source_shown(entry) ? entry.repeat_count : 0;
            if(is_entry_visible(entry))
            {
                visible_entries.emplace_back(entry);
            }
        }
    };
    std::lock_guard<std::recursive_mutex> lock(entries_mutex_);
    has_logs_ = !entries_.empty();
    if(groups_repeats_)
    {
        collect(grouped_);
    }
    else
    {
        collect(entries_);
    }
    return visible_entries;
}

auto console_log_panel::find_last_visible_entry() const -> hpp::optional<log_entry>
{
    std::lock_guard<std::recursive_mutex> lock(entries_mutex_);
    for(auto it = std::rbegin(entries_); it != std::rend(entries_); ++it)
    {
        if(is_entry_visible(*it))
        {
            return *it;
        }
    }
    return {};
}

void console_log_panel::notify_new_errors()
{
    if(first_unnotified_id_ == NO_ENTRY_ID)
    {
        return;
    }
    uint64_t errors_count = 0;
    {
        std::lock_guard<std::recursive_mutex> lock(entries_mutex_);
        // By id, not by position: once the list is full, every new entry pushes the oldest out. The grouped rows, so
        // an error that comes every frame asks once.
        const auto first_id = uint64_t(first_unnotified_id_.load());
        errors_count = uint64_t(std::count_if(grouped_.begin(),
                                              grouped_.end(),
                                              [this, first_id](const log_entry& entry)
                                              {
                                                  return entry.notice_id >= first_id && entry.level == level::err &&
                                                         is_source_shown(entry);
                                              }));
        first_unnotified_id_ = NO_ENTRY_ID;
    }
    if(errors_count > 0)
    {
        const std::string message = fmt::format("{} Error(s)...", errors_count);
        ImGui::PushNotification({ImGuiToastType_Error, CONSOLE_ERROR_TOAST_MILLISECONDS, message.c_str()});
    }
}

auto console_log_panel::get_window_flags() const -> ImGuiWindowFlags
{
    return ImGuiWindowFlags_NoScrollbar;
}

void console_log_panel::draw_ui(rtti::context& ctx)
{
    (void)ctx;
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    if(avail.x < 1.0f || avail.y < 1.0f)
    {
        return;
    }
    // Collected first: the toolbar shows the counts of this very frame.
    const display_entries_t entries = collect_visible_entries();
    draw_toolbar();
    const ImVec2 list_size(0.0f, ImMax(ImGui::GetContentRegionAvail().y * CONSOLE_LIST_HEIGHT_SHARE, CONSOLE_LIST_MIN_HEIGHT));
    if(ImGui::BeginChild("##log_list", list_size, ImGuiChildFlags_ResizeY))
    {
        draw_log_list(entries);
        draw_list_context_menu(entries);
    }
    ImGui::EndChild();
    const ImVec2 details_size(0.0f, ImMax(ImGui::GetContentRegionAvail().y, CONSOLE_DETAILS_MIN_HEIGHT));
    if(ImGui::BeginChild("##log_details", details_size, ImGuiChildFlags_AlwaysUseWindowPadding))
    {
        draw_details();
    }
    ImGui::EndChild();
}

void console_log_panel::draw_toolbar()
{
    if(panel_toolbar::begin_strip("##console_toolbar"))
    {
        draw_clear_controls();
        panel_toolbar::separator();
        draw_search_field();
        panel_toolbar::align_right();
        draw_repeats_toggle();
        draw_level_filters();
    }
    panel_toolbar::end_strip();
}

void console_log_panel::draw_clear_controls()
{
    if(panel_toolbar::button("##clear", ICON_MDI_DELETE_SWEEP " Clear", "Clear the console"))
    {
        clear_log();
    }
    if(!panel_toolbar::begin_dropdown("##clear_options", nullptr, "When the console clears on its own"))
    {
        return;
    }
    ImGui::SeparatorText("Clear Automatically");
    ImGui::Checkbox("On Play", &clear_on_play_);
    ImGui::Checkbox("On Recompile", &clear_on_recompile_);
    panel_toolbar::end_dropdown();
}

void console_log_panel::draw_search_field()
{
    const float width =
        panel_toolbar::calc_flexible_width(CONSOLE_SEARCH_FIELD_MIN_WIDTH, CONSOLE_SEARCH_FIELD_WIDTH);
    panel_toolbar::begin_field(width);
    ImGui::DrawFilterWithHint(filter_, ICON_MDI_MAGNIFY " Search...", width);
    ImGui::DrawItemActivityOutline();
    panel_toolbar::end_field();
}

void console_log_panel::draw_repeats_toggle()
{
    if(panel_toolbar::filter_toggle("##repeats",
                                    ICON_MDI_COUNTER,
                                    groups_repeats_,
                                    CONSOLE_REPEATS_TOGGLE_COLOR,
                                    "Show a warning or an error that repeats once, with how often it was logged."))
    {
        groups_repeats_ = !groups_repeats_;
    }
}

void console_log_panel::draw_level_filters()
{
    draw_device_system_filter();
    for(const level::level_enum log_level : LOG_FILTERED_LEVELS)
    {
        const log_level_style& style = LOG_LEVEL_STYLES[size_t(log_level)];
        const size_t count = level_counts_[log_level];
        const bool shows_count = log_level >= LOG_FIRST_COUNTED_LEVEL;
        const std::string id = fmt::format("##level_{}", style.name);
        const std::string text = shows_count ? fmt::format("{} {}", style.icon, count) : std::string(style.icon);
        const std::string tooltip = fmt::format("Show / hide {} logs ({})", style.name, count);
        bool& is_enabled = enabled_categories_[log_level];
        if(panel_toolbar::filter_toggle(id.c_str(), text.c_str(), is_enabled, style.color, tooltip.c_str()))
        {
            is_enabled = !is_enabled;
        }
    }
}

void console_log_panel::draw_device_system_filter()
{
    // A desktop project never logs such lines, so its console has no toggle for them.
    if(device_system_count_ == 0 && !shows_device_system_)
    {
        return;
    }
    const std::string text = fmt::format("{} {}", ICON_MDI_CELLPHONE_COG, device_system_count_);
    const std::string tooltip =
        fmt::format("Show / hide the device system's logs ({}): the messages Android itself writes in the game's "
                    "process, such as the window system's and the graphics allocator's.",
                    device_system_count_);
    if(panel_toolbar::filter_toggle("##device_system",
                                    text.c_str(),
                                    shows_device_system_,
                                    DEVICE_SYSTEM_FILTER_COLOR,
                                    tooltip.c_str()))
    {
        shows_device_system_ = !shows_device_system_;
    }
}

void console_log_panel::draw_list_context_menu(const display_entries_t& entries)
{
    const auto copy_selected = [&]()
    {
        ImGui::SetClipboardText(make_log_text(*selected_log_).c_str());
    };
    if(selected_log_ && ImGui::IsWindowFocused() && ImGui::IsCombinationKeyPressed(shortcuts::copy))
    {
        copy_selected();
    }
    if(!ImGui::BeginPopupContextWindow(nullptr, ImGuiPopupFlags_MouseButtonRight))
    {
        return;
    }
    {
        ImGui::ContextMenuStyleScope style_scope;
        if(ImGui::MenuItemIcon(ICON_MDI_CONTENT_COPY,
                               "Copy",
                               ImGui::GetKeyCombinationName(shortcuts::copy).c_str(),
                               selected_log_.has_value()))
        {
            copy_selected();
        }
        if(ImGui::MenuItemIcon(ICON_MDI_CONTENT_COPY, "Copy All Shown", nullptr, !entries.empty()))
        {
            std::string text;
            for(const auto& entry : entries)
            {
                text += make_log_text(entry) + "\n";
            }
            ImGui::SetClipboardText(text.c_str());
        }
        const bool has_script = selected_log_ && !selected_log_->source.filename.empty();
        if(ImGui::MenuItemIcon(ICON_MDI_OPEN_IN_NEW, "Open Script", nullptr, has_script))
        {
            open_script_source(selected_log_->source);
        }
        ImGui::Separator();
        if(ImGui::MenuItemIcon(ICON_MDI_DELETE_SWEEP, "Clear"))
        {
            clear_log();
        }
    }
    ImGui::EndPopup();
}

void console_log_panel::draw_log_list(const display_entries_t& entries)
{
    if(entries.empty())
    {
        draw_empty_log_list_hint(has_logs_);
        set_has_new_entries(false);
        return;
    }
    // Rows tile without a gap, so the stripes and the selection read as one surface.
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
    ImGuiListClipper clipper;
    clipper.Begin(int(entries.size()), ImGui::GetFrameHeight());
    while(clipper.Step())
    {
        for(int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++)
        {
            draw_log_row(entries[i], i);
        }
    }
    ImGui::PopStyleVar();
    // Follow the log only while the view already sits at its end.
    const bool is_at_end = ImGui::GetScrollY() > (ImGui::GetScrollMaxY() - 0.01f);
    if(has_new_entries() && is_at_end)
    {
        ImGui::SetScrollHereY(1.0f);
    }
    set_has_new_entries(false);
}

void console_log_panel::draw_log_row(const log_entry& entry, int row_index)
{
    const ImVec2 row_min = ImGui::GetCursorScreenPos();
    const ImVec2 row_size(ImGui::GetContentRegionAvail().x, ImGui::GetFrameHeight());
    const ImRect row_rect(row_min, row_min + row_size);
    ImGui::PushID(row_index);
    ImGui::InvisibleButton("##log_row", row_size);
    ImGui::PopID();
    const bool is_selected = selected_log_ && selected_log_->id == entry.id;
    draw_log_row_background(row_rect, row_index, is_selected, ImGui::IsItemHovered());
    draw_log_line(entry, row_rect);
    // The menu a right click opens acts on the row under it.
    if(ImGui::IsItemClicked() || ImGui::IsItemClicked(ImGuiMouseButton_Right))
    {
        select_log(entry);
    }
    if(ImGui::IsItemDoubleClicked())
    {
        open_script_source(entry.source);
    }
}

void console_log_panel::draw_last_log_button()
{
    const hpp::optional<log_entry> last_entry = find_last_visible_entry();
    if(last_entry)
    {
        const ImVec2 line_min = ImGui::GetCursorScreenPos();
        const ImVec2 line_size(ImGui::GetContentRegionAvail().x, ImGui::GetFrameHeight());
        if(ImGui::InvisibleButton("##last_log", line_size))
        {
            ImGui::FocusWindow(ImGui::FindWindowByName(get_name().c_str()));
        }
        draw_log_line(*last_entry, ImRect(line_min, line_min + line_size));
    }
    notify_new_errors();
}

void console_log_panel::draw_details()
{
    std::lock_guard<std::recursive_mutex> lock(entries_mutex_);
    if(!selected_log_)
    {
        ImGui::TextDisabled("%s", "Select a log to see it in full.");
        return;
    }
    const log_entry* row = groups_repeats_ ? find_grouped(*selected_log_) : nullptr;
    if(row != nullptr && row->repeat_count > 1)
    {
        ImGui::TextDisabled("Logged %u times, the last time at %s.",
                            row->repeat_count,
                            format_timestamp(row->last_logged_at).c_str());
    }
    ImGui::PushTextWrapPos(0.0f);
    for(size_t i = 0; i < selected_lines_.size(); ++i)
    {
        ImGui::PushID(int(i));
        draw_detail_line(selected_lines_[i]);
        ImGui::PopID();
    }
    ImGui::PopTextWrapPos();
}

void console_log_panel::draw_detail_line(const detail_line& line)
{
    ImGui::TextUnformatted(line.text.c_str());
    if(line.script.filename.empty())
    {
        return;
    }
    const std::string label = make_log_source_label(line.script);
    const bool is_wrapped = ImGui::GetItemRectSize().y > ImGui::GetTextLineHeight() * 1.5f;
    if(!is_wrapped)
    {
        ImGui::SameLine();
        if(ImGui::GetContentRegionAvail().x < ImGui::CalcTextSize(label.c_str()).x)
        {
            ImGui::NewLine();
        }
    }
    if(ImGui::TextLink(label.c_str()))
    {
        open_script_source(line.script);
    }
    ImGui::SetItemTooltipEx("%s", line.script.filename.c_str());
}

void console_log_panel::select_log(const log_entry& entry)
{
    selected_log_ = entry;
    selected_lines_.clear();
    std::istringstream lines(get_log_text(entry));
    std::string line;
    while(std::getline(lines, line))
    {
        const auto frame = dotnet::extract_relevant_stack_frame(line);
        if(is_script_source(frame.file_name))
        {
            // The link stands for the path: the text keeps what comes before it, "at Player.OnUpdate() in".
            selected_lines_.push_back({line.substr(0, line.find(frame.file_name)), {frame.file_name, {}, frame.line}});
        }
        else
        {
            selected_lines_.push_back({line, {}});
        }
    }
    if(!entry.source.filename.empty())
    {
        selected_lines_.push_back({fmt::format("Logged in {}() at", entry.source.funcname), entry.source});
    }
}

void console_log_panel::on_play()
{
    if(clear_on_play_)
    {
        clear_log();
    }
}

void console_log_panel::on_recompile()
{
    if(clear_on_recompile_)
    {
        clear_log();
    }
}

} // namespace unravel
