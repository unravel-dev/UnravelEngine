#pragma once

/**
 * @file windows_helpers.h
 * @brief What this library's Windows sources share. Not for code outside it, which it would give windows.h.
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>
#include <string_view>
#include <system_error>

namespace unravel
{
namespace process
{

inline auto make_windows_error(DWORD code) -> std::error_code
{
    return std::error_code(static_cast<int>(code), std::system_category());
}

inline auto wide_to_utf8(std::wstring_view text) -> std::string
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

inline auto utf8_to_wide(std::string_view text) -> std::wstring
{
    if(text.empty())
    {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8,
                                         0,
                                         text.data(),
                                         static_cast<int>(text.size()),
                                         nullptr,
                                         0);
    if(size <= 0)
    {
        return std::wstring(text.begin(), text.end());
    }
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8,
                        0,
                        text.data(),
                        static_cast<int>(text.size()),
                        wide.data(),
                        size);
    return wide;
}

} // namespace process
} // namespace unravel
