#include "restart.h"
#include "command_line.h"
#include "windows_helpers.h"

#include <limits>
#include <vector>

namespace unravel
{
namespace process
{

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
