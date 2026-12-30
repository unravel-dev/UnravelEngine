#include "current_process.h"

#include <base/platform/config.hpp>

#if UNRAVEL_PLATFORM_WINDOWS
#include "windows_helpers.h"
#else
#include <unistd.h>
#include <vector>
#endif

#if UNRAVEL_PLATFORM_OSX
#include <filesystem>
#include <mach-o/dyld.h>
#include <system_error>
#endif

namespace unravel
{
namespace process
{

#if UNRAVEL_PLATFORM_WINDOWS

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

#elif UNRAVEL_PLATFORM_LINUX

auto get_executable_path() -> std::string
{
    std::vector<char> buffer(1024);
    for(;;)
    {
        const ssize_t length = readlink("/proc/self/exe", buffer.data(), buffer.size());
        if(length < 0)
        {
            return {};
        }
        if(static_cast<std::size_t>(length) < buffer.size())
        {
            return std::string(buffer.data(), static_cast<std::size_t>(length));
        }
        buffer.resize(buffer.size() * 2);
    }
}

#elif UNRAVEL_PLATFORM_OSX

auto get_executable_path() -> std::string
{
    // Without a buffer the call answers with the size it needs.
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> buffer(size);
    if(_NSGetExecutablePath(buffer.data(), &size) != 0)
    {
        return {};
    }
    // The path is the one the process was started by: it may hold symbolic links and "..".
    std::error_code error;
    const auto resolved = std::filesystem::canonical(buffer.data(), error);
    return error ? std::string(buffer.data()) : resolved.string();
}

#else

auto get_executable_path() -> std::string
{
    return {};
}

#endif

auto get_current_process_id() -> std::uint64_t
{
#if UNRAVEL_PLATFORM_WINDOWS
    return static_cast<std::uint64_t>(GetCurrentProcessId());
#else
    return static_cast<std::uint64_t>(getpid());
#endif
}

} // namespace process
} // namespace unravel
