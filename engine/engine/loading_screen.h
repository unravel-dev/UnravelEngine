#pragma once

#include <chrono>
#include <functional>
#include <string>
#include <vector>

namespace unravel
{

/**
 * @brief What the application is loading: a session (the start of the application, the opening of a
 * project) runs modules one after the other, and the module in work reports how far it is.
 *
 * A visualizer, when one is set, is called on every change while a session is active to draw it.
 * Between sessions nothing is drawn, so code that also runs outside of loading may report freely.
 */
struct loading_screen
{
    using clock = std::chrono::steady_clock;

    /// One thing the user does to get past a failure.
    struct fix_step
    {
        /// What to do, as a sentence.
        std::string text;
        /// A command to run in a terminal; empty when the step has none.
        std::string command;
        /// A web page the step needs, such as a download; empty when the step has none.
        std::string link;
    };

    /// Why loading failed and how the user fixes it.
    struct failure
    {
        /// A heading for the failure; empty for a plain message.
        std::string title;
        /// What went wrong, in a sentence or two.
        std::string message;
        /// What the module found while it looked, a line each.
        std::vector<std::string> findings;
        /// The fix, in order; empty when there is no known fix.
        std::vector<fix_step> steps;
    };

    using visualizer_fn = std::function<void(const loading_screen&)>;
    using on_fail_fn = std::function<void(const std::string& module, const failure& reason)>;

    /// A module of the session that has finished, with how long it took.
    struct module_record
    {
        std::string name;
        clock::duration duration{};
    };

    void set_visualizer(visualizer_fn fn);
    void set_on_fail(on_fail_fn fn);

    /// Starts a new session and forgets the modules of the one before.
    void begin_session(const std::string& title);
    /// Ends the session: the visualizer is not called again until the next one begins.
    void end_session();
    /// Finishes the module in work, if any, and starts the next.
    void begin_module(const std::string& module_name);
    /// How far the module is: completed of total items (total 0 while there is no count to report),
    /// the step of the module that is in work ("Indexing asset metadata") and the item that step
    /// is on (a file). Step and item may be empty.
    void progress(size_t completed, size_t total, const std::string& step = {}, const std::string& item = {});
    /// Reports what the module is doing when it has nothing to count.
    void log(const std::string& message);
    /// Redraws while the module waits on work that reports no progress of its own, e.g. a job.
    void refresh();
    /// Fails the session with a message alone.
    void fail(const std::string& message);
    /// Fails the session with what was found and the steps that fix it.
    void fail(const failure& reason);

    /// Convenience: if `result` is false and no error was set, auto-fails with the current module name.
    auto check(bool result) -> bool;

    auto has_failed() const -> bool;
    auto error_message() const -> const std::string&;
    auto get_failure() const -> const failure&;

    auto is_session_active() const -> bool;
    auto session_title() const -> const std::string&;
    auto session_elapsed() const -> clock::duration;
    /// The finished modules of the session, oldest first.
    auto finished_modules() const -> const std::vector<module_record>&;

    auto current_module() const -> const std::string&;
    auto module_elapsed() const -> clock::duration;
    auto completed() const -> size_t;
    auto total() const -> size_t;
    auto current_step() const -> const std::string&;
    auto current_item() const -> const std::string&;

private:
    void finish_module();
    void notify_visualizer();

    bool is_session_active_{};
    std::string session_title_;
    clock::time_point session_start_{clock::now()};
    std::vector<module_record> finished_modules_;

    std::string module_;
    clock::time_point module_start_{clock::now()};
    size_t completed_{};
    size_t total_{};
    std::string step_;
    std::string item_;

    bool failed_{};
    failure failure_;

    visualizer_fn visualizer_;
    on_fail_fn on_fail_;
};

/// A failure as plain text, for a log line or a message box that shows text alone: the message, the findings
/// and the numbered steps with their commands and links.
auto to_text(const loading_screen::failure& reason) -> std::string;

} // namespace unravel
