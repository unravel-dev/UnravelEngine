#include "script_editor_command.h"

#include <base/platform/config.hpp>
#include <string_utils/utils.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <sstream>
#include <utility>

namespace unravel::script_editor
{
namespace
{
constexpr const char* WORKSPACE_ARGUMENTS = "{workspace} -g {file}:{line}";
constexpr const char* PROJECT_ARGUMENTS = "{project} {file}:{line}";
constexpr const char* FILE_ARGUMENTS = "{file}";

/// How a program is told to open a file at a line, by its name (find_known_name).
struct known_program
{
    const char* name;
    const char* arguments;
};

constexpr std::array<known_program, 13> KNOWN_PROGRAMS = {{
    {"code", WORKSPACE_ARGUMENTS},
    {"vscode", WORKSPACE_ARGUMENTS},
    // The executable inside the application bundle of Visual Studio Code on macOS.
    {"electron", WORKSPACE_ARGUMENTS},
    {"codium", WORKSPACE_ARGUMENTS},
    {"vscodium", WORKSPACE_ARGUMENTS},
    {"cursor", WORKSPACE_ARGUMENTS},
    {"windsurf", WORKSPACE_ARGUMENTS},
    {"rider", "{csproj} --line {line} {file}"},
    {"devenv", "/Edit {file}"},
    {"subl", PROJECT_ARGUMENTS},
    {"sublime", PROJECT_ARGUMENTS},
    {"notepad++", "-n{line} {file}"},
    {"zed", PROJECT_ARGUMENTS},
}};

/// The known program whose name the text starts with, nothing but what a file adds to it following: "code" of
/// "code - insiders.exe", "rider" of "rider64.exe". Null for any other.
auto find_known_name(const std::string& text) -> const known_program*
{
    const auto end = std::find_if(text.begin(),
                                  text.end(),
                                  [](char symbol)
                                  {
                                      return (symbol < 'a' || symbol > 'z') && symbol != '+';
                                  });
    const std::string name(text.begin(), end);
    const auto known = std::find_if(KNOWN_PROGRAMS.begin(),
                                    KNOWN_PROGRAMS.end(),
                                    [&](const known_program& program)
                                    {
                                        return name == program.name;
                                    });
    return known != KNOWN_PROGRAMS.end() ? &*known : nullptr;
}

/// The known program at the path; null for any other.
auto find_known_program(const fs::path& executable) -> const known_program*
{
    const auto file = string_utils::to_lower(fs::to_utf8_string(executable.filename()));
    const auto* known = find_known_name(file);
    // Flatpak puts the program's name last: "com.visualstudio.code".
    return known != nullptr ? known : find_known_name(file.substr(file.rfind('.') + 1));
}

/// The program to start for the one named: an application of macOS is a folder that holds its programs, of which a
/// known one goes first.
auto resolve_application(const fs::path& named) -> fs::path
{
    // The file dialog of macOS ends the path of an application with a slash.
    const fs::path program = named.has_filename() ? named : named.parent_path();
    if(program.extension() != ".app")
    {
        return program;
    }
    fs::path found;
    fs::error_code err;
    for(fs::directory_iterator entry(program / "Contents" / "MacOS", err), end; !err && entry != end;
        entry.increment(err))
    {
        if(found.empty() || find_known_program(entry->path()) != nullptr)
        {
            found = entry->path();
        }
    }
    return found.empty() ? program : found;
}

/// The folder an environment variable names, or @p child in it; empty when the variable is not set.
auto get_environment_folder(const char* variable, const fs::path& child = {}) -> fs::path
{
    const char* folder = std::getenv(variable);
    return folder != nullptr ? fs::path(folder) / child : fs::path{};
}

auto get_path_folders() -> std::vector<fs::path>
{
#if UNRAVEL_PLATFORM_WINDOWS
    constexpr char SEPARATOR = ';';
#else
    constexpr char SEPARATOR = ':';
#endif
    const char* path = std::getenv("PATH");
    std::istringstream stream(path != nullptr ? path : "");
    std::vector<fs::path> folders;
    for(std::string folder; std::getline(stream, folder, SEPARATOR);)
    {
        if(!folder.empty())
        {
            folders.emplace_back(folder);
        }
    }
    return folders;
}

/// The Visual Studio Code installed here: where its installers put it, then what PATH leads to. Empty when there is
/// none.
auto find_visual_studio_code() -> fs::path
{
    std::vector<fs::path> folders;
#if UNRAVEL_PLATFORM_WINDOWS
    folders = {get_environment_folder("ProgramFiles", "Microsoft VS Code"),
               get_environment_folder("ProgramFiles(x86)", "Microsoft VS Code"),
               get_environment_folder("LOCALAPPDATA", "Programs/Microsoft VS Code")};
    for(const auto& folder : get_path_folders())
    {
        // Its installer puts the "bin" folder beside the program on PATH.
        folders.push_back(folder);
        folders.push_back(folder.parent_path());
    }
    const std::vector<const char*> names = {"Code.exe", "Code - Insiders.exe"};
#else
#if UNRAVEL_PLATFORM_OSX
    for(const auto& application : {fs::path("/Applications/Visual Studio Code.app"),
                                   fs::path("/Applications/Visual Studio Code - Insiders.app"),
                                   get_environment_folder("HOME", "Applications/Visual Studio Code.app")})
    {
        fs::error_code err;
        if(fs::exists(application, err))
        {
            return application;
        }
    }
    folders = get_path_folders();
    folders.emplace_back("/usr/local/bin");
    folders.emplace_back("/usr/bin");
#else
    folders = get_path_folders();
    for(const char* folder : {"/usr/bin",
                              "/usr/share/code/bin",
                              "/usr/share/code-insiders/bin",
                              "/usr/local/share/code/bin",
                              "/opt/visual-studio-code/bin",
                              "/var/lib/flatpak/app/com.visualstudio.code/current/active/files/bin"})
    {
        folders.emplace_back(folder);
    }
#endif
    const std::vector<const char*> names = {"code", "code-insiders"};
#endif
    for(const auto& folder : folders)
    {
        for(const char* name : names)
        {
            auto program = folder / name;
            if(!folder.empty() && fs::is_executable(program))
            {
                return program.make_preferred();
            }
        }
    }
    return {};
}

auto split_arguments(const std::string& arguments) -> std::vector<std::string>
{
    std::vector<std::string> parts;
    std::string part;
    bool is_quoted = false;
    bool has_part = false;
    for(const char symbol : arguments)
    {
        if(symbol == '"')
        {
            is_quoted = !is_quoted;
            has_part = true;
        }
        else if(symbol == ' ' && !is_quoted)
        {
            if(has_part)
            {
                parts.push_back(std::exchange(part, {}));
            }
            has_part = false;
        }
        else
        {
            part += symbol;
            has_part = true;
        }
    }
    if(has_part)
    {
        parts.push_back(std::move(part));
    }
    return parts;
}

/// @p text with the words in braces replaced in one pass, so a path that holds such a word itself stays as it is.
auto replace_words(const std::string& text, const std::vector<std::pair<std::string, std::string>>& words) -> std::string
{
    std::string result;
    for(std::size_t index = 0; index < text.size();)
    {
        const auto word = std::find_if(words.begin(),
                                       words.end(),
                                       [&](const auto& entry)
                                       {
                                           return text.compare(index, entry.first.size(), entry.first) == 0;
                                       });
        if(word == words.end())
        {
            result += text[index++];
            continue;
        }
        result += word->second;
        index += word->first.size();
    }
    return result;
}
} // namespace

auto make_open_command(const fs::path& program, const std::string& arguments, const open_request& request)
    -> std::vector<std::string>
{
    const fs::path executable = resolve_application(program.empty() ? find_visual_studio_code() : program);
    if(executable.empty())
    {
        return {};
    }
    const auto* known = find_known_program(executable);
    const std::string defaults = known != nullptr ? known->arguments : FILE_ARGUMENTS;
    const std::vector<std::pair<std::string, std::string>> words = {
        {"{file}", fs::to_utf8_string(request.file)},
        {"{line}", std::to_string(std::max(request.line, 1))},
        {"{project}", fs::to_utf8_string(request.project)},
        {"{workspace}", fs::to_utf8_string(request.workspace)},
        {"{csproj}", fs::to_utf8_string(request.csproj)},
    };
    std::vector<std::string> command = {fs::to_utf8_string(executable)};
    for(const auto& part : split_arguments(arguments.empty() ? defaults : arguments))
    {
        command.push_back(replace_words(part, words));
    }
    return command;
}

} // namespace unravel::script_editor
