#include "restart.h"
#include "current_process.h"
#include "startup_arguments.h"

namespace unravel
{
namespace process
{

auto build_replacement_command_arguments(const std::vector<std::string>& application_arguments,
                                         std::uint32_t restart_count,
                                         bool include_restart_from_pid) -> std::vector<std::string>
{
    std::vector<std::string> arguments;
    arguments.reserve(application_arguments.size() + 4);
    arguments.push_back(get_executable_path());
    arguments.insert(arguments.end(), application_arguments.begin(), application_arguments.end());
    if(include_restart_from_pid)
    {
        arguments.emplace_back(std::string(RESTART_FROM_PID_PREFIX) +
                               std::to_string(get_current_process_id()));
    }
    arguments.emplace_back(RESTARTED_FLAG);
    arguments.emplace_back(std::string(RESTART_COUNT_PREFIX) + std::to_string(restart_count));
    return arguments;
}

} // namespace process
} // namespace unravel
