#include "command_line.h"

#if defined(_WIN32)
#include "windows_helpers.h"
#endif

namespace unravel
{
namespace process
{

auto quote_windows_argument(std::string_view argument) -> std::string
{
    // Follow Windows CommandLineToArgvW rules used by CreateProcess.
    const bool needs_quotes =
        argument.empty() || argument.find_first_of(" \t\"") != std::string_view::npos;
    if(!needs_quotes)
    {
        return std::string(argument);
    }
    std::string result;
    result.reserve(argument.size() + 2);
    result.push_back('"');
    std::size_t backslash_count = 0;
    for(char ch : argument)
    {
        if(ch == '\\')
        {
            ++backslash_count;
            continue;
        }
        if(ch == '"')
        {
            result.append(backslash_count * 2 + 1, '\\');
            result.push_back('"');
            backslash_count = 0;
            continue;
        }
        if(backslash_count > 0)
        {
            result.append(backslash_count, '\\');
            backslash_count = 0;
        }
        result.push_back(ch);
    }
    if(backslash_count > 0)
    {
        result.append(backslash_count * 2, '\\');
    }
    result.push_back('"');
    return result;
}

auto build_windows_command_line(const std::vector<std::string>& arguments) -> std::wstring
{
    std::string utf8;
    for(std::size_t i = 0; i < arguments.size(); ++i)
    {
        if(i > 0)
        {
            utf8.push_back(' ');
        }
        utf8 += quote_windows_argument(arguments[i]);
    }
#if defined(_WIN32)
    return utf8_to_wide(utf8);
#else
    return std::wstring(utf8.begin(), utf8.end());
#endif
}

} // namespace process
} // namespace unravel
