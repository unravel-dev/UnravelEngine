#pragma once

#include <hpp/optional.hpp>
#include <hpp/string_view.hpp>

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace unravel::asset_compiler
{

/**
 * @brief Collects the errors logged on this thread while it lives: why a compile run inside it failed.
 *
 * Lives on the stack around one compile. Recorders nest: the innermost one on the thread records. Errors that the
 * compile's parallel loops log on other threads are not collected.
 */
class compile_error_recorder
{
public:
    compile_error_recorder();
    ~compile_error_recorder();
    compile_error_recorder(const compile_error_recorder&) = delete;
    auto operator=(const compile_error_recorder&) -> compile_error_recorder& = delete;

    /// Hands over the errors logged so far: the first ones up to a limit, each as the log wrote it, the last lines
    /// of each when it passes on a tool's long output.
    auto take_errors() -> std::vector<std::string>;

    /// Records an error logged on this thread with the thread's recorder; does nothing without one.
    static void record(hpp::string_view error);

private:
    std::vector<std::string> errors_;
    compile_error_recorder* previous_{nullptr};
};

/**
 * @brief The compiled files whose last compile failed, each with the errors that compile logged. Any thread.
 *
 * A failure is kept until a compile of that file succeeds or is asked for again, or its source is removed or
 * renamed. One source can have several compiled files (a shader has one per renderer), so a source counts as failed
 * while any of them does. A compile that a newer request or the unwatch of its protocol overtook records nothing:
 * the compile asked for after it decides.
 *
 * Sources and compiled files are told apart as fs::make_path_key compares their paths, so a compile that names a file
 * in another spelling than the watcher records under the same entry.
 */
class compile_failures
{
public:
    /// Marks the start of a compile: the result is recorded with the number this returns.
    auto begin_compile() -> std::uint64_t;

    /// Forgets the failure of @p output, the compiled file of the source @p key ("app:/data/a.png"), because its
    /// compile is asked for again: compiles that began before this record nothing.
    void request(const std::string& key, const std::string& output);

    /// Records that the compile of @p output that began as @p compile succeeded: it has no failure.
    void record_success(const std::string& key, const std::string& output, std::uint64_t compile);

    /// Records that the compile of @p output that began as @p compile failed with @p errors, which may be none.
    void record_failure(const std::string& key,
                        const std::string& output,
                        std::uint64_t compile,
                        std::vector<std::string> errors);

    /// Forgets the failure of @p output, the compiled file of the source @p key.
    void forget(const std::string& key, const std::string& output);

    /// Forgets the failures of every source of @p protocol ("app:/"); compiles of them that began before this
    /// record nothing.
    void forget_protocol(const std::string& protocol);

    /// The errors the failed last compiles of the compiled files of the source @p key logged; nothing when none
    /// failed. With @p after, a number begin_compile() or get_sequence() returned, only compiles that began after
    /// it count.
    auto get(const std::string& key, std::uint64_t after = 0) const -> hpp::optional<std::vector<std::string>>;

    /// A number that grows with every compile start: a compile that begins after this call has a greater one.
    auto get_sequence() const -> std::uint64_t;

private:
    /// A failed compile of one compiled file.
    struct failure
    {
        /// The number of the compile, from begin_compile().
        std::uint64_t compile{};
        std::vector<std::string> errors;
    };

    /// Whether a request for @p output or the unwatch of the protocol of @p key came after the compile @p compile
    /// began. Called with the mutex held.
    auto is_overtaken(const std::string& key, const std::string& output, std::uint64_t compile) const -> bool;
    /// Forgets the failure of @p output. Called with the mutex held.
    void erase_failure(const std::string& key, const std::string& output);
    /// Lets go of the request for @p output once the compile @p compile, which began after it, ended. Called with
    /// the mutex held.
    void erase_served_request(const std::string& output, std::uint64_t compile);

    mutable std::mutex mutex_;
    /// Counts compile starts, requests and unwatches, so each can tell which came first.
    std::uint64_t sequence_{};
    /// Per source, each of its compiled files whose last compile failed.
    std::unordered_map<std::string, std::map<std::string, failure>> failures_;
    /// The compiled files asked for again whose compile has not ended yet, each with when it was asked for.
    std::unordered_map<std::string, std::uint64_t> requests_;
    /// The protocols that were unwatched, each with when.
    std::map<std::string, std::uint64_t> forgotten_protocols_;
};

} // namespace unravel::asset_compiler
