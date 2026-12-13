#pragma once

#include <engine/loading_screen.h>

#include <dotnetpp/dotnet_jit.h>

#include <string>

namespace unravel
{
/// What stops scripts from starting.
enum class dotnet_problem
{
    /// No released runtime of the target version or newer is installed where the start looks.
    no_runtime,
    /// A runtime of the target version or newer is installed, but it did not start.
    start_failed,
    /// The runtime started, but no SDK of the target version or newer brings a C# compiler.
    no_sdk,
};

/// What scripts need of .NET where they start.
enum class dotnet_requirement
{
    /// The SDK, which brings the C# compiler: the scripts are built from their sources.
    sdk,
    /// The runtime alone: the scripts run libraries built beforehand.
    runtime,
};

#if !DOTNETPP_BACKEND_MONO
/// Whether installs hold a released runtime of the target version's major or newer, which a start can take.
auto has_runtime_for(const dotnet::dotnet_installs& installs, const std::string& target_version) -> bool;

/**
 * @brief Why scripts cannot start, what is installed where the start looked, and the steps that install .NET
 *        on this platform.
 * @param installs What dotnet::find_dotnet_installs lists for the paths the start used.
 * @param target_version The .NET version (major.minor) scripts target.
 * @param started_runtime For no_sdk: the version of the runtime that started.
 */
auto make_dotnet_failure(dotnet_problem problem,
                         dotnet_requirement requirement,
                         const dotnet::dotnet_installs& installs,
                         const std::string& target_version,
                         const std::string& started_runtime = {}) -> loading_screen::failure;
#endif
} // namespace unravel
