#pragma once

#include <hpp/string_view.hpp>

/// Names from outside, such as those in an archive, that become files on this computer.
namespace fs
{

/**
 * @brief Whether every system the engine runs on can hold a file or a folder of this name, and finds it again under
 * it: not empty, "." or "..", without control characters and <>:"/\|?*, no name Windows keeps for a device ("NUL",
 * "com1.txt"), and no dot or space at the end, which Windows drops.
 */
auto is_portable_file_name(hpp::string_view name) -> bool;

/**
 * @brief Whether a path stays inside the folder it is taken relative to, on every system the engine runs on: portable
 * names (is_portable_file_name) with one '/' between them, none at the start or the end.
 */
auto is_portable_relative_path(hpp::string_view path) -> bool;

} // namespace fs
