#pragma once

#include <filesystem/filesystem.h>

#include <string>
#include <vector>

namespace unravel::script_editor
{

/// What the words in braces of a script editor's arguments stand for.
struct open_request
{
    /// {file}: the script to open.
    fs::path file;
    /// {line}: the line to show, counted from 1; a smaller one opens the file at its first line.
    int line{1};
    /// {project}: the folder of the project.
    fs::path project;
    /// {workspace}: the project's workspace file for Visual Studio Code.
    fs::path workspace;
    /// {csproj}: the project's C# project file.
    fs::path csproj;
};

/**
 * @brief The command that opens a script, in UTF-8: the script editor, then its arguments.
 *
 * @param program The script editor, on macOS its application too. Empty: Visual Studio Code, where it is installed.
 * @param arguments What it starts with, split at the spaces, the words in braces replaced from @p request. Double
 * quotes keep a part with spaces together; a replaced path stays in the argument it stands in, whatever spaces or
 * quotes it has. Empty: what opens a file at a line in the program, known by its name (Visual Studio Code and the
 * editors made from it, Rider, Visual Studio, Sublime Text, Notepad++ and Zed), and the file alone in any other.
 * @return Empty when no program was named and Visual Studio Code is not installed.
 */
auto make_open_command(const fs::path& program, const std::string& arguments, const open_request& request)
    -> std::vector<std::string>;

} // namespace unravel::script_editor
