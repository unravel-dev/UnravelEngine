#include "dotnet_install_help.h"

#if !DOTNETPP_BACKEND_MONO

#include <core/base/platform/config.hpp>
#include <filesystem/filesystem.h>
#include <logging/logging.h>

#include <hpp/optional.hpp>

#include <algorithm>
#include <cstdlib>
#include <vector>

namespace unravel
{
namespace dotnet_install_help_detail
{
namespace
{
/// Where the download page of a .NET version is, with its installers for every platform, before the version.
constexpr const char* DOTNET_DOWNLOAD_PAGES = "https://dotnet.microsoft.com/download/dotnet/";

/// The major of a version name ("10.0.1" -> 10); 0 when it does not start with a number.
auto get_major(const std::string& version) -> int
{
    return std::atoi(version.c_str());
}

auto is_preview(const std::string& version) -> bool
{
    return version.find('-') != std::string::npos;
}

/// Names in a list as people write it: "a", "a and b", "a, b and c".
auto join_as_list(const std::vector<std::string>& names) -> std::string
{
    std::string text;
    for(size_t i = 0; i < names.size(); ++i)
    {
        if(i > 0)
        {
            text += i + 1 == names.size() ? " and " : ", ";
        }
        text += names[i];
    }
    return text;
}

/// What the user installs: the SDK compiles scripts, the runtime runs them.
auto get_product_name(dotnet_user user, int major) -> std::string
{
    return fmt::format(".NET {} {}", major, user == dotnet_user::editor ? "SDK" : "Runtime");
}

auto get_app_name(dotnet_user user) -> const char*
{
    return user == dotnet_user::editor ? "editor" : "game";
}

/// The versions of installs in one dotnet root, oldest first.
struct root_installs
{
    std::vector<std::string> runtimes;
    std::vector<std::string> sdks;
};

/// The installs by root, in the order the roots are searched.
auto group_by_root(const dotnet::dotnet_installs& installs) -> std::vector<std::pair<std::string, root_installs>>
{
    std::vector<std::pair<std::string, root_installs>> groups;
    for(const auto& root : installs.roots)
    {
        groups.push_back({root, {}});
    }
    const auto find_group = [&groups](const std::string& root) -> root_installs&
    {
        auto it = std::find_if(groups.begin(),
                               groups.end(),
                               [&root](const auto& group)
                               {
                                   return group.first == root;
                               });
        if(it == groups.end())
        {
            groups.push_back({root, {}});
            return groups.back().second;
        }
        return it->second;
    };
    for(const auto& runtime : installs.runtimes)
    {
        find_group(runtime.dotnet_root).runtimes.push_back(runtime.version);
    }
    for(const auto& sdk : installs.sdks)
    {
        find_group(sdk.dotnet_root).sdks.push_back(sdk.version);
    }
    const auto by_version = [](const std::string& a, const std::string& b)
    {
        return get_major(a) != get_major(b) ? get_major(a) < get_major(b) : a < b;
    };
    for(auto& group : groups)
    {
        std::sort(group.second.runtimes.begin(), group.second.runtimes.end(), by_version);
        std::sort(group.second.sdks.begin(), group.second.sdks.end(), by_version);
    }
    return groups;
}

/// A line per dotnet root that holds anything; one line when none does.
auto describe_installs(dotnet_user user, const dotnet::dotnet_installs& installs) -> std::vector<std::string>
{
    std::vector<std::string> findings;
    if(!installs.dotnet_root_variable.empty())
    {
        findings.push_back(fmt::format("DOTNET_ROOT is set to {}, so the {} looks for .NET in that folder alone.",
                                       installs.dotnet_root_variable,
                                       get_app_name(user)));
    }
    bool has_any = false;
    for(const auto& [root, found] : group_by_root(installs))
    {
        const bool lists_sdks = user == dotnet_user::editor;
        if(found.runtimes.empty() && (!lists_sdks || found.sdks.empty()))
        {
            continue;
        }
        has_any = true;
        const auto runtimes = found.runtimes.empty() ? std::string("no runtime") : ".NET " + join_as_list(found.runtimes);
        if(!lists_sdks)
        {
            findings.push_back(fmt::format("{} has {}.", root, runtimes));
            continue;
        }
        const auto sdks = found.sdks.empty() ? std::string("no SDK") : "the SDK " + join_as_list(found.sdks);
        findings.push_back(fmt::format("{} has {} and {}.", root, runtimes, sdks));
    }
    if(!has_any)
    {
        findings.push_back(fmt::format("No .NET is installed in the folders the {} looks in.", get_app_name(user)));
    }
    return findings;
}

/// The released runtime of the target major or newer a start would take, the newest; empty when there is none.
auto find_usable_runtime(const dotnet::dotnet_installs& installs, int target_major) -> hpp::optional<dotnet::dotnet_install>
{
    hpp::optional<dotnet::dotnet_install> best;
    for(const auto& runtime : installs.runtimes)
    {
        if(is_preview(runtime.version) || get_major(runtime.version) < target_major)
        {
            continue;
        }
        if(!best || get_major(runtime.version) > get_major(best->version) ||
           (get_major(runtime.version) == get_major(best->version) && runtime.version > best->version))
        {
            best = runtime;
        }
    }
    return best;
}

auto make_title(dotnet_problem problem, dotnet_user user, int major) -> std::string
{
    if(problem == dotnet_problem::start_failed)
    {
        return fmt::format(".NET {} did not start", major);
    }
    return fmt::format("Scripts need the {}", get_product_name(user, major));
}

auto make_message(dotnet_problem problem,
                  dotnet_user user,
                  const dotnet::dotnet_installs& installs,
                  int major,
                  const std::string& started_runtime) -> std::string
{
    const auto product = get_product_name(user, major);
    switch(problem)
    {
        case dotnet_problem::start_failed:
        {
            const auto runtime = find_usable_runtime(installs, major);
            return fmt::format(".NET {} is installed in {}, but it did not start. The log says why, and installing the "
                               "{} again repairs an install that is broken.",
                               runtime ? runtime->version : std::to_string(major),
                               runtime ? runtime->dotnet_root : std::string("a folder the start searched"),
                               product);
        }
        case dotnet_problem::no_sdk:
            return fmt::format("The editor runs on .NET {}, but it compiles scripts with the {}, and no SDK of version {} "
                               "or newer is installed. A .NET runtime alone does not compile scripts.",
                               started_runtime,
                               product,
                               major);
        case dotnet_problem::no_runtime:
        default:
        {
            const auto uses = user == dotnet_user::editor ? fmt::format("The editor compiles and runs C# scripts with the {}", product)
                                                          : fmt::format("The game runs its C# scripts on .NET {}", major);
            if(installs.runtimes.empty())
            {
                return fmt::format("{}, and no .NET is installed where the {} looks.", uses, get_app_name(user));
            }
            const bool has_preview = std::any_of(installs.runtimes.begin(),
                                                 installs.runtimes.end(),
                                                 [major](const dotnet::dotnet_install& runtime)
                                                 {
                                                     return is_preview(runtime.version) && get_major(runtime.version) >= major;
                                                 });
            const bool has_older = std::any_of(installs.runtimes.begin(),
                                               installs.runtimes.end(),
                                               [major](const dotnet::dotnet_install& runtime)
                                               {
                                                   return get_major(runtime.version) < major;
                                               });
            if(has_preview)
            {
                return fmt::format("{}. The .NET installed here is {}, and the {} starts on released versions of .NET {} "
                                   "or newer only.",
                                   uses,
                                   has_older ? "older or a preview" : "a preview",
                                   get_app_name(user),
                                   major);
            }
            return fmt::format("{}. The .NET installed here is older, and the {} does not start on it.", uses, get_app_name(user));
        }
    }
}

#if UNRAVEL_PLATFORM_WINDOWS || UNRAVEL_PLATFORM_OSX
/// The step that points the start at the new install when DOTNET_ROOT holds it to another folder.
auto make_dotnet_root_step(const std::string& install_dir) -> loading_screen::fix_step
{
    loading_screen::fix_step step;
#if UNRAVEL_PLATFORM_WINDOWS
    step.text = fmt::format("DOTNET_ROOT is set and the search looks nowhere else: remove it from your environment "
                            "variables, or point it at {}. In PowerShell, this removes your own:",
                            install_dir);
    step.command = "[Environment]::SetEnvironmentVariable('DOTNET_ROOT', $null, 'User')";
#else
    step.text = fmt::format("DOTNET_ROOT is set and the search looks nowhere else: point it at {} in your shell "
                            "profile, or remove it there.",
                            install_dir);
#endif
    return step;
}
#endif

/// Steps that install the SDK (editor) or the runtime (game) of major and make the start find it.
auto make_steps(dotnet_problem problem, dotnet_user user, const dotnet::dotnet_installs& installs, int major)
    -> std::vector<loading_screen::fix_step>
{
    const auto product = get_product_name(user, major);
    const auto channel = fmt::format("{}.0", major);
    const auto download_page = DOTNET_DOWNLOAD_PAGES + channel;
    const bool has_dotnet_root = !installs.dotnet_root_variable.empty();
    const auto restart = fmt::format("Start the {} again.", get_app_name(user));
    std::vector<loading_screen::fix_step> steps;
#if UNRAVEL_PLATFORM_ANDROID || UNRAVEL_PLATFORM_IOS || UNRAVEL_PLATFORM_EMSCRIPTEN
    // The build carries its runtime: there is nothing for the player to install.
    (void)problem;
    (void)product;
    (void)restart;
    (void)download_page;
    (void)has_dotnet_root;
#elif UNRAVEL_PLATFORM_WINDOWS
    (void)problem;
    const char* package = user == dotnet_user::editor ? "SDK" : "Runtime";
    steps.push_back({.text = fmt::format("Install the {} with winget, in PowerShell or a command prompt.", product),
                     .command = fmt::format("winget install --id Microsoft.DotNet.{}.{} --exact", package, major)});
    steps.push_back({.text = fmt::format("Without winget, download the installer of the {} for Windows x64 and run it.", product),
                     .link = download_page});
    if(has_dotnet_root)
    {
        steps.push_back(make_dotnet_root_step("C:\\Program Files\\dotnet"));
    }
    steps.push_back({.text = restart});
#elif UNRAVEL_PLATFORM_OSX
    (void)problem;
    steps.push_back({.text = fmt::format("Download the installer of the {} for macOS, Arm64 on Apple silicon or x64 on "
                                         "Intel, and run it.",
                                         product),
                     .link = download_page});
    if(has_dotnet_root)
    {
        steps.push_back(make_dotnet_root_step("/usr/local/share/dotnet"));
    }
    steps.push_back({.text = restart});
#else
    // Microsoft's script that installs any .NET version into a folder, without root, on any Linux.
    constexpr const char* DOTNET_INSTALL_SCRIPT_URL = "https://dot.net/v1/dotnet-install.sh";
    (void)download_page;
    const auto runtime_only = user == dotnet_user::editor ? std::string{} : std::string(" --runtime dotnet");
    steps.push_back({.text = fmt::format("Install the {} into your home folder with Microsoft's install script. It "
                                         "needs no administrator rights and works on every distribution, Ubuntu 20.04 "
                                         "included.",
                                         product),
                     .command = fmt::format("curl -fsSL {} -o /tmp/dotnet-install.sh && bash /tmp/dotnet-install.sh "
                                            "--channel {}{} --install-dir \"$HOME/.dotnet\"",
                                            DOTNET_INSTALL_SCRIPT_URL,
                                            channel,
                                            runtime_only)});
    if(problem == dotnet_problem::start_failed)
    {
        steps.push_back({.text = "If the log names ICU, install the ICU library. On Debian and Ubuntu:",
                         .command = "sudo apt-get install -y libicu-dev"});
    }
    if(user == dotnet_user::editor || has_dotnet_root)
    {
        steps.push_back({.text = "Make it the .NET of your login, for the editor and every terminal:",
                         .command = "printf '%s\\n' 'export DOTNET_ROOT=\"$HOME/.dotnet\"' "
                                    "'export PATH=\"$DOTNET_ROOT:$PATH\"' >> ~/.profile"});
        steps.push_back({.text = fmt::format("Log out and back in, then start the {} again.", get_app_name(user))});
    }
    else
    {
        steps.push_back({.text = restart});
    }
#endif
    return steps;
}
} // namespace
} // namespace dotnet_install_help_detail

auto has_runtime_for(const dotnet::dotnet_installs& installs, const std::string& target_version) -> bool
{
    using namespace dotnet_install_help_detail;
    return find_usable_runtime(installs, get_major(target_version)).has_value();
}

auto make_dotnet_failure(dotnet_problem problem,
                         dotnet_user user,
                         const dotnet::dotnet_installs& installs,
                         const std::string& target_version,
                         const std::string& started_runtime) -> loading_screen::failure
{
    using namespace dotnet_install_help_detail;
    const int major = get_major(target_version);
    loading_screen::failure reason;
    reason.title = make_title(problem, user, major);
    reason.message = make_message(problem, user, installs, major, started_runtime);
    reason.findings = describe_installs(user, installs);
    reason.steps = make_steps(problem, user, installs, major);
    APPLOG_INFO("The .NET start searched: {}", fmt::join(installs.roots, ", "));
    return reason;
}
} // namespace unravel

#endif
