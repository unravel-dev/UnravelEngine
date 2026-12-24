#pragma once

#include <deque>
#include "../panel_base.h"
#include <editor/imgui/integration/imgui.h>

#include <hpp/optional.hpp>
#include <hpp/ring_buffer.hpp>
#include <hpp/small_vector.hpp>

// #include <console/console.h>
#include <logging/logging.h>

#include <array>
#include <atomic>
#include <chrono>
#include <string>
#include <unordered_map>
#include <vector>

namespace unravel
{

class console_log_panel : public panel_base, public sinks::base_sink<std::mutex>
{
public:
    using mem_buf = hpp::small_vector<char, 250>;

    struct log_source
    {
        std::string filename{};
        std::string funcname{};
        int line{0};
    };

    struct log_entry
    {
        /// The time and the message, as the list and the search read them.
        mem_buf formatted;

        level::level_enum level{level::off};
        /// The script line that logged it. Empty for a log of the engine's or the editor's own code: a line of that
        /// tells the user nothing.
        log_source source;

        uint64_t id{};
        /// A device system's line of a game on a device ([Device System]), hidden until asked for.
        bool is_device_system{};

        /// How many times it was logged, for a row that stands for its repeats.
        uint32_t repeat_count{1};
        /// When it was logged, the last time for a row that stands for its repeats.
        std::chrono::system_clock::time_point last_logged_at{};
        /// The id of the log that asks for the error toast: its own, or the first repeat after a quiet while.
        uint64_t notice_id{};
    };

    struct log_snapshot_entry
    {
        uint64_t id{};
        level::level_enum level{level::off};
        std::string text;
        std::string filename;
        std::string funcname;
        int line{0};
        bool is_device_system{};
    };

    using display_entries_t = hpp::small_vector<log_entry, 1024>;
    using entries_t = hpp::stack_ringbuffer<log_entry, 1024>;

    explicit console_log_panel(const char* name);
    void sink_it_(const details::log_msg& msg) override;
    void flush_() override;

    void draw_ui(rtti::context& ctx) override;
    auto get_window_flags() const -> ImGuiWindowFlags override;

    /**
     * @brief The newest visible log as a one-line button, for the status bar. A click brings the
     * console to the front. Also raises the error toast for the entries that arrived since the
     * last call.
     */
    void draw_last_log_button();

    void on_play();
    void on_recompile();

    /**
     * @brief Snapshot recent log entries (thread-safe). Newest-last order.
     * Filters by min_level (inclusive) and optional after_id exclusive cursor. Reads the log history,
     * which clearing the console (by hand, on play, on recompile) leaves whole.
     */
    auto snapshot_logs(level::level_enum min_level, size_t max_count, uint64_t after_id = 0) const
        -> std::vector<log_snapshot_entry>;

private:
    using level_counts_t = std::array<size_t, size_t(level::n_levels)>;

    /// A line of the selected log, and the script line it names, such as a frame of a stack trace.
    struct detail_line
    {
        std::string text;
        /// Without a file for a line that names none.
        log_source script;
    };

    /// Adds the log to the rows of the grouped list: to the row of a warning or an error that reads the same, else as a
    /// row of its own. Called under entries_mutex_.
    void add_grouped(const log_entry& entry);
    /// The row of the grouped list the log is, null once it left the list. Called under entries_mutex_.
    auto find_grouped(const log_entry& entry) const -> const log_entry*;

    void select_log(const log_entry& entry);
    void clear_log();
    auto has_new_entries() const -> bool;
    void set_has_new_entries(bool val);

    /// True when the entry passes the device system toggle, the level toggles and the search.
    auto is_entry_visible(const log_entry& entry) const -> bool;
    /// False for a device system's line while those are hidden.
    auto is_source_shown(const log_entry& entry) const -> bool;
    /// Copies the visible entries out from under the lock, and recounts every level on the way.
    auto collect_visible_entries() -> display_entries_t;
    auto find_last_visible_entry() const -> hpp::optional<log_entry>;
    /// Raises a toast for the errors that arrived since the last call.
    void notify_new_errors();

    void draw_toolbar();
    void draw_clear_controls();
    void draw_search_field();
    void draw_repeats_toggle();
    void draw_level_filters();
    /// The device system toggle, once a game on a device logged such lines.
    void draw_device_system_filter();
    void draw_log_list(const display_entries_t& entries);
    void draw_log_row(const log_entry& entry, int row_index);
    void draw_list_context_menu(const display_entries_t& entries);
    void draw_details();
    void draw_detail_line(const detail_line& line);

    std::array<bool, size_t(level::n_levels)> enabled_categories_{};
    /// How many entries of each level the buffer holds, whatever the level toggles and the search say;
    /// hidden device system lines are left out.
    level_counts_t level_counts_{};
    /// Whether there is any log since the last clear, shown or not.
    bool has_logs_{};
    /// Whether the device system's lines show; off at first, since they are rarely about the game.
    bool shows_device_system_{};
    /// How many device system lines the buffer holds.
    size_t device_system_count_{};

    mutable std::recursive_mutex entries_mutex_;
    /// Every log since the last clear, the newest 1024.
    entries_t entries_;
    /// The same with a warning or an error that repeats in one row, at the place of the first, so one that comes every
    /// frame pushes nothing out.
    std::deque<log_entry> grouped_;
    static constexpr size_t MAX_GROUPED_ENTRIES = 1024;
    /// The row of grouped_ a warning or an error counts in, by what its repeats share (make_log_repeat_key).
    std::unordered_map<std::string, log_entry*> repeat_rows_;
    /// Whether the list shows grouped_ or entries_.
    bool groups_repeats_{true};
    /// The newest MAX_HISTORY_ENTRIES entries whatever the console cleared since, for readers that are
    /// not the panel (snapshot_logs): a play start or a recompile must not hide the lines before it.
    std::deque<log_snapshot_entry> history_;
    static constexpr size_t MAX_HISTORY_ENTRIES = 4096;
    ///
    std::atomic<bool> has_new_entries_ = {false};

    /// No entry waits for the error toast.
    static constexpr int64_t NO_ENTRY_ID = -1;
    /// The id of the first entry since the last error toast; NO_ENTRY_ID when none arrived.
    std::atomic<int64_t> first_unnotified_id_{NO_ENTRY_ID};

    ImGuiTextFilter filter_;

    uint64_t current_id_{};
    hpp::optional<log_entry> selected_log_{};
    std::vector<detail_line> selected_lines_;

    bool clear_on_play_{true};
    bool clear_on_recompile_{true};
};
} // namespace unravel
