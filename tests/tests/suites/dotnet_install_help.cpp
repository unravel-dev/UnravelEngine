/*
 * Validation suite for what a start says when .NET stops scripts
 * (engine/engine/scripting/ecs/systems/dotnet_install_help.cpp).
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "dotnet install help"
 *
 * A start that finds no .NET it can run tells the user what it found and how to install the version scripts
 * target. This pins:
 *   - only a released runtime of the target's major or newer lets a start go on: an older one or a preview of a
 *     newer one does not;
 *   - the findings name each folder that holds something, with its runtimes and (when scripts need the SDK) its
 *     SDKs, oldest first, skip empty folders, and say so when nothing is installed or DOTNET_ROOT narrows the search;
 *   - the message tells an older install from a preview and from none, and names the runtime that started when
 *     only the SDK is missing;
 *   - the steps exist on desktop platforms, read as sentences, give something to run or open, and end by
 *     starting again; the steps for prebuilt scripts install the runtime, not the SDK;
 *   - the text form carries the numbered steps with their commands.
 */

#include "../tests.h"

#include <engine/scripting/ecs/systems/dotnet_install_help.h>

#include <core/base/platform/config.hpp>

#include <cstdio>
#include <string>

using namespace unravel;
using namespace unravel::test;

namespace
{

constexpr const char* TARGET_VERSION = "10.0";

auto contains(const std::string& text, const std::string& part) -> bool
{
    return text.find(part) != std::string::npos;
}

auto make_installs(const std::vector<std::string>& roots,
                   const std::vector<dotnet::dotnet_install>& runtimes,
                   const std::vector<dotnet::dotnet_install>& sdks) -> dotnet::dotnet_installs
{
    dotnet::dotnet_installs installs;
    installs.roots = roots;
    installs.runtimes = runtimes;
    installs.sdks = sdks;
    return installs;
}

/// Whether the steps read as sentences, give the user something to run or open, and end by starting again.
auto are_usable_steps(const std::vector<loading_screen::fix_step>& steps) -> bool
{
    bool has_action = false;
    for(const auto& step : steps)
    {
        const char last = step.text.empty() ? '\0' : step.text.back();
        if(last != '.' && last != ':')
        {
            return false;
        }
        has_action |= !step.command.empty() || !step.link.empty();
    }
    return has_action && !steps.empty() && contains(steps.back().text, "again");
}

void test_usable_runtime()
{
    std::printf("test_usable_runtime\n");
    check(!has_runtime_for(make_installs({"/a"}, {{"/a", "9.0.5"}, {"/a", "8.0.20"}}, {}), TARGET_VERSION),
          "an older runtime does not start scripts");
    check(!has_runtime_for(make_installs({"/a"}, {{"/a", "11.0.0-preview.1"}}, {}), TARGET_VERSION),
          "a preview of a newer major does not either");
    check(has_runtime_for(make_installs({"/a"}, {{"/a", "10.0.1"}}, {}), TARGET_VERSION), "the target's major does");
    check(has_runtime_for(make_installs({"/a"}, {{"/a", "11.0.2"}}, {}), TARGET_VERSION), "a newer released one does");
    check(!has_runtime_for(make_installs({}, {}, {}), TARGET_VERSION), "nothing installed starts nothing");
}

void test_older_install()
{
    std::printf("test_older_install\n");
    const auto installs = make_installs({"/opt/dotnet", "/home/user/.dotnet"},
                                        {{"/opt/dotnet", "9.0.5"}, {"/opt/dotnet", "8.0.20"}},
                                        {{"/opt/dotnet", "9.0.300"}});
    const auto reason =
        make_dotnet_failure(dotnet_problem::no_runtime, dotnet_requirement::sdk, installs, TARGET_VERSION);
    check(contains(reason.title, ".NET 10 SDK"), "the title names what to install: " + reason.title);
    check(contains(reason.message, "older"), "the message tells an older install from none: " + reason.message);
    check(reason.findings.size() == 1, "one finding for the one folder that holds something");
    const auto& finding = reason.findings.front();
    check(contains(finding, "/opt/dotnet") && contains(finding, "8.0.20 and 9.0.5") && contains(finding, "9.0.300"),
          "the finding names the folder, its runtimes oldest first and its SDK: " + finding);
    check(!contains(finding, ".dotnet"), "an empty folder is not listed");
#if UNRAVEL_PLATFORM_WINDOWS || UNRAVEL_PLATFORM_LINUX || UNRAVEL_PLATFORM_OSX
    check(are_usable_steps(reason.steps), "the steps read as sentences and end by starting again");
#endif
}

void test_preview_install()
{
    std::printf("test_preview_install\n");
    const auto installs = make_installs({"/a"}, {{"/a", "11.0.0-preview.1"}}, {});
    const auto reason =
        make_dotnet_failure(dotnet_problem::no_runtime, dotnet_requirement::sdk, installs, TARGET_VERSION);
    check(contains(reason.message, "preview") && !contains(reason.message, "older"),
          "a preview of a newer major is not called older: " + reason.message);
}

void test_nothing_installed()
{
    std::printf("test_nothing_installed\n");
    const auto reason = make_dotnet_failure(dotnet_problem::no_runtime,
                                            dotnet_requirement::sdk,
                                            make_installs({"/usr/share/dotnet"}, {}, {}),
                                            TARGET_VERSION);
    check(reason.findings.size() == 1 && contains(reason.findings.front(), "No .NET is installed"),
          "nothing found says so in one line");
    check(contains(reason.message, "no .NET is installed"), "and the message says no .NET is there: " + reason.message);
}

void test_dotnet_root()
{
    std::printf("test_dotnet_root\n");
    auto installs = make_installs({"/srv/old-dotnet"}, {{"/srv/old-dotnet", "9.0.5"}}, {});
    installs.dotnet_root_variable = "/srv/old-dotnet";
    const auto reason =
        make_dotnet_failure(dotnet_problem::no_runtime, dotnet_requirement::sdk, installs, TARGET_VERSION);
    check(!reason.findings.empty() && contains(reason.findings.front(), "DOTNET_ROOT") &&
              contains(reason.findings.front(), "/srv/old-dotnet"),
          "the first finding says DOTNET_ROOT narrows the search to its folder");
#if UNRAVEL_PLATFORM_WINDOWS || UNRAVEL_PLATFORM_LINUX || UNRAVEL_PLATFORM_OSX
    bool has_dotnet_root_step = false;
    for(const auto& step : reason.steps)
    {
        has_dotnet_root_step |= contains(step.text, "DOTNET_ROOT") || contains(step.command, "DOTNET_ROOT");
    }
    check(has_dotnet_root_step, "a step points DOTNET_ROOT at the new install");
#endif
}

void test_prebuilt_scripts_install_runtime()
{
    std::printf("test_prebuilt_scripts_install_runtime\n");
    const auto installs = make_installs({"/a"}, {{"/a", "9.0.5"}}, {{"/a", "9.0.300"}});
    const auto reason =
        make_dotnet_failure(dotnet_problem::no_runtime, dotnet_requirement::runtime, installs, TARGET_VERSION);
    check(contains(reason.title, ".NET 10 Runtime"), "prebuilt scripts need the runtime alone: " + reason.title);
    check(reason.findings.size() == 1 && !contains(reason.findings.front(), "SDK"), "and its findings list no SDK");
#if UNRAVEL_PLATFORM_WINDOWS || UNRAVEL_PLATFORM_LINUX || UNRAVEL_PLATFORM_OSX
    check(are_usable_steps(reason.steps), "its steps end by starting again");
    for(const auto& step : reason.steps)
    {
        check(!contains(step.text, "SDK") && !contains(step.command, "SDK"), "no step installs the SDK: " + step.text);
    }
#endif
}

void test_missing_sdk()
{
    std::printf("test_missing_sdk\n");
    const auto installs = make_installs({"/usr/lib/dotnet"}, {{"/usr/lib/dotnet", "10.0.3"}}, {});
    const auto reason =
        make_dotnet_failure(dotnet_problem::no_sdk, dotnet_requirement::sdk, installs, TARGET_VERSION, "10.0.3");
    check(contains(reason.message, "10.0.3") && contains(reason.message, "SDK"),
          "the message names the runtime that started and the SDK it lacks: " + reason.message);
    check(reason.findings.size() == 1 && contains(reason.findings.front(), "no SDK"),
          "the finding says the folder has no SDK: " + reason.findings.front());
}

void test_text_form()
{
    std::printf("test_text_form\n");
    loading_screen::failure reason;
    reason.message = "Scripts cannot start.";
    reason.findings = {"/a has .NET 9.0.5 and no SDK."};
    reason.steps = {{.text = "Install it:", .command = "install --now"}, {.text = "Start again."}};
    const auto text = to_text(reason);
    check(contains(text, "Scripts cannot start.") && contains(text, "/a has .NET 9.0.5"),
          "the text carries the message and the findings");
    check(contains(text, "1. Install it:\n   install --now") && contains(text, "2. Start again."),
          "and the numbered steps with their commands");
    check(to_text(loading_screen::failure{.message = "Plain."}) == "Plain.", "a message alone stays as it is");
}

void run_dotnet_install_help_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_usable_runtime());
    RUN_CASE(test_older_install());
    RUN_CASE(test_preview_install());
    RUN_CASE(test_nothing_installed());
    RUN_CASE(test_dotnet_root());
    RUN_CASE(test_prebuilt_scripts_install_runtime());
    RUN_CASE(test_missing_sdk());
    RUN_CASE(test_text_form());
}

} // namespace

REGISTER_TEST_SUITE("dotnet install help", run_dotnet_install_help_suite)
