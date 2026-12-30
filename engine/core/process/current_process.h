#pragma once

/**
 * @file current_process.h
 * @brief What the running process knows about itself.
 */

#include <cstdint>
#include <string>

namespace unravel
{
namespace process
{

/**
 * @brief The path of the running executable (UTF-8).
 *
 * Empty on Android and in the browser, where the application is no program of its own.
 */
[[nodiscard]] auto get_executable_path() -> std::string;

/**
 * @brief Returns the current process identifier.
 */
[[nodiscard]] auto get_current_process_id() -> std::uint64_t;

} // namespace process
} // namespace unravel
