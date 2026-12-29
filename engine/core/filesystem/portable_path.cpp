#include "portable_path.h"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <string>

namespace fs
{
namespace
{

constexpr hpp::string_view PORTABLE_FORBIDDEN_CHARACTERS = "<>:\"/\\|?*";
/// Characters below it are control characters.
constexpr unsigned char PORTABLE_FIRST_PRINTABLE = 0x20;
/// Names Windows keeps for devices, with or without an extension: a file named so is never written.
constexpr hpp::string_view PORTABLE_DEVICE_NAMES[] = {"CON",  "PRN",  "AUX",  "NUL",  "COM1", "COM2", "COM3", "COM4",
                                                      "COM5", "COM6", "COM7", "COM8", "COM9", "LPT1", "LPT2", "LPT3",
                                                      "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};

auto is_device_file_name(hpp::string_view name) -> bool
{
    std::string stem(name.substr(0, name.find('.')));
    std::transform(stem.begin(),
                   stem.end(),
                   stem.begin(),
                   [](char value)
                   {
                       return char(std::toupper(static_cast<unsigned char>(value)));
                   });
    return std::any_of(std::begin(PORTABLE_DEVICE_NAMES),
                       std::end(PORTABLE_DEVICE_NAMES),
                       [&stem](hpp::string_view device)
                       {
                           return device == hpp::string_view(stem);
                       });
}

} // namespace

auto is_portable_file_name(hpp::string_view name) -> bool
{
    // "." and ".." end in a dot too.
    if(name.empty() || name.back() == '.' || name.back() == ' ')
    {
        return false;
    }
    const bool has_forbidden_character =
        std::any_of(name.begin(),
                    name.end(),
                    [](char character)
                    {
                        return static_cast<unsigned char>(character) < PORTABLE_FIRST_PRINTABLE ||
                               PORTABLE_FORBIDDEN_CHARACTERS.find(character) != hpp::string_view::npos;
                    });
    return !has_forbidden_character && !is_device_file_name(name);
}

auto is_portable_relative_path(hpp::string_view path) -> bool
{
    while(true)
    {
        const auto separator = path.find('/');
        if(!is_portable_file_name(path.substr(0, separator)))
        {
            return false;
        }
        if(separator == hpp::string_view::npos)
        {
            return true;
        }
        path.remove_prefix(separator + 1);
    }
}

} // namespace fs
