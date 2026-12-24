/*
 * Validation suite for the command line a script opens with (editor/core/script_editor).
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "script editor"
 *
 * The user names a program and may write its arguments. This pins:
 *   - a known program gets the arguments that open a file at a line, whatever its file's name adds to its own; an
 *     unknown one gets the file alone;
 *   - the words in braces are replaced once, inside the argument they stand in, so a path with spaces, quotes or
 *     braces stays one argument;
 *   - double quotes keep an argument with spaces together, and one between them can be empty;
 *   - an application of macOS, a folder, starts the program inside it.
 */

#include "../tests.h"

#include <script_editor/script_editor_command.h>

#include <fstream>
#include <string>
#include <vector>

using namespace unravel::test;

namespace
{

using namespace unravel::script_editor;

auto make_request() -> open_request
{
    return {fs::path("game/my scripts/Player.cs"),
            12,
            fs::path("game"),
            fs::path("game/my.code-workspace"),
            fs::path("game/my.csproj")};
}

/// The arguments @p program starts with, each in brackets; it goes first in the command.
auto open_with(const std::string& program,
               const std::string& arguments = {},
               const open_request& request = make_request()) -> std::string
{
    const auto command = make_open_command(fs::path(program), arguments, request);
    check(!command.empty() && command.front() == program, program + " goes first in its command");
    std::string text;
    for(std::size_t index = 1; index < command.size(); ++index)
    {
        text += "[" + command[index] + "]";
    }
    return text;
}

void test_known_programs()
{
    const std::string workspace = "[game/my.code-workspace][-g][game/my scripts/Player.cs:12]";
    const std::string project = "[game][game/my scripts/Player.cs:12]";
    check_eq(open_with("bin/Code.exe"), workspace, "Visual Studio Code gets the workspace");
    check_eq(open_with("bin/Code - Insiders.exe"), workspace, "so does its Insiders build");
    check_eq(open_with("/usr/bin/code-insiders"), workspace, "on Linux too");
    check_eq(open_with("/var/lib/flatpak/exports/bin/com.visualstudio.code"), workspace, "and from Flatpak");
    check_eq(open_with("bin/Cursor.exe"), workspace, "an editor made from it gets the same");
    const std::string rider = "[game/my.csproj][--line][12][game/my scripts/Player.cs]";
    check_eq(open_with("bin/rider64.exe"), rider, "Rider gets the C# project, then the line and the file");
    check_eq(open_with("bin/rider.sh"), rider, "as a script too");
    check_eq(open_with("bin/devenv.exe"), "[/Edit][game/my scripts/Player.cs]", "Visual Studio takes no line");
    check_eq(open_with("bin/sublime_text.exe"), project, "Sublime Text gets the project's folder");
    check_eq(open_with("/usr/bin/subl"), project, "by its short name too");
    check_eq(open_with("bin/notepad++.exe"), "[-n12][game/my scripts/Player.cs]", "Notepad++ gets the line");
}

void test_unknown_programs()
{
    const std::string file = "[game/my scripts/Player.cs]";
    check_eq(open_with("bin/notepad.exe"), file, "an unknown program gets the file alone");
    check_eq(open_with("bin/codeblocks.exe"), file, "a name that only starts like a known one is unknown");
}

void test_written_arguments()
{
    check_eq(open_with("bin/Code.exe", "+{line} {file}"),
             "[+12][game/my scripts/Player.cs]",
             "written arguments go before a known program's, and a path with spaces is one without quotes");
    check_eq(open_with("vi", "  --a   \"b c\"  "), "[--a][b c]", "spaces split, quotes keep together");
    check_eq(open_with("vi", "--at=\"{file}\":{line} \"\""),
             "[--at=game/my scripts/Player.cs:12][]",
             "quotes inside an argument join it, and an empty argument stays");
    check_eq(open_with("vi", "{column} {project}"), "[{column}][game]", "an unknown word stays");
}

void test_replaced_once()
{
    auto request = make_request();
    request.file = fs::path("a{line}\"b.cs");
    request.line = 0;
    check_eq(open_with("vi", "{file}:{line}", request),
             "[a{line}\"b.cs:1]",
             "a path that holds a word or a quote stays as it is, and line 0 is the first");
}

void test_applications()
{
    const fs::path root = temp_path("script_editor");
    const fs::path application = root / "Some Editor.app";
    const fs::path programs = application / "Contents" / "MacOS";
    fs::create_directories(programs);
    for(const char* name : {"cli", "zed", "zz"})
    {
        std::ofstream(programs / name) << name;
    }
    auto command = make_open_command(application, {}, make_request());
    check(command.size() == 3 && fs::path(command.front()) == programs / "zed",
          "an application starts the program in it that is known");
    command = make_open_command(application / "", {}, make_request());
    check(command.size() == 3 && fs::path(command.front()) == programs / "zed", "so does one named with a slash");
    fs::remove_all(programs);
    command = make_open_command(application, {}, make_request());
    check(command.size() == 2 && fs::path(command.front()) == application, "one without programs stays as named");
    fs::remove_all(root);
}

void run_script_editor_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_known_programs());
    RUN_CASE(test_unknown_programs());
    RUN_CASE(test_written_arguments());
    RUN_CASE(test_replaced_once());
    RUN_CASE(test_applications());
}

} // namespace

REGISTER_TEST_SUITE("script editor", run_script_editor_suite)
