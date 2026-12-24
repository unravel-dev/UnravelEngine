#include "system_trash.h"

#include <base/platform/config.hpp>

#if UNRAVEL_PLATFORM_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#elif UNRAVEL_PLATFORM_LINUX
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#elif UNRAVEL_PLATFORM_OSX
#include <objc/message.h>
#include <objc/runtime.h>
#endif

namespace fs
{
namespace system_trash_detail
{
#if UNRAVEL_PLATFORM_WINDOWS

auto move_to_trash(const path& entry, std::string& error) -> bool
{
    // The shell takes a list of paths, each ended by a null and the list by one more, in the ordinary form only.
    std::wstring from = path(entry).make_preferred().native();
    from.push_back(L'\0');
    SHFILEOPSTRUCTW operation{};
    operation.wFunc = FO_DELETE;
    operation.pFrom = from.c_str();
    // No question for the move itself, but one where the entry would be destroyed instead of kept.
    operation.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING | FOF_SILENT;
    const int result = SHFileOperationW(&operation);
    if(operation.fAnyOperationsAborted != FALSE)
    {
        error = "The move to the Recycle Bin was cancelled.";
        return false;
    }
    if(result != 0)
    {
        error = "Windows could not move it to the Recycle Bin (error " + std::to_string(result) + ").";
        return false;
    }
    return true;
}

#elif UNRAVEL_PLATFORM_LINUX

/// A trash folder of the freedesktop.org trash specification, and what the paths it records are relative to.
struct trash_folder
{
    path root;
    /// The mount point the folder lies at; empty for the home trash, which records absolute paths.
    path mount_point;
};

auto make_error(const std::string& what, int code) -> std::string
{
    return what + " (" + std::error_code(code, std::generic_category()).message() + ").";
}

auto get_device(const path& entry, dev_t& device) -> bool
{
    struct stat status{};
    if(lstat(entry.c_str(), &status) != 0)
    {
        return false;
    }
    device = status.st_dev;
    return true;
}

auto get_home_trash() -> path
{
    const char* data_home = std::getenv("XDG_DATA_HOME");
    if(data_home != nullptr && path(data_home).is_absolute())
    {
        return path(data_home) / "Trash";
    }
    const char* home = std::getenv("HOME");
    return home != nullptr && *home != '\0' ? path(home) / ".local" / "share" / "Trash" : path{};
}

/// The highest folder above @p entry on the same device.
auto find_mount_point(const path& entry, dev_t device) -> path
{
    path mount_point = entry.parent_path();
    while(mount_point.has_relative_path())
    {
        dev_t parent_device{};
        if(!get_device(mount_point.parent_path(), parent_device) || parent_device != device)
        {
            break;
        }
        mount_point = mount_point.parent_path();
    }
    return mount_point;
}

/// The trash that keeps @p entry by a rename: the user's home trash, or the one at the top of its own device.
auto find_trash_folder(const path& entry, dev_t device) -> trash_folder
{
    const path home_trash = get_home_trash();
    error_code ec;
    if(!home_trash.empty())
    {
        create_directories(home_trash, ec);
        dev_t home_device{};
        if(get_device(home_trash, home_device) && home_device == device)
        {
            return {home_trash, {}};
        }
    }
    const path mount_point = find_mount_point(entry, device);
    return {mount_point / (".Trash-" + std::to_string(getuid())), mount_point};
}

/// @p text as the specification writes a path: every byte but the unreserved ones and the separator as %XX.
auto escape_path(const std::string& text) -> std::string
{
    static constexpr char DIGITS[] = "0123456789ABCDEF";
    static const std::string plain = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.~/";
    std::string escaped;
    for(const char c : text)
    {
        if(plain.find(c) != std::string::npos)
        {
            escaped.push_back(c);
            continue;
        }
        const auto byte = static_cast<unsigned char>(c);
        escaped.push_back('%');
        escaped.push_back(DIGITS[byte >> 4]);
        escaped.push_back(DIGITS[byte & 15]);
    }
    return escaped;
}

auto make_trash_info(const path& entry, const path& mount_point) -> std::string
{
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    char date[32]{};
    std::strftime(date, sizeof(date), "%Y-%m-%dT%H:%M:%S", &local);
    const path recorded = mount_point.empty() ? entry : entry.lexically_relative(mount_point);
    return "[Trash Info]\nPath=" + escape_path(recorded.string()) + "\nDeletionDate=" + date + "\n";
}

/// Makes the .trashinfo file that takes a name in the trash: the first free one after @p name.
/// @return The name taken; empty with @p error set when none could be.
auto reserve_name(const path& info_folder, const std::string& name, const std::string& info, std::string& error)
    -> std::string
{
    static constexpr int MAX_ATTEMPTS = 10000;
    for(int attempt = 1; attempt <= MAX_ATTEMPTS; ++attempt)
    {
        const std::string candidate = attempt == 1 ? name : name + "." + std::to_string(attempt);
        const path info_path = info_folder / (candidate + ".trashinfo");
        const int file = open(info_path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if(file < 0)
        {
            if(errno == EEXIST)
            {
                continue;
            }
            error = make_error("The trash could not be written to", errno);
            return {};
        }
        const auto written = write(file, info.data(), info.size());
        const int write_error = errno;
        close(file);
        if(written != static_cast<ssize_t>(info.size()))
        {
            error = make_error("The trash could not be written to", written < 0 ? write_error : ENOSPC);
            unlink(info_path.c_str());
            return {};
        }
        return candidate;
    }
    error = "The trash holds too many entries of this name.";
    return {};
}

auto move_to_trash(const path& entry, std::string& error) -> bool
{
    dev_t device{};
    if(!get_device(entry, device))
    {
        error = make_error("It could not be read", errno);
        return false;
    }
    const auto trash = find_trash_folder(entry, device);
    const path files = trash.root / "files";
    const path info_folder = trash.root / "info";
    error_code ec;
    create_directories(files, ec);
    if(!ec)
    {
        create_directories(info_folder, ec);
    }
    if(ec)
    {
        error = "The trash folder " + trash.root.string() + " could not be made (" + ec.message() + ").";
        return false;
    }
    const auto name = reserve_name(info_folder, entry.filename().string(), make_trash_info(entry, trash.mount_point), error);
    if(name.empty())
    {
        return false;
    }
    if(::rename(entry.c_str(), (files / name).c_str()) != 0)
    {
        error = make_error("It could not be moved to the trash", errno);
        unlink((info_folder / (name + ".trashinfo")).c_str());
        return false;
    }
    return true;
}

#elif UNRAVEL_PLATFORM_OSX

template<typename Result, typename... Args>
auto send(id receiver, const char* message, Args... args) -> Result
{
    return reinterpret_cast<Result (*)(id, SEL, Args...)>(objc_msgSend)(receiver, sel_registerName(message), args...);
}

auto get_class(const char* name) -> id
{
    return reinterpret_cast<id>(objc_getClass(name));
}

auto move_to_trash(const path& entry, std::string& error) -> bool
{
    const id pool = send<id>(get_class("NSAutoreleasePool"), "new");
    const id text = send<id>(get_class("NSString"), "stringWithUTF8String:", entry.c_str());
    const id url = send<id>(get_class("NSURL"), "fileURLWithPath:", text);
    const id manager = send<id>(get_class("NSFileManager"), "defaultManager");
    id failure = nullptr;
    const bool is_moved = send<BOOL>(manager,
                                     "trashItemAtURL:resultingItemURL:error:",
                                     url,
                                     static_cast<id*>(nullptr),
                                     &failure) != NO;
    if(!is_moved)
    {
        const id reason = failure != nullptr ? send<id>(failure, "localizedDescription") : nullptr;
        error = reason != nullptr ? send<const char*>(reason, "UTF8String") : "It could not be moved to the Trash.";
    }
    send<void>(pool, "drain");
    return is_moved;
}

#else

auto move_to_trash(const path& /*entry*/, std::string& error) -> bool
{
    error = "This system has no trash.";
    return false;
}

#endif
} // namespace system_trash_detail

auto move_to_system_trash(const path& entry, std::string& error) -> bool
{
    error_code ec;
    path absolute_entry = absolute(entry, ec).lexically_normal();
    if(!absolute_entry.has_filename())
    {
        // A trailing separator names the folder before it.
        absolute_entry = absolute_entry.parent_path();
    }
    if(ec || !exists(symlink_status(absolute_entry, ec)))
    {
        error = "It does not exist.";
        return false;
    }
    if(!absolute_entry.has_relative_path())
    {
        error = "The root of a drive cannot be moved to the trash.";
        return false;
    }
    return system_trash_detail::move_to_trash(absolute_entry, error);
}
} // namespace fs
