#include "process.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <filesystem>
#include <limits>
#include <vector>

namespace unravel
{
namespace process
{
namespace
{

auto make_windows_error(DWORD code) -> std::error_code
{
    return std::error_code(static_cast<int>(code), std::system_category());
}

auto wide_to_utf8(std::wstring_view text) -> std::string
{
    if(text.empty())
    {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8,
                                         0,
                                         text.data(),
                                         static_cast<int>(text.size()),
                                         nullptr,
                                         0,
                                         nullptr,
                                         nullptr);
    if(size <= 0)
    {
        return {};
    }
    std::string utf8(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8,
                        0,
                        text.data(),
                        static_cast<int>(text.size()),
                        utf8.data(),
                        size,
                        nullptr,
                        nullptr);
    return utf8;
}

} // namespace

auto get_executable_path() -> std::string
{
    std::wstring buffer(MAX_PATH, L'\0');
    for(;;)
    {
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if(length == 0)
        {
            return {};
        }
        if(length < buffer.size())
        {
            buffer.resize(length);
            return wide_to_utf8(buffer);
        }
        buffer.resize(buffer.size() * 2);
    }
}

auto get_current_process_id() -> std::uint64_t
{
    return static_cast<std::uint64_t>(GetCurrentProcessId());
}

auto can_spawn_replacement() -> bool
{
    return true;
}

auto spawn_replacement(const std::vector<std::string>& arguments,
                       std::uint32_t restart_count,
                       const std::function<bool()>& release_resources) -> restart_result
{
    restart_result result{};
    if(!release_resources)
    {
        result.error = make_windows_error(ERROR_INVALID_PARAMETER);
        return result;
    }
    const std::vector<std::string> command_arguments =
        build_replacement_command_arguments(arguments, restart_count, true);
    if(command_arguments.empty() || command_arguments.front().empty())
    {
        result.error = make_windows_error(ERROR_FILE_NOT_FOUND);
        return result;
    }
    std::wstring command_line = build_windows_command_line(command_arguments);
    if(command_line.empty())
    {
        result.error = make_windows_error(ERROR_INVALID_PARAMETER);
        return result;
    }
    STARTUPINFOW startup_info{};
    startup_info.cb = sizeof(startup_info);
    PROCESS_INFORMATION process_info{};
    const BOOL created = CreateProcessW(nullptr,
                                        command_line.data(),
                                        nullptr,
                                        nullptr,
                                        FALSE,
                                        0,
                                        nullptr,
                                        nullptr,
                                        &startup_info,
                                        &process_info);
    if(!created)
    {
        result.error = make_windows_error(GetLastError());
        return result;
    }
    CloseHandle(process_info.hThread);
    CloseHandle(process_info.hProcess);
    if(!release_resources())
    {
        result.resources_released = true;
        result.error = make_windows_error(ERROR_INTERNAL_ERROR);
        return result;
    }
    result.resources_released = true;
    result.success = true;
    return result;
}

auto spawn_detached(const std::vector<std::string>& arguments, const std::string& working_directory) -> std::error_code
{
    if(arguments.empty() || arguments.front().empty())
    {
        return make_windows_error(ERROR_FILE_NOT_FOUND);
    }
    std::wstring command_line = build_windows_command_line(arguments);
    const std::wstring directory =
        std::filesystem::path(std::u8string(working_directory.begin(), working_directory.end())).wstring();
    STARTUPINFOW startup_info{};
    startup_info.cb = sizeof(startup_info);
    PROCESS_INFORMATION process_info{};
    // No inherited handles, so the child holds none of the caller's pipes or files; a console program
    // gets a console of its own that stays hidden. It leaves the caller's job when the job allows it, so
    // a job that kills its processes with the caller does not take it along.
    const DWORD flags = CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP;
    const auto create = [&](DWORD creation_flags)
    {
        return CreateProcessW(nullptr,
                              command_line.data(),
                              nullptr,
                              nullptr,
                              FALSE,
                              creation_flags,
                              nullptr,
                              directory.empty() ? nullptr : directory.c_str(),
                              &startup_info,
                              &process_info);
    };
    BOOL created = create(flags | CREATE_BREAKAWAY_FROM_JOB);
    if(!created && GetLastError() == ERROR_ACCESS_DENIED)
    {
        created = create(flags);
    }
    if(!created)
    {
        return make_windows_error(GetLastError());
    }
    CloseHandle(process_info.hThread);
    CloseHandle(process_info.hProcess);
    return {};
}

auto wait_for_process_exit(std::uint64_t process_id) -> bool
{
    if(process_id == 0 || process_id > static_cast<std::uint64_t>((std::numeric_limits<DWORD>::max)()))
    {
        return false;
    }
    const DWORD pid = static_cast<DWORD>(process_id);
    HANDLE process_handle = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if(process_handle == nullptr)
    {
        // Process already terminated (or PID invalid): treat as successful wait.
        return true;
    }
    const DWORD wait_result = WaitForSingleObject(process_handle, INFINITE);
    CloseHandle(process_handle);
    return wait_result == WAIT_OBJECT_0;
}

} // namespace process
} // namespace unravel
