#include "format_timestamp.h"

#include <ctime>
#include <iomanip>
#include <sstream>

namespace unravel
{

auto format_timestamp(std::chrono::system_clock::time_point time) -> std::string
{
    const auto seconds = std::chrono::system_clock::to_time_t(time);
    std::tm local_time{};
#ifdef _WIN32
    localtime_s(&local_time, &seconds);
#else
    localtime_r(&seconds, &local_time);
#endif
    std::ostringstream text;
    text << std::put_time(&local_time, "%H:%M:%S");
    return text.str();
}

} // namespace unravel
