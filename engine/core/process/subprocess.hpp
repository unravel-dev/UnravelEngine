#pragma once
#include <cstddef>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace subprocess
{
/// Gets one line of a process's output (stdout and stderr together), without its line break.
using line_callback = std::function<void(const std::string& line)>;
/// Asked a few times a second while a call's process runs, on a thread of the call's own; true ends the process.
using stop_check = std::function<bool()>;

/// A call that keeps all of a process's output.
constexpr std::size_t UNLIMITED_OUTPUT_SIZE = std::numeric_limits<std::size_t>::max();

struct call_result
{
    /// The exit code; 1 when the process did not start.
    int retcode{1};
    /// Everything it printed, stdout and stderr together. When it did not start, sentences that name the program and
    /// the reason.
    std::string out_output;
    std::string err_output;
    /// Whether the process started.
    bool started{};
    /// Whether it printed more than the call's output limit: the call then ended it and kept the output up to
    /// the limit.
    bool is_output_cut{};
};

/**
 * @brief Runs a process to completion and returns what it printed. The process has no input: a question it asks
 * reads the end of input.
 *
 * @param args_array The program, by path or by its name on PATH, then its arguments. UTF-8
 * (fs::to_utf8_string gives a path so): on Windows a program does not start with text that is not.
 * @param environment_array "NAME=value" entries that add to or replace this process's environment.
 * @param on_line Gets every output line as it arrives, on this thread; may be empty.
 * @param should_stop Ends the process early when it returns true; may be empty. The result then has the exit
 *        code of an ended process and the output up to there.
 * @param max_output_size Output beyond this many bytes ends the process at once (call_result::is_output_cut), so
 *        a process that prints without end cannot fill memory.
 */
auto call(const std::vector<std::string>& args_array,
          const std::vector<std::string>& environment_array = {},
          const line_callback& on_line = {},
          const stop_check& should_stop = {},
          std::size_t max_output_size = UNLIMITED_OUTPUT_SIZE) -> call_result;

inline auto call(const std::string& process, const std::vector<std::string>& args_array = {}) -> call_result
{
    std::vector<std::string> merged{process};
    merged.insert(merged.end(), args_array.begin(), args_array.end());

    return call(merged);
}

/**
 * @brief A process that runs until it exits or is stopped, such as a log follower.
 *
 * Its output lines are handed over from a thread of its own, and it has no input. Stopping, or destroying the
 * stream, ends the process and waits for that thread.
 */
class stream
{
public:
    stream() = default;
    ~stream();
    stream(const stream&) = delete;
    auto operator=(const stream&) -> stream& = delete;

    /// Starts the process, stopping one this stream still runs. False when it does not start.
    auto start(const std::vector<std::string>& args_array, line_callback on_line) -> bool;
    void stop();
    /// Whether the process still prints: false once it exited or was stopped.
    auto is_running() const -> bool;

private:
    struct state;
    std::shared_ptr<state> state_;
    std::thread reader_;
};
} // namespace subprocess
