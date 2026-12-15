#include "atomic_file.h"
#include "shared_file.h"

#include <base/platform/config.hpp>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cstddef>
#include <system_error>

namespace fs
{
namespace
{

#ifdef _WIN32

/// The most WriteFile takes in one call.
constexpr std::size_t MAX_WRITE_CHUNK = std::size_t(1) << 30;

auto get_last_error() -> error_code
{
    return {int(GetLastError()), std::system_category()};
}

/// Writes @p contents as a new file and flushes it to the disk.
void write_to_disk(const path& file, hpp::string_view contents, error_code& ec)
{
    const path native = make_extended_length_path_if_long(file);
    const HANDLE handle =
        CreateFileW(native.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if(handle == INVALID_HANDLE_VALUE)
    {
        ec = get_last_error();
        return;
    }
    const char* data = contents.data();
    std::size_t left = contents.size();
    while(left > 0)
    {
        const auto chunk = DWORD(std::min(left, MAX_WRITE_CHUNK));
        DWORD written = 0;
        if(!WriteFile(handle, data, chunk, &written, nullptr) || written == 0)
        {
            ec = get_last_error();
            CloseHandle(handle);
            return;
        }
        data += written;
        left -= written;
    }
    if(!FlushFileBuffers(handle))
    {
        ec = get_last_error();
    }
    CloseHandle(handle);
}

/// NTFS keeps a rename in its journal: nothing to flush.
void flush_folder(const path& /*folder*/)
{
}

#else

auto get_last_error() -> error_code
{
    return {errno, std::generic_category()};
}

/// Flushes the open file @p descriptor to the disk. The browser's file system keeps files in memory and stores them
/// itself, so there is nothing to flush there.
auto flush_to_disk(int descriptor) -> bool
{
#if UNRAVEL_PLATFORM_EMSCRIPTEN
    (void)descriptor;
    return true;
#else
    return ::fsync(descriptor) == 0;
#endif
}

/// Writes @p contents as a new file and flushes it to the disk.
void write_to_disk(const path& file, hpp::string_view contents, error_code& ec)
{
    const int descriptor = ::open(file.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if(descriptor < 0)
    {
        ec = get_last_error();
        return;
    }
    const char* data = contents.data();
    std::size_t left = contents.size();
    while(left > 0)
    {
        const auto written = ::write(descriptor, data, left);
        if(written < 0 && errno == EINTR)
        {
            continue;
        }
        if(written <= 0)
        {
            ec = written < 0 ? get_last_error() : std::make_error_code(std::errc::io_error);
            ::close(descriptor);
            return;
        }
        data += written;
        left -= std::size_t(written);
    }
    if(!flush_to_disk(descriptor))
    {
        ec = get_last_error();
    }
    ::close(descriptor);
}

/// Flushes @p folder, so a rename in it is kept after a power loss. A folder that cannot be opened or flushed is left:
/// the file is written, and most file systems keep the rename anyway.
void flush_folder(const path& folder)
{
#if UNRAVEL_PLATFORM_EMSCRIPTEN
    (void)folder;
#else
    const int descriptor = ::open(folder.c_str(), O_RDONLY | O_CLOEXEC);
    if(descriptor >= 0)
    {
        ::fsync(descriptor);
        ::close(descriptor);
    }
#endif
}

#endif

} // namespace

auto get_atomic_temporary_path(const path& file) -> path
{
    path temporary = file;
    temporary += ".tmp";
    return temporary;
}

void write_file_atomically(const path& file, hpp::string_view contents, error_code& ec, const path* previous)
{
    ec.clear();
    const path temporary = get_atomic_temporary_path(file);
    error_code ignored;
    write_to_disk(temporary, contents, ec);
    if(ec)
    {
        remove(temporary, ignored);
        return;
    }
    if(previous != nullptr && exists(file, ignored))
    {
        rename_over(file, *previous, ec);
        if(ec)
        {
            remove(temporary, ignored);
            return;
        }
    }
    rename_over(temporary, file, ec);
    if(ec)
    {
        remove(temporary, ignored);
        return;
    }
    flush_folder(file.parent_path());
}

} // namespace fs
