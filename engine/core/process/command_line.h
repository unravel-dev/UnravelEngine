#pragma once

/**
 * @file command_line.h
 * @brief Command lines as Windows programs read them.
 */

#include <string>
#include <string_view>
#include <vector>

namespace unravel
{
namespace process
{

/**
 * @brief Quotes a single argument for Windows CreateProcess command lines.
 */
[[nodiscard]] auto quote_windows_argument(std::string_view argument) -> std::string;

/**
 * @brief Builds a writable Windows command line from an argv-style vector.
 */
[[nodiscard]] auto build_windows_command_line(const std::vector<std::string>& arguments) -> std::wstring;

} // namespace process
} // namespace unravel
