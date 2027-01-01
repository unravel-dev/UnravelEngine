/*
 * Validation suite for the crash log (engine/core/crash).
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "crash log"
 *
 * Each case starts the runner again for this suite, tells it by its environment how to end, and reads the crash log it
 * leaves. This pins:
 *   - an exception that nothing catches leaves one entry with its type, its message and the stack, and on Windows a
 *     minidump;
 *   - one that leaves a std::thread or a noexcept function leaves an entry whose stack names the function that threw;
 *     the Microsoft runtime does not tell its type;
 *   - one that is no std::exception leaves an entry too;
 *   - a fault is reported as one, with its name;
 *   - exceptions that are caught leave nothing.
 */

#include "../tests.h"

#include <crash/crash.hpp>
#include <filesystem/filesystem.h>
#include <process/current_process.h>
#include <process/subprocess.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#endif

using namespace unravel;
using namespace unravel::test;

namespace
{

constexpr const char* CRASH_LOG_SUITE = "crash log";
/// The folder of the crash logs and the minidumps.
constexpr const char* CRASH_LOG_FOLDER = "crash_log";
/// How the started runner ends, one of the names below, and the crash log it writes.
constexpr const char* CRASH_KIND_VARIABLE = "UNRAVEL_CRASH_TEST_KIND";
constexpr const char* CRASH_FILE_VARIABLE = "UNRAVEL_CRASH_TEST_FILE";
constexpr auto CRASH_WAIT = std::chrono::seconds(60);
constexpr const char* CRASH_MESSAGE = "nothing catches this one";

constexpr const char* CRASH_ON_BARE_THREAD = "bare_thread";
constexpr const char* CRASH_ON_STANDARD_THREAD = "standard_thread";
constexpr const char* CRASH_LEAVING_NOEXCEPT = "leaving_noexcept";
constexpr const char* CRASH_WITH_A_NUMBER = "a_number";
constexpr const char* CRASH_FAULT = "fault";
constexpr const char* CRASH_CAUGHT = "caught";

[[noreturn]] void throw_uncaught()
{
    throw std::out_of_range(CRASH_MESSAGE);
}

[[noreturn]] void throw_number()
{
    throw 7;
}

void leave_noexcept() noexcept
{
    throw_uncaught();
}

/// What an application's main loop may have around it: a handler that the exception does not reach.
void leave_noexcept_below_a_handler()
{
    try
    {
        leave_noexcept();
    }
    catch(const std::exception&)
    {
        std::printf("the handler took the exception\n");
    }
}

#ifdef _WIN32
auto WINAPI run_bare_thread(void* body) -> DWORD
{
    reinterpret_cast<void (*)()>(body)();
    return 0;
}
#endif

/// Runs @p body on a thread with nothing of the C++ library under it, as the system starts the main thread; where the
/// system has no other threads, on one of the library's.
void run_on_bare_thread(void (*body)())
{
#ifdef _WIN32
    const HANDLE thread = CreateThread(nullptr, 0, &run_bare_thread, reinterpret_cast<void*>(body), 0, nullptr);
    if(thread != nullptr)
    {
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
    }
#else
    std::thread(body).join();
#endif
}

void write_nowhere()
{
    volatile int* volatile nowhere = nullptr;
    *nowhere = 1;
}

/// Ends this process, one a case started, in the way @p kind names.
void crash_as_told(const std::string& kind, const char* crash_file)
{
#ifdef _WIN32
    // No system dialog, and no report to Windows, when a crash is not handled.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#endif
    crash::set_crash_log_path(crash_file);
    if(kind == CRASH_ON_BARE_THREAD)
    {
        run_on_bare_thread(&throw_uncaught);
    }
    else if(kind == CRASH_ON_STANDARD_THREAD)
    {
        std::thread(&throw_uncaught).join();
    }
    else if(kind == CRASH_LEAVING_NOEXCEPT)
    {
        leave_noexcept_below_a_handler();
    }
    else if(kind == CRASH_WITH_A_NUMBER)
    {
        run_on_bare_thread(&throw_number);
    }
    else if(kind == CRASH_FAULT)
    {
        write_nowhere();
    }
    else if(kind == CRASH_CAUGHT)
    {
        for(int i = 0; i < 100; ++i)
        {
            try
            {
                throw_uncaught();
            }
            catch(const std::exception&)
            {
            }
        }
    }
}

struct crash_report
{
    bool is_written{};
    bool has_minidump{};
    std::string text;
};

auto count_entries(const std::string& text) -> std::size_t
{
    std::size_t count = 0;
    for(auto at = text.find("== FATAL "); at != std::string::npos; at = text.find("== FATAL ", at + 1))
    {
        ++count;
    }
    return count;
}

/// Lets a runner of its own end in the way @p kind names and reads what it left.
auto crash_runner(const std::string& kind) -> crash_report
{
    const fs::path folder = temp_path(CRASH_LOG_FOLDER);
    const fs::path crash_file = folder / (kind + ".txt");
    const fs::path minidump = folder / (kind + ".dmp");
    fs::error_code err;
    fs::create_directories(folder, err);
    fs::remove(crash_file, err);
    fs::remove(minidump, err);

    const auto start = std::chrono::steady_clock::now();
    const auto result = subprocess::call({process::get_executable_path(), "--worker", CRASH_LOG_SUITE},
                                         {std::string(CRASH_KIND_VARIABLE) + "=" + kind,
                                          std::string(CRASH_FILE_VARIABLE) + "=" + fs::to_utf8_string(crash_file)},
                                         {},
                                         [&start]()
                                         {
                                             return std::chrono::steady_clock::now() - start > CRASH_WAIT;
                                         });
    require(result.started, "the runner starts again for " + kind);

    crash_report report;
    report.is_written = fs::exists(crash_file, err);
    report.has_minidump = fs::exists(minidump, err) && fs::file_size(minidump, err) > 0;
    std::ifstream file(crash_file, std::ios::binary);
    report.text.assign(std::istreambuf_iterator<char>(file), {});
    return report;
}

void check_one_entry(const std::string& kind, const crash_report& report)
{
    check_eq(count_entries(report.text), 1, kind + ": the crash leaves one entry");
    check(report.text.find("Stack trace") != std::string::npos, kind + ": it has the stack");
#ifdef _WIN32
    check(report.has_minidump, kind + ": a minidump lies beside it");
#endif
}

void test_an_uncaught_exception_is_named()
{
    std::printf("test_an_uncaught_exception_is_named\n");
    const auto report = crash_runner(CRASH_ON_BARE_THREAD);
    check_one_entry(CRASH_ON_BARE_THREAD, report);
    check(report.text.find("std::out_of_range") != std::string::npos, "it names the exception's type");
    check(report.text.find(CRASH_MESSAGE) != std::string::npos, "it has the exception's message");
}

void test_an_exception_stopped_on_its_way_has_its_stack(const std::string& kind)
{
    std::printf("test_an_exception_stopped_on_its_way_has_its_stack %s\n", kind.c_str());
    const auto report = crash_runner(kind);
    check_one_entry(kind, report);
    check(report.text.find("without an active exception") == std::string::npos, kind + ": it does not deny the exception");
#ifdef _WIN32
    check(report.text.find("throw_uncaught") != std::string::npos, kind + ": the stack names the function that threw");
#endif
}

void test_another_type_leaves_an_entry()
{
    std::printf("test_another_type_leaves_an_entry\n");
    check_one_entry(CRASH_WITH_A_NUMBER, crash_runner(CRASH_WITH_A_NUMBER));
}

void test_a_fault_is_reported_as_one()
{
    std::printf("test_a_fault_is_reported_as_one\n");
    const auto report = crash_runner(CRASH_FAULT);
    check_one_entry(CRASH_FAULT, report);
    check(report.text.find("Segmentation fault") != std::string::npos, "it names the fault");
}

void test_caught_exceptions_leave_nothing()
{
    std::printf("test_caught_exceptions_leave_nothing\n");
    check(!crash_runner(CRASH_CAUGHT).is_written, "exceptions that are caught leave no crash log");
}

void run_crash_log_suite(rtti::context& ctx)
{
    (void)ctx;
    const char* kind = std::getenv(CRASH_KIND_VARIABLE);
    const char* crash_file = std::getenv(CRASH_FILE_VARIABLE);
    if(kind != nullptr && crash_file != nullptr)
    {
        crash_as_told(kind, crash_file);
        return;
    }
    RUN_CASE(test_an_uncaught_exception_is_named());
    RUN_CASE(test_an_exception_stopped_on_its_way_has_its_stack(CRASH_ON_STANDARD_THREAD));
    RUN_CASE(test_an_exception_stopped_on_its_way_has_its_stack(CRASH_LEAVING_NOEXCEPT));
    RUN_CASE(test_another_type_leaves_an_entry());
    RUN_CASE(test_a_fault_is_reported_as_one());
    RUN_CASE(test_caught_exceptions_leave_nothing());

    fs::error_code err;
    fs::remove_all(temp_path(CRASH_LOG_FOLDER), err);
}

} // namespace

REGISTER_TEST_SUITE("crash log", run_crash_log_suite)
