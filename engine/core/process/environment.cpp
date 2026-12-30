#include "environment.h"

#include <algorithm>
#include <cctype>
#include <cwchar>

#if defined(_WIN32)
#include "windows_helpers.h"
#else
extern char** environ;
#endif

namespace subprocess
{
namespace
{
auto get_variable_name(const std::string& entry) -> std::string
{
    // Windows keeps per-drive folders in entries like "=C:=C:\path", whose name starts with '='.
    const auto separator = entry.find('=', 1);
    std::string name = entry.substr(0, separator);
#if defined(_WIN32)
    std::transform(name.begin(),
                   name.end(),
                   name.begin(),
                   [](unsigned char c)
                   {
                       return static_cast<char>(std::toupper(c));
                   });
#endif
    return name;
}

auto get_current_environment() -> std::vector<std::string>
{
    std::vector<std::string> entries;
#if defined(_WIN32)
    // subprocess.h takes UTF-8.
    wchar_t* block = GetEnvironmentStringsW();
    for(const wchar_t* entry = block; entry != nullptr && *entry != L'\0'; entry += std::wcslen(entry) + 1)
    {
        entries.push_back(unravel::process::wide_to_utf8(entry));
    }
    if(block != nullptr)
    {
        FreeEnvironmentStringsW(block);
    }
#else
    for(char** entry = environ; entry != nullptr && *entry != nullptr; ++entry)
    {
        entries.emplace_back(*entry);
    }
#endif
    return entries;
}
} // namespace

auto merge_environment(const std::vector<std::string>& changes) -> std::vector<std::string>
{
    std::vector<std::string> names;
    names.reserve(changes.size());
    for(const auto& change : changes)
    {
        names.push_back(get_variable_name(change));
    }
    std::vector<std::string> merged;
    for(auto& entry : get_current_environment())
    {
        if(std::find(names.begin(), names.end(), get_variable_name(entry)) == names.end())
        {
            merged.push_back(std::move(entry));
        }
    }
    merged.insert(merged.end(), changes.begin(), changes.end());
    return merged;
}
} // namespace subprocess
