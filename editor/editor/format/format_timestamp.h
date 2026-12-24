#pragma once

#include <chrono>
#include <string>

namespace unravel
{

/// The local time of day, "14:03:22".
auto format_timestamp(std::chrono::system_clock::time_point time) -> std::string;

} // namespace unravel
