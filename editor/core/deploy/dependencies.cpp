#include "dependencies.h"

#include <binary_dependencies/binary_dependencies.h>
#include <logging/logging.h>

#include <algorithm>
#include <map>
#include <mutex>

namespace unravel::deployment
{
namespace
{
/// The size and write time of the executable and its libraries: a changed one makes a scan stale.
auto make_scan_stamp(const fs::path& executable, const std::vector<std::string>& dependencies) -> std::string
{
    std::string stamp;
    fs::error_code ec;
    const auto append = [&stamp, &ec](const fs::path& file)
    {
        stamp += fmt::format("{}:{}:{};",
                             file.generic_string(),
                             fs::file_size(file, ec),
                             fs::last_write_time(file, ec).time_since_epoch().count());
    };
    append(executable);
    std::for_each(dependencies.begin(), dependencies.end(), append);
    return stamp;
}
} // namespace

auto find_dependencies(const fs::path& executable) -> std::vector<std::string>
{
    struct scan
    {
        std::string stamp;
        std::vector<std::string> dependencies;
    };
    static std::mutex scans_mutex;
    static std::map<std::string, scan> scans;
    std::lock_guard<std::mutex> lock(scans_mutex);
    const auto found = scans.find(executable.string());
    if(found != scans.end() && found->second.stamp == make_scan_stamp(executable, found->second.dependencies))
    {
        return found->second.dependencies;
    }
    // A failed scan throws before anything is kept, so the next deploy scans again.
    auto dependencies = binary_dependencies::find_local_libraries(executable);
    scans[executable.string()] = {make_scan_stamp(executable, dependencies), dependencies};
    return dependencies;
}

} // namespace unravel::deployment
