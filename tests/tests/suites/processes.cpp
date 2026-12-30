/*
 * Validation suite for processes (engine/core/process).
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "processes"
 *
 * This pins:
 *   - the running process knows its executable, by which the runner starts its workers and an application restarts
 *     itself, and its id, which keeps the temporary files of two runs apart;
 *   - a Windows command line gives a program the arguments it was built from;
 *   - subprocess::call takes arguments in any language, hands over output lines, adds environment variables, stops at
 *     its output limit and ends its process when its stop check says so;
 *   - a program that does not start is reported with the reason, and leaves nothing open;
 *   - a child holds its own standard streams and no pipe of another child;
 *   - subprocess::stream stops its process at once, and reports a program that does not exist as not started;
 *   - spawn_detached runs a program in the folder given and reports one that does not start.
 */

#include "../tests.h"

#include <filesystem/filesystem.h>
#include <process/command_line.h>
#include <process/current_process.h>
#include <process/spawn_detached.h>
#include <process/subprocess.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#else
#include <fcntl.h>
#endif

using namespace unravel::test;

namespace
{
namespace process = unravel::process;

constexpr auto SPAWN_WAIT = std::chrono::seconds(10);
/// How soon a process that is told to end has to be gone; it would run for a minute.
constexpr auto STOP_WAIT = std::chrono::seconds(20);
/// A file a process prints, larger than the output limit of the call that runs it.
constexpr std::size_t OUTPUT_FILE_SIZE = 256 * 1024;
constexpr std::size_t OUTPUT_LIMIT = 64 * 1024;
/// A folder's name in Cyrillic (UTF-8), which most system code pages of Windows cannot hold.
constexpr const char* CYRILLIC_NAME = "\xD0\x9F\xD1\x80\xD0\xBE\xD0\xB5\xD0\xBA\xD1\x82";
/// Failed starts in a row: enough that one kept descriptor each stands out from what other threads open meanwhile.
constexpr int FAILED_STARTS = 50;

/// A command for the system's command interpreter, which reads it as its own syntax.
auto make_shell_arguments(const std::string& windows_command, const std::string& posix_command) -> std::vector<std::string>
{
#ifdef _WIN32
    (void)posix_command;
    const char* shell = std::getenv("ComSpec");
    return {shell == nullptr ? "cmd.exe" : shell, "/c", windows_command};
#else
    (void)windows_command;
    return {"/bin/sh", "-c", posix_command};
#endif
}

/// A program that runs for a minute and prints nothing that matters.
auto make_waiting_arguments() -> std::vector<std::string>
{
#ifdef _WIN32
    return {"ping", "-n", "60", "127.0.0.1"};
#else
    return {"sleep", "60"};
#endif
}

/// Files, pipes and other handles this process holds open.
auto count_open_handles() -> int
{
#ifdef _WIN32
    DWORD count = 0;
    GetProcessHandleCount(GetCurrentProcess(), &count);
    return static_cast<int>(count);
#else
    constexpr int probed_descriptors = 4096;
    int count = 0;
    for(int descriptor = 0; descriptor < probed_descriptors; ++descriptor)
    {
        count += fcntl(descriptor, F_GETFD) != -1 ? 1 : 0;
    }
    return count;
#endif
}

void test_current_process()
{
    std::printf("test_current_process\n");
    const fs::path executable(process::get_executable_path());
    fs::error_code err;
    check(executable.is_absolute() && fs::exists(executable, err), "the executable's path names a file: " + executable.string());
    check_eq(executable.stem().string(), "unravel-tests", "it is this program");
    check(process::get_current_process_id() != 0, "the process has an id");
}

void test_windows_command_line()
{
    std::printf("test_windows_command_line\n");
    check_eq(process::quote_windows_argument("plain"), "plain", "an argument without spaces stays as it is");
    check_eq(process::quote_windows_argument(""), "\"\"", "an empty argument is still one");
    check_eq(process::quote_windows_argument("two words"), "\"two words\"", "one with spaces is quoted");
    check_eq(process::quote_windows_argument("C:\\My Games\\"), "\"C:\\My Games\\\\\"", "a folder's last separator does not escape the closing quote");
    check_eq(process::quote_windows_argument("say \\\"hi\""), "\"say \\\\\\\"hi\\\"\"", "quotes and the separators before them are escaped");
}

void test_call(const fs::path& root)
{
    std::printf("test_call\n");
    std::vector<std::string> lines;
    const auto result = subprocess::call(make_shell_arguments("echo first&& echo %UNRAVEL_TEST_VALUE%", "echo first; echo $UNRAVEL_TEST_VALUE"),
                                         {"UNRAVEL_TEST_VALUE=second"},
                                         [&lines](const std::string& line)
                                         {
                                             lines.push_back(line);
                                         });
    check(result.started && result.retcode == 0, "a process runs with a changed environment");
    check(lines.size() >= 2 && lines[0].rfind("first", 0) == 0 && lines[1].rfind("second", 0) == 0,
          "its output arrives line by line, without line breaks, and sees the added variable");
    check(result.out_output.find("second") != std::string::npos, "its whole output is kept too");
    // Output without line breaks, so that only the byte count can end it. Its folder's name takes the arguments through
    // every conversion on the way to a program.
    const auto folder = root / fs::from_utf8_string(CYRILLIC_NAME);
    fs::error_code err;
    fs::create_directories(folder, err);
    const auto long_output = folder / "long_output.txt";
    std::ofstream(long_output, std::ios::binary) << std::string(OUTPUT_FILE_SIZE, 'x');
#ifdef _WIN32
    // type reads a forward slash as the start of a switch.
    auto print_file = make_shell_arguments("type", {});
    const auto long_output_name = fs::path(long_output).make_preferred().u8string();
    print_file.emplace_back(long_output_name.begin(), long_output_name.end());
#else
    const std::vector<std::string> print_file = {"cat", fs::to_utf8_string(long_output)};
#endif
    const auto cut = subprocess::call(print_file, {}, {}, {}, OUTPUT_LIMIT);
    check(cut.started && cut.is_output_cut && cut.out_output.size() == OUTPUT_LIMIT,
          "output beyond the limit ends the process and only the output up to the limit is kept: " +
              std::to_string(cut.out_output.size()) + " bytes, exit code " + std::to_string(cut.retcode) + ", " +
              cut.out_output.substr(0, 200));
    const auto whole = subprocess::call(print_file);
    check(!whole.is_output_cut && whole.out_output.size() == OUTPUT_FILE_SIZE,
          "without a limit the whole output is kept: " + std::to_string(whole.out_output.size()) + " bytes, " +
              whole.out_output.substr(0, 200));
    const auto begin = std::chrono::steady_clock::now();
    const auto stopped = subprocess::call(make_waiting_arguments(), {}, {}, []() { return true; });
    check(stopped.started && std::chrono::steady_clock::now() - begin < STOP_WAIT, "a call whose stop check says so ends its process");
}

void test_failed_start(const fs::path& root)
{
    std::printf("test_failed_start\n");
    const auto program = fs::to_utf8_string(root / "no_such_program.exe");
    const std::vector<std::string> arguments = {program};
    const auto failed = subprocess::call(arguments);
    check(!failed.started, "a program that does not exist does not start");
    const auto start = program + " did not start. ";
    check(failed.out_output.rfind(start, 0) == 0 && failed.out_output.size() > start.size() + 1 && failed.out_output.back() == '.',
          "it says which program and why: " + failed.out_output);
    check(!subprocess::call(arguments, {"UNRAVEL_TEST_VALUE=1"}).started, "neither does it with a changed environment");
    check(!subprocess::call(std::vector<std::string>{}).started, "nor does a call without a program");
    const int before = count_open_handles();
    for(int i = 0; i < FAILED_STARTS; ++i)
    {
        subprocess::call(arguments);
    }
    const int kept = count_open_handles() - before;
    check(kept < FAILED_STARTS, "failed starts leave nothing open: " + std::to_string(kept) + " more after " + std::to_string(FAILED_STARTS));
}

#ifdef __linux__
/// The pipes a child holds open, by its own listing: its three standard streams, and any this process itself got from
/// whatever started it.
auto count_child_pipes() -> std::size_t
{
    const auto listed = subprocess::call({"ls", "-l", "/proc/self/fd"}, {});
    require(listed.started && listed.retcode == 0, "a child lists what it holds open: " + listed.out_output);
    std::size_t pipes = 0;
    for(auto at = listed.out_output.find("pipe:"); at != std::string::npos; at = listed.out_output.find("pipe:", at + 1))
    {
        ++pipes;
    }
    return pipes;
}
#endif

void test_child_pipes()
{
    std::printf("test_child_pipes\n");
#ifdef __linux__
    const auto alone = count_child_pipes();
    check(alone >= 3, "a child's standard streams are pipes: " + std::to_string(alone));
    // The stream's pipe is open in this process while the next child starts.
    subprocess::stream other;
    require(other.start(make_waiting_arguments(), {}), "a stream starts a process");
    check_eq(count_child_pipes(), alone, "a child holds no pipe of another child");
#else
    skip("Only Linux shows what a process holds open to a program every system has.");
#endif
}

void test_stream(const fs::path& root)
{
    std::printf("test_stream\n");
    subprocess::stream stream;
    check(stream.start(make_waiting_arguments(), {}), "a stream starts a process");
    check(stream.is_running(), "it runs");
    const auto begin = std::chrono::steady_clock::now();
    stream.stop();
    check(!stream.is_running() && std::chrono::steady_clock::now() - begin < STOP_WAIT, "stopping ends it at once");
    check(!stream.start({fs::to_utf8_string(root / "no_such_program.exe")}, {}) && !stream.is_running(),
          "a stream of a program that does not exist does not start, so the next program can be tried");
}

auto has_text(const fs::path& file, const std::string& text) -> bool
{
    std::ifstream in(file, std::ios::binary);
    const std::string content{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    return content.find(text) != std::string::npos;
}

void test_spawn_detached(const fs::path& root)
{
    std::printf("test_spawn_detached\n");
    fs::error_code err;
    fs::create_directories(root, err);
    const auto error = process::spawn_detached(make_shell_arguments("echo spawned> marker.txt", "echo spawned > marker.txt"), fs::to_utf8_string(root));
    require(!error, "a program starts: " + error.message());
    wait_until([&]() { return has_text(root / "marker.txt", "spawned"); }, SPAWN_WAIT, "it runs in the working directory given");
    const auto failed = process::spawn_detached({fs::to_utf8_string(root / "no_such_program.exe")}, fs::to_utf8_string(root));
    check(static_cast<bool>(failed), "a program that does not exist reports an error");
}

void run_processes_suite(rtti::context& /*ctx*/)
{
    const auto temp = temp_path("unravel-tests-processes");
    RUN_CASE(test_current_process());
    RUN_CASE(test_windows_command_line());
    RUN_CASE(test_call(temp / "call"));
    RUN_CASE(test_failed_start(temp));
    RUN_CASE(test_child_pipes());
    RUN_CASE(test_stream(temp));
    RUN_CASE(test_spawn_detached(temp / "spawn"));
    fs::error_code err;
    fs::remove_all(temp, err);
}

} // namespace

REGISTER_TEST_SUITE("processes", run_processes_suite)
