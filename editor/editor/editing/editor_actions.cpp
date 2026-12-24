#include "editor_actions.h"
#include "entity_inspect.h"
#include "engine/scripting/script.h"
#include "engine/ui/ui_tree.h"
#include "threadpp/thread.h"

#include <asset_compiler/asset_manifest.h>
#include <asset_compiler/audio_compression.h>
#include <asset_compiler/texture_target.h>
#include <editor/assets/asset_actions.h>
#include <editor/assets/asset_watcher.h>
#include <editor/assets/browser_asset_types.h>
#include <editor/deploy/deploy_pipeline.h>
#include <editor/editing/prefab_bake.h>
#include <editor/editing/actions/composite_action.h>
#include <editor/editing/actions/entity_actions.h>
#include <editor/editing/animation_preview.h>
#include <editor/editing/create_scene_modal.h>
#include <editor/editing/editing_manager.h>
#include <editor/hub/hub.h>
#include <editor/hub/panels/animation_panel/animation_panel.h>
#include <editor/hub/panels/content_browser_panel/content_browser_panel.h>
#include <editor/hub/panels/console_log_panel/console_log_panel.h>
#include <editor/hub/panels/inspector_panel/inspectors/inspectors.h>
#include <editor/hub/panels/material_graph_panel/material_graph_panel.h>
#include <editor/imgui/integration/imgui_messagebox.h>
#include <editor/imgui/integration/imgui_notify.h>
#include <editor/scripting/editor_script_system.h>
#include <editor/system/project_manager.h>
#include <editor/system/project_thumbnail.h>
#include <engine/assets/asset_dependency_graph.h>
#include <engine/assets/asset_manager.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/assets/impl/asset_reader.h>
#include <engine/assets/impl/asset_writer.h>
#include <engine/defaults/defaults.h>
#include <engine/ecs/ecs.h>
#include <engine/ecs/components/prefab_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/prefab.h>
#include <engine/engine.h>
#include <engine/events.h>
#include <engine/play_mode.h>
#include <engine/meta/assets/asset_database.hpp>
#include <engine/meta/assets/asset_importer_meta.hpp>
#include <engine/meta/ecs/entity.hpp>
#include <engine/rendering/material.h>
#include <engine/rendering/material_graph/graph_material.h>
#include <engine/rendering/material_graph/material_graph_texture_use.h>
#include <engine/rendering/material_graph/standard_material.h>
#include <engine/rendering/mesh.h>
#include <engine/meta/rendering/mesh_shape.hpp>
#include <engine/rendering/font.h>
#include <engine/animation/animation.h>
#include <engine/audio/audio_clip.h>
#include <engine/video/video_clip.h>
#include <engine/physics/physics_material.h>
#include <engine/foliage/foliage_store.h>
#include <engine/foliage/foliage_type.h>
#include <engine/physics/destruction/destructible.h>
#include <engine/physics/ecs/components/destructible_component.h>
#include <engine/animation/animation_controller.h>
#include <engine/ui/style_sheet.h>
#include <engine/scripting/ecs/systems/script_system.h>
#include <engine/rendering/ecs/systems/reflection_probe_system.h>
#include <engine/rendering/ecs/components/camera_component.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/ecs/components/post_process_material_component.h>
#include <engine/rendering/ecs/components/volume_component.h>
#include <engine/rendering/ecs/components/reflection_probe_component.h>
#include <engine/rendering/renderer.h>
#include <engine/ecs/scene.h>
#include <engine/saves/preferences.h>
#include <engine/saves/save_slots.h>
#include <filedialog/filedialog.h>
#include <filesystem/filesystem.h>
#include <ospp/message_box.h>
#include <filesystem/watcher.h>
#include <subprocess/subprocess.hpp>


#include <base/platform/config.hpp>
#include <hpp/string_view.hpp>
#include <string_utils/utils.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <memory>
#include <set>

namespace unravel
{

namespace
{
constexpr int SCENE_SAVE_ERROR_TOAST_MILLISECONDS = 6000;

auto get_vscode_executable() -> fs::path
{
    fs::path executablePath;

#if UNRAVEL_PLATFORM_WINDOWS
    // Windows implementation
    try
    {
        // Common installation paths
        std::vector<fs::path> possiblePaths = {"C:\\Program Files\\Microsoft VS Code\\Code.exe",
                                               "C:\\Program Files (x86)\\Microsoft VS Code\\Code.exe",
                                               fs::path(std::getenv("LOCALAPPDATA")) / "Programs" /
                                                   "Microsoft VS Code" / "Code.exe"};

        for(const auto& path : possiblePaths)
        {
            if(fs::exists(path))
            {
                executablePath = path;
                break;
            }
        }

        if(executablePath.empty())
        {
            // Search for Code.exe in the PATH environment variable
            const char* pathEnv = std::getenv("PATH");
            if(pathEnv)
            {
                std::string pathEnvStr(pathEnv);
                std::stringstream ss(pathEnvStr);
                std::string token;
                while(std::getline(ss, token, ';'))
                {
                    fs::path codePath = fs::path(token) / "Code.exe";
                    if(fs::exists(codePath))
                    {
                        executablePath = codePath;
                        break;
                    }
                }
            }

            // If still not found, perform a recursive search in Program Files
            if(executablePath.empty())
            {
                std::vector<fs::path> directoriesToSearch = {"C:\\Program Files",
                                                             "C:\\Program Files (x86)",
                                                             fs::path(std::getenv("LOCALAPPDATA")) / "Programs"};

                for(const auto& dir : directoriesToSearch)
                {
                    try
                    {
                        for(const auto& entry : fs::recursive_directory_iterator(dir))
                        {
                            if(entry.is_regular_file() && entry.path().filename() == "Code.exe")
                            {
                                executablePath = entry.path();
                                break;
                            }
                        }
                        if(!executablePath.empty())
                        {
                            break;
                        }
                    }
                    catch(const fs::filesystem_error&)
                    {
                        continue;
                    }
                }
            }
        }
    }
    catch(const std::exception& e)
    {
        std::cerr << "Error finding VSCode executable path on Windows: " << e.what() << std::endl;
    }

#elif UNRAVEL_PLATFORM_OSX
    // macOS implementation
    try
    {
        // Common application bundle paths
        std::vector<fs::path> possibleAppPaths = {"/Applications/Visual Studio Code.app",
                                                  "/Applications/Visual Studio Code - Insiders.app",
                                                  fs::path(std::getenv("HOME")) / "Applications" /
                                                      "Visual Studio Code.app"};

        for(const auto& appPath : possibleAppPaths)
        {
            if(fs::exists(appPath))
            {
                // The executable is inside the app bundle
                fs::path codeExecutable = appPath / "Contents" / "MacOS" / "Electron";
                if(fs::exists(codeExecutable))
                {
                    executablePath = codeExecutable;
                    break;
                }
            }
        }

        if(executablePath.empty())
        {
            // Search for 'code' in /usr/local/bin or /usr/bin
            std::vector<fs::path> possibleLinks = {"/usr/local/bin/code", "/usr/bin/code"};
            for(const auto& linkPath : possibleLinks)
            {
                if(fs::exists(linkPath))
                {
                    // Resolve symlink
                    executablePath = fs::canonical(linkPath);
                    break;
                }
            }
        }

        if(executablePath.empty())
        {
            // Search in PATH environment variable
            const char* pathEnv = std::getenv("PATH");
            if(pathEnv)
            {
                std::string pathEnvStr(pathEnv);
                std::stringstream ss(pathEnvStr);
                std::string token;
                while(std::getline(ss, token, ':'))
                {
                    fs::path codePath = fs::path(token) / "code";
                    if(fs::exists(codePath))
                    {
                        executablePath = fs::canonical(codePath);
                        break;
                    }
                }
            }
        }
    }
    catch(const std::exception& e)
    {
        std::cerr << "Error finding VSCode executable path on macOS: " << e.what() << std::endl;
    }

#elif UNRAVEL_PLATFORM_LINUX
    // Linux implementation
    try
    {
        // Search for 'code' executable in PATH
        const char* pathEnv = std::getenv("PATH");
        if(pathEnv)
        {
            std::string pathEnvStr(pathEnv);
            std::stringstream ss(pathEnvStr);
            std::string token;
            while(std::getline(ss, token, ':'))
            {
                fs::path codePath = fs::path(token) / "code";
                if(fs::exists(codePath) && fs::is_regular_file(codePath))
                {
                    // Resolve symlink if necessary
                    executablePath = fs::canonical(codePath);
                    break;
                }
            }
        }

        if(executablePath.empty())
        {
            // Check common installation directories
            std::vector<fs::path> possiblePaths = {
                "/usr/bin/code",
                "/bin/code",
                "/sbin/code",
                "/usr/share/code/bin/code",
                "/usr/share/code-insiders/bin/code",
                "/usr/local/share/code/bin/code",
                "/opt/visual-studio-code/bin/code",
                "/var/lib/flatpak/app/com.visualstudio.code/current/active/files/bin/code",
                fs::path(std::getenv("HOME")) / ".vscode" / "bin" / "code"};

            for(const auto& path : possiblePaths)
            {
                if(fs::exists(path))
                {
                    executablePath = path;
                    break;
                }
            }
        }
    }
    catch(const std::exception& e)
    {
        std::cerr << "Error finding VSCode executable path on Linux: " << e.what() << std::endl;
    }

#else
#error "Unsupported operating system."
#endif

    return executablePath;
}

void remove_extensions(std::vector<std::vector<std::string>>& resourceExtensions,
                       const std::vector<std::string>& extsToRemove)
{
    // Convert extsToRemove to a set of lowercase strings
    std::unordered_set<std::string> extsToRemoveSet;
    for(const auto& ext : extsToRemove)
    {
        extsToRemoveSet.insert(string_utils::to_lower(ext));
    }

    for(auto outerIt = resourceExtensions.begin(); outerIt != resourceExtensions.end();)
    {
        std::vector<std::string>& innerVec = *outerIt;

        innerVec.erase(std::remove_if(innerVec.begin(),
                                      innerVec.end(),
                                      [&extsToRemoveSet](const std::string& ext)
                                      {
                                          return extsToRemoveSet.find(string_utils::to_lower(ext)) !=
                                                 extsToRemoveSet.end();
                                      }),
                       innerVec.end());

        if(innerVec.empty())
        {
            outerIt = resourceExtensions.erase(outerIt);
        }
        else
        {
            ++outerIt;
        }
    }
}
void generate_workspace_file(const std::string& file_path,
                             const std::vector<std::vector<std::string>>& exclude_extensions,
                             const editor_settings& settings)
{
    // Start constructing the JSON content
    std::ostringstream json_stream;

    json_stream << "{\n";
    json_stream << "    \"folders\": [\n";
    json_stream << "        {\n";
    json_stream << "            \"path\": \"..\"\n";
    json_stream << "        }\n";
    json_stream << "    ],\n";
    json_stream << "    \"settings\": {\n";
    json_stream << "        \"dotnet.preferCSharpExtension\": false,\n";
    json_stream << "        \"files.exclude\": {\n";
    json_stream << "            \"**/.git\": true,\n";
    json_stream << "            \"**/.svn\": true";

    // Add the exclude patterns from the provided extensions
    for(const auto& extensions : exclude_extensions)
    {
        for(const auto& ext : extensions)
        {
            // Escape any special characters in the extension if necessary

            // Create the pattern to exclude files with the given extension
            std::string pattern = "**/*" + ext;

            // Add a comma before each new entry
            json_stream << ",\n";
            json_stream << "            \"" << pattern << "\": true";
        }
    }

    // Close the files.exclude object and add files.associations
    json_stream << "\n";
    json_stream << "        },\n"; // End of "files.exclude"
    json_stream << "        \"files.associations\": {\n";
    json_stream << "            \"*.rcss\": \"css\",\n";
    json_stream << "            \"*.rhtml\": \"html\"\n";
    json_stream << "        }\n";
    json_stream << "    }\n";     // End of "settings"

    // Add the "extensions" section
    json_stream << ",\n";
    json_stream << "    \"extensions\": {\n";
    json_stream << "        \"recommendations\": [\n";
#if DOTNETPP_BACKEND_MONO
    json_stream << "             \"ms-vscode.mono-debug\",\n";
#endif
    json_stream << "             \"ms-dotnettools.csharp\"\n";
    json_stream << "        ]\n";
    json_stream << "    }\n";

    // Add the "launch" section
    json_stream << ",\n";
    json_stream << "    \"launch\": {\n";
    json_stream << "        \"version\": \"0.2.0\",\n";
    json_stream << "        \"configurations\": [\n";
#if DOTNETPP_BACKEND_MONO
    json_stream << "            {\n";
    json_stream << "                \"name\": \"Attach to Mono\",\n";
    json_stream << "                \"request\": \"attach\",\n";
    json_stream << "                \"type\": \"mono\",\n";
    json_stream << "                \"address\": \"" << settings.debugger.ip << "\",\n";
    json_stream << "                \"port\": " << settings.debugger.port << "\n";
    json_stream << "            }\n";
#else
    (void)settings;
    json_stream << "            {\n";
    json_stream << "                \"name\": \"Attach to " << EDITOR_NAME << "\",\n";
    json_stream << "                \"type\": \"coreclr\",\n";
    json_stream << "                \"request\": \"attach\",\n";
    json_stream << "                \"processName\": \"" << EDITOR_NAME << "\"\n";
    json_stream << "            },\n";
    json_stream << "            {\n";
    json_stream << "                \"name\": \".NET Core Attach\",\n";
    json_stream << "                \"type\": \"coreclr\",\n";
    json_stream << "                \"request\": \"attach\"\n";
    json_stream << "            }\n";
#endif
    json_stream << "        ]\n";
    json_stream << "    }\n";

    // Close the JSON object
    json_stream << "}";

    // Write the JSON string to a file
    std::ofstream file(file_path);
    if(file.is_open())
    {
        file << json_stream.str();
    }

    APPLOG_TRACE("Workspace {}", file_path);
}

namespace
{

auto collect_csharp_sources(const fs::path& source_directory, std::vector<fs::path>& out_sources) -> bool
{
    fs::error_code ec;
    const fs::recursive_directory_iterator end;
    fs::recursive_directory_iterator it(source_directory, ec);
    if(ec)
    {
        APPLOG_ERROR("Failed to iterate source directory {}: {}", source_directory.string(), ec.message());
        return false;
    }
    while(it != end)
    {
        const fs::path current_path = it->path();
        const bool is_regular = it->is_regular_file(ec);
        if(ec)
        {
            APPLOG_ERROR("Failed to query {}: {}", current_path.string(), ec.message());
            return false;
        }
        if(is_regular && current_path.extension() == ".cs")
        {
            out_sources.push_back(current_path);
        }
        it.increment(ec);
        if(ec)
        {
            APPLOG_ERROR("Failed while iterating {}: {}", source_directory.string(), ec.message());
            return false;
        }
    }
    return true;
}

auto validate_csproj_inputs(const fs::path& source_directory,
                            const std::vector<fs::path>& external_dll_paths,
                            const fs::path& output_directory) -> bool
{
    fs::error_code ec;
    fs::create_directories(output_directory, ec);
    if(ec)
    {
        APPLOG_ERROR("Failed to create output directory {}: {}", output_directory.string(), ec.message());
        return false;
    }
    if(!fs::exists(source_directory, ec) || !fs::is_directory(source_directory, ec))
    {
        APPLOG_ERROR("Source directory does not exist or is not a directory: {}", source_directory.string());
        return false;
    }
    for(const auto& dll_path : external_dll_paths)
    {
        if(!fs::exists(dll_path, ec) || !fs::is_regular_file(dll_path, ec))
        {
            APPLOG_ERROR("External DLL does not exist or is not a file: {}", dll_path.string());
            return false;
        }
    }
    return true;
}

auto write_csproj_file(const fs::path& csproj_path, const std::string& csproj_content) -> bool
{
    std::ofstream csproj_file(csproj_path);
    if(!csproj_file.is_open())
    {
        APPLOG_ERROR("Failed to create .csproj file at {}", csproj_path.string());
        return false;
    }
    csproj_file << csproj_content;
    if(!csproj_file)
    {
        APPLOG_ERROR("Failed to write .csproj file at {}", csproj_path.string());
        return false;
    }
    APPLOG_TRACE("Generated {}", csproj_path.string());
    return true;
}

auto build_external_dll_references(const std::vector<fs::path>& external_dll_paths) -> std::string
{
    std::string external_dll_references;
    fs::error_code ec;
    for(const auto& dll_path : external_dll_paths)
    {
        const std::string dll_name = dll_path.filename().string();
        const fs::path dll_absolute_path = fs::absolute(dll_path, ec);
        if(ec)
        {
            APPLOG_ERROR("Failed to resolve absolute path for {}: {}", dll_path.string(), ec.message());
            return {};
        }
        external_dll_references += "    <Reference Include=\"" + dll_name + "\">\n";
        external_dll_references += "      <HintPath>" + dll_absolute_path.generic_string() + "</HintPath>\n";
        external_dll_references += "      <Private>False</Private>\n";
        external_dll_references += "    </Reference>\n";
    }
    return external_dll_references;
}

} // namespace

/**
 * @brief Generates a .csproj file based on the provided parameters.
 *
 * @return true on success; false on failure (errors are logged, never thrown).
 */
#if !DOTNETPP_BACKEND_MONO
auto generate_csproj(const fs::path& source_directory,
                     const std::vector<fs::path>& external_dll_paths,
                     const fs::path& output_directory,
                     const std::string& project_name = "MyLibrary",
                     std::string dotnet_sdk_version = {}) -> bool
{
    if(dotnet_sdk_version.empty())
    {
        dotnet_sdk_version = dotnet::get_dotnet_version();
    }
    if(!validate_csproj_inputs(source_directory, external_dll_paths, output_directory))
    {
        return false;
    }
    std::vector<fs::path> csharp_sources;
    if(!collect_csharp_sources(source_directory, csharp_sources))
    {
        return false;
    }
    fs::error_code ec;
    const fs::path csproj_directory = fs::absolute(output_directory, ec);
    if(ec)
    {
        APPLOG_ERROR("Failed to resolve output directory {}: {}", output_directory.string(), ec.message());
        return false;
    }
    const fs::path source_root = fs::absolute(source_directory, ec);
    if(ec)
    {
        APPLOG_ERROR("Failed to resolve source directory {}: {}", source_directory.string(), ec.message());
        return false;
    }
    std::string csharp_source_items;
    for(const auto& source_file : csharp_sources)
    {
        const fs::path absolute_source = fs::absolute(source_file, ec);
        if(ec)
        {
            APPLOG_ERROR("Failed to resolve source {}: {}", source_file.string(), ec.message());
            return false;
        }
        const fs::path include_path = fs::relative(absolute_source, csproj_directory, ec);
        if(ec)
        {
            APPLOG_ERROR("Failed to make relative include for {}: {}", absolute_source.string(), ec.message());
            return false;
        }
        const fs::path link_path = fs::relative(absolute_source, source_root, ec);
        if(ec)
        {
            APPLOG_ERROR("Failed to make relative link for {}: {}", absolute_source.string(), ec.message());
            return false;
        }
        csharp_source_items += "    <Compile Include=\"" + include_path.generic_string() + "\">\n";
        csharp_source_items += "      <Link>" + link_path.generic_string() + "</Link>\n";
        csharp_source_items += "    </Compile>\n";
    }
    const std::string external_dll_references = build_external_dll_references(external_dll_paths);
    if(external_dll_references.empty() && !external_dll_paths.empty())
    {
        return false;
    }
    // IDE tooling project; engine compiles scripts with csc. Keep outputs under temp/.
    std::string csproj_content;
    csproj_content += "<Project Sdk=\"Microsoft.NET.Sdk\">\n";
    csproj_content += "  <PropertyGroup>\n";
    csproj_content += "    <TargetFramework>net" + dotnet_sdk_version + "</TargetFramework>\n";
    csproj_content += "    <OutputType>Library</OutputType>\n";
    csproj_content += "    <AssemblyName>" + project_name + "</AssemblyName>\n";
    csproj_content += "    <AllowUnsafeBlocks>true</AllowUnsafeBlocks>\n";
    csproj_content += "    <ImplicitUsings>disable</ImplicitUsings>\n";
    csproj_content += "    <Nullable>disable</Nullable>\n";
    csproj_content += "    <GenerateAssemblyInfo>false</GenerateAssemblyInfo>\n";
    csproj_content += "    <AppendTargetFrameworkToOutputPath>false</AppendTargetFrameworkToOutputPath>\n";
    csproj_content += "    <BaseOutputPath>temp/bin</BaseOutputPath>\n";
    csproj_content += "    <BaseIntermediateOutputPath>temp/obj</BaseIntermediateOutputPath>\n";
    csproj_content += "    <EnableDefaultCompileItems>false</EnableDefaultCompileItems>\n";
    csproj_content += "  </PropertyGroup>\n";
    csproj_content += "  <ItemGroup>\n";
    csproj_content += csharp_source_items;
    csproj_content += "  </ItemGroup>\n";
    csproj_content += "  <ItemGroup>\n";
    csproj_content += external_dll_references;
    csproj_content += "  </ItemGroup>\n";
    csproj_content += "</Project>\n";
    const fs::path csproj_path = output_directory / (project_name + ".csproj");
    return write_csproj_file(csproj_path, csproj_content);
}
#else
auto generate_csproj_legacy(const fs::path& source_directory,
                            const std::vector<fs::path>& external_dll_paths,
                            const fs::path& output_directory,
                            const std::string& project_name = "MyLibrary",
                            const std::string& dotnet_framework_version = "v4.7.1") -> bool
{
    const auto uid = generate_uuid(project_name);
    const fs::path output_path = fs::path("temp") / "bin" / "Debug";
    const fs::path intermediate_output_path = fs::path("temp") / "obj" / "Debug";
    if(!validate_csproj_inputs(source_directory, external_dll_paths, output_directory))
    {
        return false;
    }
    std::vector<fs::path> csharp_sources;
    if(!collect_csharp_sources(source_directory, csharp_sources))
    {
        return false;
    }
    fs::error_code ec;
    const fs::path csproj_directory = fs::absolute(output_directory, ec);
    if(ec)
    {
        APPLOG_ERROR("Failed to resolve output directory {}: {}", output_directory.string(), ec.message());
        return false;
    }
    std::string csharp_source_items;
    for(const auto& source_file : csharp_sources)
    {
        const fs::path absolute_source = fs::absolute(source_file, ec);
        if(ec)
        {
            APPLOG_ERROR("Failed to resolve source {}: {}", source_file.string(), ec.message());
            return false;
        }
        const fs::path include_path = fs::relative(absolute_source, csproj_directory, ec);
        if(ec)
        {
            APPLOG_ERROR("Failed to make relative include for {}: {}", absolute_source.string(), ec.message());
            return false;
        }
        csharp_source_items += "    <Compile Include=\"" + include_path.generic_string() + "\" />\n";
    }
    const std::string external_dll_references = build_external_dll_references(external_dll_paths);
    if(external_dll_references.empty() && !external_dll_paths.empty())
    {
        return false;
    }
    std::string csproj_content;
    csproj_content += "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n";
    csproj_content += "<Project ToolsVersion=\"4.0\" DefaultTargets=\"Build\" "
                      "xmlns=\"http://schemas.microsoft.com/developer/msbuild/2003\">\n";
    csproj_content += "  <PropertyGroup>\n";
    csproj_content += "    <LangVersion>9.0</LangVersion>\n";
    csproj_content += "  </PropertyGroup>\n";
    csproj_content += "  <PropertyGroup>\n";
    csproj_content += "    <Configuration Condition=\" '$(Configuration)' == '' \">Debug</Configuration>\n";
    csproj_content += "    <Platform Condition=\" '$(Platform)' == '' \">AnyCPU</Platform>\n";
    csproj_content += "    <ProductVersion>10.0.20506</ProductVersion>\n";
    csproj_content += "    <SchemaVersion>2.0</SchemaVersion>\n";
    csproj_content += "    <RootNamespace></RootNamespace>\n";
    csproj_content += "    <ProjectGuid>{" + hpp::to_string_upper(uid) + "}</ProjectGuid>\n";
    csproj_content += "    <OutputType>Library</OutputType>\n";
    csproj_content += "    <AppDesignerFolder>Properties</AppDesignerFolder>\n";
    csproj_content += "    <AssemblyName>" + project_name + "</AssemblyName>\n";
    csproj_content += "    <TargetFrameworkVersion>" + dotnet_framework_version + "</TargetFrameworkVersion>\n";
    csproj_content += "    <FileAlignment>512</FileAlignment>\n";
    csproj_content += "    <BaseDirectory>.</BaseDirectory>\n";
    csproj_content += "    <OutputPath>" + output_path.generic_string() + "</OutputPath>\n";
    csproj_content +=
        "    <IntermediateOutputPath>" + intermediate_output_path.generic_string() + "</IntermediateOutputPath>\n";
    csproj_content += "  </PropertyGroup>\n";
    csproj_content += "  <ItemGroup>\n";
    csproj_content += csharp_source_items;
    csproj_content += "  </ItemGroup>\n";
    csproj_content += "  <ItemGroup>\n";
    csproj_content += external_dll_references;
    csproj_content += "  </ItemGroup>\n";
    csproj_content += "  <Import Project=\"$(MSBuildToolsPath)\\Microsoft.CSharp.targets\" />\n";
    csproj_content += "  <Target Name=\"GenerateTargetFrameworkMonikerAttribute\" />\n";
    csproj_content += "</Project>\n";
    const fs::path csproj_path = output_directory / (project_name + ".csproj");
    return write_csproj_file(csproj_path, csproj_content);
}
#endif

auto save_scene_impl(rtti::context& ctx, const fs::path& path) -> bool
{
    return editor_actions::save_scene_to_path(ctx, path, false, true);
}

auto add_extension_if_missing(const std::string& p) -> fs::path
{
    fs::path def_path = p;
    if(!ex::is_format<scene_prefab>(def_path.extension().generic_string()))
    {
        def_path.replace_extension(ex::get_format<scene_prefab>(false));
    }

    return def_path;
}

auto save_scene_as_impl(rtti::context& ctx, fs::path& path, const std::string& default_name = {}) -> bool
{
    auto& ev = ctx.get_cached<events>();
    auto& play = ctx.get_cached<play_mode>();
    if(play.is_active())
    {
        return false;
    }

    auto& em = ctx.get_cached<editing_manager>();
    if(em.is_prefab_mode())
    {
        return em.save_prefab_changes(ctx);
    }

    auto save_path = fs::resolve_protocol("app:/data/").string();

    if(!default_name.empty())
    {
        auto def_path = add_extension_if_missing(default_name);

        save_path += def_path.string();
    }

    std::string picked;
    if(native::save_file_dialog(picked,
                                ex::get_suported_formats_with_wildcard<scene_prefab>(),
                                "Scene files",
                                "Save scene as",
                                save_path))
    {
        auto& em = ctx.get_cached<editing_manager>();

        path = add_extension_if_missing(picked);

        return save_scene_impl(ctx, path);
    }

    return false;
}

/// The engine's reason a document is not opened, and what that means for its file; empty when there is none.
auto describe_not_opened(std::string problem, hpp::string_view kind) -> std::string
{
    if(problem.empty())
    {
        return problem;
    }
    return fmt::format("{}\n\nThe {} was not opened, so it cannot be overwritten or damaged.", problem, kind);
}

/// Logs and shows why a scene cannot be opened, and returns the reason; empty when it can be opened.
auto show_scene_problem(const asset_handle<scene_prefab>& asset) -> std::string
{
    auto problem = editor_actions::find_newer_scene_problem(asset);
    if(!problem.empty())
    {
        APPLOG_ERROR("{}", problem);
        ImBox::ShowError("Scene not opened", problem);
    }
    return problem;
}

/// Asks to save the open scene, then opens @p asset in its place, or a new scene when it does not load.
auto prompt_and_load_scene(rtti::context& ctx, const asset_handle<scene_prefab>& asset) -> bool
{
    return editor_actions::prompt_save_scene(ctx,
                                             [&ctx, asset]()
                                             {
                                                 if(!editor_actions::load_scene_from_asset(ctx, asset))
                                                 {
                                                     editor_actions::new_scene(ctx);
                                                 }
                                             });
}

} // namespace

auto editor_actions::find_newer_scene_problem(const asset_handle<scene_prefab>& asset) -> std::string
{
    return describe_not_opened(find_document_problem(asset), "scene");
}

auto editor_actions::find_newer_prefab_problem(const asset_handle<prefab>& asset) -> std::string
{
    return describe_not_opened(find_document_problem(asset), "prefab");
}

auto editor_actions::new_scene(rtti::context& ctx) -> bool
{
    auto& play = ctx.get_cached<play_mode>();
    if(play.is_active())
    {
        return false;
    }
    prompt_save_scene(ctx,
                      [&ctx]()
                      {
                          create_scene_modal::show(
                              [&ctx](defaults::scene_preset preset)
                              {
                                  editor_actions::new_scene_from_preset(ctx, preset);
                              });
                      });

    return true;
}

auto editor_actions::load_scene_from_asset(rtti::context& ctx,
                                           const asset_handle<scene_prefab>& asset,
                                           std::string* error) -> bool
{
    // Refused before anything of the open scene, its selection or its undo history goes.
    if(auto problem = find_newer_scene_problem(asset); !problem.empty())
    {
        APPLOG_ERROR("{}", problem);
        if(error)
        {
            *error = std::move(problem);
        }
        return false;
    }
    auto& em = ctx.get_cached<editing_manager>();
    em.clear();

    auto& ec = ctx.get_cached<ecs>();
    ec.unload_scene();

    auto& scene = ec.get_scene();
    if(!scene.load_from(asset))
    {
        if(error)
        {
            *error = fmt::format("The scene {} could not be loaded. The log says why.", asset.id());
        }
        return false;
    }
    // A loaded scene answers a pending request for a new one.
    create_scene_modal::cancel_if_pending();

    em.sync_prefab_instances(ctx, &scene);
    em.clear_unsaved_changes();

    if(ctx.has<project_manager>())
    {
        auto& pm = ctx.get_cached<project_manager>();
        pm.get_project_editor_settings().scene.opened_scene = asset;
        pm.save_project_editor_settings();
    }
    return true;
}

auto editor_actions::new_scene_from_preset(rtti::context& ctx, defaults::scene_preset preset) -> bool
{
    create_scene_modal::cancel_if_pending();

    auto& em = ctx.get_cached<editing_manager>();
    em.clear();

    auto& ec = ctx.get_cached<ecs>();
    ec.unload_scene();

    defaults::create_scene_from_preset(ctx, ec.get_scene(), preset);
    em.clear_unsaved_changes();

    if(ctx.has<project_manager>())
    {
        auto& pm = ctx.get_cached<project_manager>();
        pm.get_project_editor_settings().scene.opened_scene = {};
        pm.save_project_editor_settings();
    }
    return true;
}

auto editor_actions::save_scene_to_path(rtti::context& ctx,
                                        const fs::path& path,
                                        bool update_source,
                                        bool show_notification) -> bool
{
    auto& play = ctx.get_cached<play_mode>();
    if(play.is_active())
    {
        return false;
    }

    const auto absolute = asset_actions::resolve_asset_source_path(path);

    auto& ec = ctx.get_cached<ecs>();
    auto& scene = ec.get_scene();
    animation_entity_preview::stop_all();
    if(!asset_writer::atomic_save_to_file(absolute.string(), scene))
    {
        APPLOG_ERROR("The scene could not be written to {}. Its changes are not saved.", fs::to_utf8_string(absolute));
        if(show_notification)
        {
            ImGui::PushNotification(ImGuiToast(ImGuiToastType_Error,
                                               SCENE_SAVE_ERROR_TOAST_MILLISECONDS,
                                               "The scene could not be saved. The log names the file."));
        }
        return false;
    }

    // Compiled before the save returns, so an open that follows loads what was saved.
    const auto protocol_key = fs::convert_to_protocol(absolute).generic_string();
    ctx.get_cached<asset_watcher>().compile_now<scene_prefab>(ctx, protocol_key);

    auto& em = ctx.get_cached<editing_manager>();
    em.clear_unsaved_changes();

    if(ctx.has<project_thumbnail>())
    {
        ctx.get_cached<project_thumbnail>().request_capture();
    }

    if(show_notification)
    {
        ImGui::PushNotification(ImGuiToast(ImGuiToastType_Success, 1000, "Scene saved."));
    }

    if(update_source)
    {
        auto& am = ctx.get_cached<asset_manager>();
        scene.source = am.get_asset<scene_prefab>(protocol_key);

        if(ctx.has<project_manager>())
        {
            auto& pm = ctx.get_cached<project_manager>();
            pm.get_project_editor_settings().scene.opened_scene = scene.source;
            pm.save_project_editor_settings();
        }
    }

    return true;
}
auto editor_actions::open_scene(rtti::context& ctx) -> bool
{
    std::string picked;
    if(!native::open_file_dialog(picked,
                                 ex::get_suported_formats_with_wildcard<scene_prefab>(),
                                 "Scene files",
                                 "Open scene",
                                 fs::resolve_protocol("app:/data/").string()))
    {
        return false;
    }
    auto path = fs::convert_to_protocol(picked);
    if(!ex::is_format<scene_prefab>(path.extension().generic_string()))
    {
        return false;
    }
    auto& am = ctx.get_cached<asset_manager>();
    auto asset = am.get_asset<scene_prefab>(path.string());
    // Asked before play stops, so a scene this editor refuses leaves the game playing.
    if(!show_scene_problem(asset).empty())
    {
        return false;
    }
    auto& play = ctx.get_cached<play_mode>();
    play.set_active(ctx, false);
    return prompt_and_load_scene(ctx, asset);
}

void editor_actions::open_animation_controller(rtti::context& ctx, const asset_handle<animation_controller>& asset)
{
    ctx.get_cached<hub>().get_panels().get_animation_panel().open(asset);
}

auto editor_actions::open_material_graph(rtti::context& ctx, const asset_handle<material>& asset) -> bool
{
    return ctx.get_cached<hub>().get_panels().get_material_graph_panel().open(asset);
}

auto editor_actions::open_material_graph_file(rtti::context& ctx, const std::string& absolute_path) -> bool
{
    return ctx.get_cached<hub>().get_panels().get_material_graph_panel().open_path(absolute_path);
}

auto editor_actions::open_material_graph_without_asking(rtti::context& ctx,
                                                        const asset_handle<material>& asset,
                                                        std::string& error) -> bool
{
    auto& panel = ctx.get_cached<hub>().get_panels().get_material_graph_panel();
    if(panel.has_unsaved_untitled_graph())
    {
        error = "The Material Graph window holds an untitled graph with unsaved changes: save or discard it first.";
        return false;
    }
    if(!panel.open(asset))
    {
        error = asset.id() + " is not a material graph.";
        return false;
    }
    return true;
}

auto editor_actions::open_scene_from_asset(rtti::context& ctx,
                                           const asset_handle<scene_prefab>& asset,
                                           std::string* problem) -> bool
{
    // Asked before the prompt to save the open scene, which stays open.
    if(auto refusal = show_scene_problem(asset); !refusal.empty())
    {
        if(problem)
        {
            *problem = std::move(refusal);
        }
        return false;
    }
    return prompt_and_load_scene(ctx, asset);
}
auto editor_actions::save_scene(rtti::context& ctx) -> bool
{
    auto& ec = ctx.get_cached<ecs>();
    auto& scene = ec.get_scene();
    auto& em = ctx.get_cached<editing_manager>();

    if(em.is_prefab_mode())
    {
        return em.save_prefab_changes(ctx);
    }

    if(!scene.source)
    {
        fs::path picked;
        if(save_scene_as_impl(ctx, picked, "Scene3D"))
        {
            auto path = fs::convert_to_protocol(picked);

            auto& am = ctx.get_cached<asset_manager>();
            scene.source = am.get_asset<scene_prefab>(path.string());
            return true;
        }
    }
    else
    {
        auto path = fs::resolve_protocol(scene.source.id());
        return save_scene_impl(ctx, path);
    }

    return false;
}
auto editor_actions::save_scene_as(rtti::context& ctx) -> bool
{
    auto& ec = ctx.get_cached<ecs>();
    auto& scene = ec.get_scene();

    fs::path p;
    return save_scene_as_impl(ctx, p, scene.source.name());
}

// Named, not anonymous: the unity build joins sources and their anonymous namespaces.
namespace unsaved_work_detail
{
struct question
{
    std::string title;
    std::string message;
};

/// The question about the unsaved work the editor holds, naming what it is.
auto make_question(rtti::context& ctx) -> question
{
    auto& em = ctx.get_cached<editing_manager>();
    const bool is_prefab_unsaved = em.is_prefab_mode() && em.has_unsaved_prefab_changes();
    const std::string prefab_name = is_prefab_unsaved ? em.edited_prefab.name() : std::string{};
    if(is_prefab_unsaved && !em.has_unsaved_changes())
    {
        return {"Save prefab?", fmt::format("The prefab \"{}\" has unsaved changes. Do you want to save them?", prefab_name)};
    }
    std::string scene_name = ctx.get_cached<ecs>().get_scene().source.name();
    if(scene_name.empty())
    {
        scene_name = "Untitled";
    }
    if(!is_prefab_unsaved)
    {
        return {"Save scene?", fmt::format("The scene \"{}\" has unsaved changes. Do you want to save them?", scene_name)};
    }
    return {"Save changes?",
            fmt::format("The scene \"{}\" and the prefab \"{}\" have unsaved changes. Do you want to save both?",
                        scene_name,
                        prefab_name)};
}

/// Does what the user answered with the unsaved work.
/// @return Whether what waited for the answer goes on: not when the user cancels, or when something stays unsaved.
auto apply_answer(rtti::context& ctx, ImBox::ModalResult answer) -> bool
{
    switch(answer)
    {
        case ImBox::ModalResult::Save:
            return editor_actions::save_open_work(ctx);
        case ImBox::ModalResult::DontSave:
            // Left open, prefab mode would save the edits when the scene goes.
            ctx.get_cached<editing_manager>().exit_prefab_mode(ctx, editing_manager::save_option::no);
            return true;
        default:
            return false;
    }
}
} // namespace unsaved_work_detail

auto editor_actions::prompt_save_scene(rtti::context& ctx, const std::function<void()>& on_continue) -> bool
{
    auto& play = ctx.get_cached<play_mode>();
    if(play.is_active())
    {
        on_continue();
        return false;
    }

    if(!ctx.get_cached<editing_manager>().has_unsaved_work())
    {
        on_continue();
        return true;
    }

    const auto question = unsaved_work_detail::make_question(ctx);
    ImBox::ShowSaveConfirmation(question.title,
                                question.message,
                                [&ctx, on_continue](ImBox::ModalResult result)
                                {
                                    if(unsaved_work_detail::apply_answer(ctx, result))
                                    {
                                        on_continue();
                                    }
                                });

    return true;
}

void editor_actions::prompt_save_before_leaving(rtti::context& ctx, const std::function<void()>& on_continue)
{
    // Play holds the edited scene aside with its unsaved changes; its end brings both back.
    ctx.get_cached<play_mode>().set_active(ctx, false);
    ctx.get_cached<hub>().get_panels().get_material_graph_panel().prompt_save_untitled(
        [&ctx, on_continue]()
        {
            prompt_save_scene(ctx, on_continue);
        });
}

namespace
{
/// Whether a deploy keeps the project open: it reads the project and writes its build as it runs. The user is told.
auto is_project_busy_deploying() -> bool
{
    if(!deployment::is_deploy_running())
    {
        return false;
    }
    constexpr const char* note =
        "A deploy is running, so the project stays open. Cancel it in the Deploy window, or try again once it finishes.";
    constexpr int toast_milliseconds = 5000;
    ImGui::PushNotification(ImGuiToast(ImGuiToastType_Warning, toast_milliseconds, "%s", note));
    APPLOG_WARNING("{}", note);
    return true;
}
} // namespace

auto editor_actions::close_project(rtti::context& ctx) -> bool
{
    auto& play = ctx.get_cached<play_mode>();
    if(play.is_active() || is_project_busy_deploying())
    {
        return false;
    }

    prompt_save_before_leaving(ctx,
                               [&ctx]()
                               {
                                   ctx.get_cached<project_manager>().close_project(ctx);
                               });

    return true;
}

auto editor_actions::reload_project(rtti::context& ctx) -> bool
{
    auto& play = ctx.get_cached<play_mode>();
    if(play.is_active() || is_project_busy_deploying())
    {
        return false;
    }
    if(!ctx.get_cached<project_manager>().has_open_project())
    {
        return false;
    }
    prompt_save_before_leaving(ctx,
                               [&ctx]()
                               {
                                   auto& pm = ctx.get_cached<project_manager>();
                                   const auto project_path = fs::resolve_protocol("app:/");
                                   pm.close_project(ctx);

                                   auto& em = ctx.get_cached<editing_manager>();
                                   em.queue_action<untracked_editor_state_action_t>("Reload Project",
                                                                                    [&ctx, &pm, project_path]()
                                                                                    {
                                                                                        pm.open_project(ctx, project_path);
                                                                                    });
                               });
    return true;
}

void editor_actions::restart_editor(rtti::context& ctx)
{
    if(!is_project_busy_deploying())
    {
        prompt_save_before_leaving(ctx, &engine::request_restart);
    }
}

void editor_actions::quit_editor(rtti::context& ctx)
{
    if(!is_project_busy_deploying())
    {
        prompt_save_before_leaving(ctx, &engine::interrupt);
    }
}

// Named, not anonymous: the unity build joins sources and their anonymous namespaces.
namespace lost_device_detail
{
/// What the user chose to do after the graphics device was lost. The editor then restarts, or quits where it cannot
/// start again (engine::can_restart) or the user chose to.
enum class choice
{
    save,
    skip_save,
    quit,
};

/// The buttons the user chooses among: to save the unsaved work first or not, and to restart the editor where it can
/// start again, or to quit. The first is the default.
auto get_buttons(bool has_unsaved, bool can_restart) -> std::vector<os::message_box::button>
{
    const auto id = [](choice c)
    {
        return static_cast<int>(c);
    };
    if(has_unsaved && can_restart)
    {
        return {{id(choice::save), "Save and Restart", true, true},
                {id(choice::skip_save), "Restart Without Saving"},
                {id(choice::quit), "Quit Without Saving"}};
    }
    if(has_unsaved)
    {
        return {{id(choice::save), "Save and Quit", true, true}, {id(choice::quit), "Quit Without Saving"}};
    }
    if(can_restart)
    {
        return {{id(choice::skip_save), "Restart", true, true}, {id(choice::quit), "Quit"}};
    }
    return {{id(choice::quit), "Quit", true, true}};
}

/// The question under the news of the lost device.
auto get_question(bool has_unsaved, bool can_restart, bool save_failed) -> std::string
{
    if(save_failed)
    {
        return "Your changes could not be saved, and they are still in memory. Try saving again?";
    }
    if(has_unsaved)
    {
        return can_restart ? "Your unsaved changes are still in memory. Save them before the editor restarts?"
                           : "Your unsaved changes are still in memory. Save them before the editor closes?";
    }
    return can_restart ? "Restart the editor?" : "The editor closes now.";
}

/// Asks the user, in a box the system draws, what to do with the unsaved work before the editor restarts or quits.
/// Closing the box keeps the work.
/// @param lost_work What cannot be saved without the editor's windows, as a sentence; empty for nothing.
auto ask(bool has_unsaved, bool can_restart, bool save_failed, const std::string& lost_work) -> choice
{
    const auto buttons = get_buttons(has_unsaved, can_restart);
    const int answer = os::message_box::ask(os::message_box::kind::error,
                                            "Graphics Device Lost",
                                            "The graphics device stopped working, so the editor cannot draw anymore. "
                                            "The log names the cause the driver reported.\n\n" +
                                                (lost_work.empty() ? lost_work : lost_work + "\n\n") +
                                                get_question(has_unsaved, can_restart, save_failed),
                                            buttons);
    if(answer < 0)
    {
        // The system cannot show a box: the first button keeps the work, and after a failed save the editor goes on
        // without saving, since asking again would never end.
        return save_failed ? choice::skip_save : static_cast<choice>(buttons.front().id);
    }
    return static_cast<choice>(answer);
}
} // namespace lost_device_detail

auto editor_actions::save_open_work(rtti::context& ctx) -> bool
{
    auto& em = ctx.get_cached<editing_manager>();
    // The scene saves only outside prefab mode. A failed prefab write logs why and stays in prefab mode, with its
    // edits.
    em.exit_prefab_mode(ctx, editing_manager::save_option::yes);
    if(em.is_prefab_mode())
    {
        return false;
    }
    return !em.has_unsaved_changes() || save_scene(ctx);
}

void editor_actions::recover_from_lost_device(rtti::context& ctx)
{
    using lost_device_detail::choice;
    ctx.get_cached<play_mode>().set_active(ctx, false);
    const bool can_restart = engine::can_restart();
    const std::string lost_work =
        ctx.get_cached<hub>().get_panels().get_material_graph_panel().has_unsaved_untitled_graph()
            ? "The untitled graph of the Material Graph window was never saved to a file, and it cannot be kept."
            : "";
    auto answer =
        lost_device_detail::ask(ctx.get_cached<editing_manager>().has_unsaved_work(), can_restart, false, lost_work);
    while(answer == choice::save && !save_open_work(ctx))
    {
        answer = lost_device_detail::ask(true, can_restart, true, lost_work);
    }
    if(answer == choice::quit || !can_restart)
    {
        engine::interrupt();
        return;
    }
    engine::request_restart();
}

// Named, not anonymous: the unity build joins sources and their anonymous namespaces.
namespace game_data_detail
{
/// Why the game data cannot be deleted now, or empty when it can.
auto find_delete_problem(rtti::context& ctx) -> std::string
{
    if(!ctx.has<project_manager>() || !ctx.get_cached<project_manager>().has_open_project())
    {
        return "No project is open, so there is no game data to delete.";
    }
    if(ctx.get_cached<play_mode>().is_active())
    {
        return "The game data can be deleted in edit mode only: stop play first.";
    }
    return {};
}

/// Whether @p problem is empty; otherwise passes it to @p error, for the caller to report.
auto accept_problem(const std::string& problem, std::string* error) -> bool
{
    if(problem.empty())
    {
        return true;
    }
    if(error != nullptr)
    {
        *error = problem;
    }
    return false;
}
} // namespace game_data_detail

auto editor_actions::get_game_data_folder() -> fs::path
{
    return fs::resolve_protocol("user:/");
}

auto editor_actions::open_game_data_folder(rtti::context& ctx, std::string* error) -> bool
{
    if(!ctx.has<project_manager>() || !ctx.get_cached<project_manager>().has_open_project())
    {
        return game_data_detail::accept_problem("No project is open, so there is no game data folder.", error);
    }
    const auto folder = get_game_data_folder();
    fs::error_code ec;
    fs::create_directories(folder, ec);
    if(ec)
    {
        return game_data_detail::accept_problem("The game data folder " + fs::to_utf8_string(folder) +
                                                    " could not be made. " + make_reason_sentence(ec.message()),
                                                error);
    }
    fs::show_in_graphical_env(folder);
    return true;
}

auto editor_actions::delete_game_preferences(rtti::context& ctx, uint32_t& job, std::string* error) -> bool
{
    job = 0;
    if(!game_data_detail::accept_problem(game_data_detail::find_delete_problem(ctx), error))
    {
        return false;
    }
    job = ctx.get_cached<preferences>().delete_file();
    if(job != 0)
    {
        APPLOG_INFO("Deleting the game's preferences.");
    }
    return true;
}

auto editor_actions::delete_game_saves(rtti::context& ctx, uint32_t& job, std::string* error) -> bool
{
    job = 0;
    if(!game_data_detail::accept_problem(game_data_detail::find_delete_problem(ctx), error))
    {
        return false;
    }
    job = ctx.get_cached<save_slots>().remove_all();
    APPLOG_INFO("Deleting the game's saves in {}.", fs::to_utf8_string(save_slots::get_folder()));
    return true;
}

void editor_actions::generate_script_workspace()
{
    auto& ctx = engine::context();
    auto& pm = ctx.get_cached<project_manager>();
    auto project_name = pm.get_name();
    const auto& editor_settings = pm.get_editor_settings();

    fs::error_code err;

    auto workspace_folder = fs::resolve_protocol("app:/.vscode");
    fs::create_directories(workspace_folder, err);

    auto formats = ex::get_all_formats();
    formats.emplace_back(std::vector<std::string>{".meta"});
    formats.emplace_back(std::vector<std::string>{".asset"});
    formats.emplace_back(std::vector<std::string>{".manifest"});
    formats.emplace_back(std::vector<std::string>{".temp"});

    remove_extensions(formats, ex::get_suported_formats<gfx::shader>());
    remove_extensions(formats, ex::get_suported_formats<script>());
    remove_extensions(formats, ex::get_suported_formats<ui_tree>());
    remove_extensions(formats, ex::get_suported_formats<style_sheet>());

    auto workspace_file = workspace_folder / fmt::format("{}-workspace.code-workspace", project_name);
    generate_workspace_file(workspace_file.string(), formats, editor_settings);

    auto source_path = fs::resolve_protocol("app:/data");

    auto engine_dep = fs::resolve_protocol(script_system::get_lib_compiled_key("engine"));

    auto output_path = fs::resolve_protocol("app:/");

#if DOTNETPP_BACKEND_MONO
    (void)generate_csproj_legacy(source_path, {engine_dep}, output_path, project_name);
#else
    (void)generate_csproj(source_path, {engine_dep}, output_path, project_name);
#endif
}

void editor_actions::open_workspace_on_file(const fs::path& file, int line)
{
    auto& ctx = engine::context();
    auto& pm = ctx.get_cached<project_manager>();
    auto project_name = pm.get_name();
    auto vscode_exe = pm.get_editor_settings().external_tools.vscode_executable;
    tpp::async(
        [vscode_exe, project_name, file, line]()
        {
            auto external_tool = vscode_exe;
            if(external_tool.empty())
            {
                external_tool = get_vscode_executable();
            }

            static const char* tool = "[Visual Studio Code]";
            static const char* setup_hint = "Edit -> Editor Settings -> External Tools";

            if(external_tool.empty())
            {
                APPLOG_ERROR("Cannot locate external tool {}", tool);
                APPLOG_ERROR("To configure {} visit : {}", tool, setup_hint);
                return;
            }
            auto workspace_key = fmt::format("app:/.vscode/{}-workspace.code-workspace", project_name);
            auto workspace_path = fs::resolve_protocol(workspace_key);

            auto result = subprocess::call(external_tool.string(),
                                           {workspace_path.string(), "-g", fmt::format("{}:{}", file.string(), line)});

            if(result.retcode != 0)
            {
                APPLOG_ERROR("Cannot open external tool {} for file {}", tool, external_tool.string(), file.string());
                APPLOG_ERROR("To configure {} visit : {}", tool, setup_hint);
            }
        });
}

namespace
{
/// Touches the sources of every asset of type T in `group` (that `is_wanted` keeps, when given), so the asset watcher
/// imports them again.
template<typename T>
void touch_assets(const std::string& group, const std::function<bool(const std::string& key)>& is_wanted = {})
{
    auto& ctx = engine::context();
    auto& am = ctx.get_cached<asset_manager>();
    auto assets = am.get_assets<T>(group);
    fs::watcher::with_paused(
        [&]
        {
            for(auto& asset : assets)
            {
                if(is_wanted && !is_wanted(asset.id()))
                {
                    continue;
                }
                fs::error_code ec;
                auto path = fs::absolute(fs::resolve_protocol(asset.id()).string(), ec);
                fs::watcher::touch(path, false);
            }
        });
}
} // namespace

void editor_actions::recompile_shaders(const std::string& group)
{
    touch_assets<gfx::shader>(group);
}

auto editor_actions::save_import_settings(const std::string& key, const asset_meta& meta) -> bool
{
    if(!asset_actions::is_project_asset(key))
    {
        APPLOG_ERROR("{} Its import settings were not saved.", asset_actions::get_shipped_asset_note(key));
        return false;
    }
    if(!asset_writer::atomic_save_to_file(asset_writer::resolve_meta_file_for_key(key).string(), meta))
    {
        return false;
    }
    // The watcher reads a .meta again only when its source changes, so the database takes the settings here: a
    // caller that edited a copy of them leaves the inspector, the tools and the audit reading what was saved.
    auto& am = engine::context().get_cached<asset_manager>();
    const auto entry = am.get_metadata_for_key(key);
    if(!entry.location.empty())
    {
        am.add_asset_info_for_key(entry.location, meta, true);
    }
    return true;
}

auto editor_actions::save_prefab_file(rtti::context& ctx, const fs::path& path, entt::handle root) -> bool
{
    const auto absolute = asset_actions::resolve_asset_source_path(path);
    if(!asset_writer::atomic_save_to_file(absolute.string(), root))
    {
        return false;
    }
    ctx.get_cached<asset_watcher>().compile_now<prefab>(ctx, fs::convert_to_protocol(absolute).generic_string());
    return true;
}

auto editor_actions::save_entity_as_prefab(rtti::context& ctx,
                                           entt::handle entity,
                                           const fs::path& prefab_path,
                                           bool attach) -> asset_handle<prefab>
{
    animation_entity_preview::stop_all();
    if(!save_prefab_file(ctx, prefab_path, entity))
    {
        return {};
    }
    auto& am = ctx.get_cached<asset_manager>();
    auto prefab_asset = am.get_asset<prefab>(fs::convert_to_protocol(prefab_path).generic_string());
    if(!attach)
    {
        return prefab_asset;
    }
    // The entity may already be an instance of a different prefab. Its old bookkeeping is keyed by
    // uids that also exist in the file just written (prefab uids survive the save), so keeping it
    // would suppress those properties from the new asset on every resync - and a stale instance_id
    // would claim a slot in a document that never wrote this instance. Becoming the source of a new
    // prefab leaves nothing overridden by definition.
    //
    // Reset field by field, not replaced: emplace_or_replace on an existing component takes entt's
    // patch path, which assigns a default-constructed component over the live one - owner handle
    // included - and fires only on_update, so the owner never gets re-stamped. That null owner
    // surfaced as a crash in the inspector's Apply All. And not removed-and-re-added either: the
    // on_destroy hook strips prefab ids from the whole subtree.
    // A nested instance saved as its own prefab is no longer its container's slot: the container's
    // document would put the old instance back there on its next replay. The slot is stated removed
    // on the container, and the new instance is the user's.
    if(const auto* old_prefab = entity.try_get<prefab_component>();
       old_prefab != nullptr && !old_prefab->instance_id.is_nil())
    {
        const auto* trans = entity.try_get<transform_component>();
        auto container =
            trans != nullptr ? prefab_override_context::find_prefab_root_entity(trans->get_parent()) : entt::handle{};
        if(auto* container_prefab = container ? container.try_get<prefab_component>() : nullptr)
        {
            container_prefab->remove_instance(old_prefab->instance_id);
            container_prefab->changed = true;
        }
    }
    auto& prefab_comp = entity.get_or_emplace<prefab_component>();
    prefab_comp.clear_overrides();
    prefab_comp.instance_id = {};
    prefab_comp.instance_document = {};
    prefab_comp.source = prefab_asset;
    return prefab_asset;
}

void editor_actions::recompile_textures(const std::string& group)
{
    touch_assets<gfx::texture>(group);
}

void editor_actions::recompile_outdated_textures(const std::string& group)
{
    touch_assets<gfx::texture>(group,
                               [](const std::string& key)
                               {
                                   return !asset_compiler::is_compiled_with_parameters(
                                       asset_reader::resolve_compiled_path(key),
                                       asset_compiler::get_editor_texture_compile_parameters(key));
                               });
}

void editor_actions::recompile_outdated_audio_clips(const std::string& group)
{
    touch_assets<audio_clip>(group,
                             [](const std::string& key)
                             {
                                 return !asset_compiler::is_compiled_with_parameters(
                                     asset_reader::resolve_compiled_path(key),
                                     asset_compiler::get_editor_audio_compile_parameters(key));
                             });
}

auto editor_actions::migrate_prefabs(rtti::context& ctx, size_t* total_count) -> size_t
{
    if(total_count != nullptr)
    {
        *total_count = 0;
    }
    auto& play = ctx.get_cached<play_mode>();
    if(play.is_active())
    {
        APPLOG_ERROR("Migrate: refusing to run during play mode.");
        return 0;
    }
    auto& em = ctx.get_cached<editing_manager>();
    if(em.is_prefab_mode())
    {
        APPLOG_ERROR("Migrate: leave prefab mode first.");
        return 0;
    }
    const auto report = validate_prefab_graph(ctx);
    if(!report.is_valid())
    {
        APPLOG_ERROR("Migrate: aborted, the prefab graph contains a cycle. Nothing was written.");
        return 0;
    }

    // Nested prefabs before the prefabs that contain them, scenes last - the same order the
    // bake uses, and for the same reason: a container re-saved after the assets it nests finds
    // their slots named by them, and names only its own additions.
    auto& am = ctx.get_cached<asset_manager>();
    const auto order = asset_deps::compute_build_order(asset_deps::collect_prefab_asset_uids(am),
                                                       asset_deps::make_prefab_dependency_resolver(am));
    scene scratch("prefab_migrate");
    size_t written = 0;
    for(const auto& uid : order.ordered)
    {
        if(bake_prefab_asset(ctx, scratch, uid, {}, true))
        {
            ++written;
        }
    }
    scratch.unload();
    if(total_count != nullptr)
    {
        *total_count = order.ordered.size();
    }
    APPLOG_INFO("Migrate: re-saved {} of {} prefab(s) and scene(s).", written, order.ordered.size());
    return written;
}

auto editor_actions::migrate_texture_color_spaces(const std::string& group) -> size_t
{
    auto& ctx = engine::context();
    auto& am = ctx.get_cached<asset_manager>();

    // A normal map is also tagged as one, so it compiles to two channels (BC5, EAC RG11, ASTC's X and Y layout).
    auto tag = [&](const asset_handle<gfx::texture>& tex,
                   texture_importer_meta::color_space colorspace,
                   texture_importer_meta::texture_type type = texture_importer_meta::texture_type::automatic) -> bool
    {
        if(!tex)
        {
            return false;
        }
        const auto meta_path = asset_writer::resolve_meta_file(tex);
        asset_meta meta;
        if(!load_from_file(meta_path.string(), meta))
        {
            // No meta yet (texture not scanned): the watcher will create a default
            // one; re-running the migration afterwards will pick it up.
            return false;
        }
        auto importer = safe_pointer_cast<texture_importer_meta>(meta.importer);
        if(!importer)
        {
            return false;
        }
        // Explicit user choices win over the migration.
        const bool tags_colorspace = importer->colorspace == texture_importer_meta::color_space::automatic;
        const bool tags_type = type != texture_importer_meta::texture_type::automatic &&
                               importer->type == texture_importer_meta::texture_type::automatic;
        if(!tags_colorspace && !tags_type)
        {
            return false;
        }
        if(tags_colorspace)
        {
            importer->colorspace = colorspace;
        }
        if(tags_type)
        {
            importer->type = type;
        }
        fs::error_code err;
        asset_writer::atomic_write_file(meta_path,
                                        [&](const fs::path& temp)
                                        {
                                            save_to_file(temp.string(), meta);
                                        },
                                        err);
        if(err)
        {
            APPLOG_WARNING("Color space migration: failed to write meta for {}: {}", tex.id(), err.message());
            return false;
        }
        // Touch the source so the watcher recompiles it into a tagged container.
        fs::error_code ec;
        auto source = fs::absolute(fs::resolve_protocol(tex.id()).string(), ec);
        if(!ec)
        {
            fs::watcher::touch(source, false);
        }
        return true;
    };

    // The Standard graph's maps that hold linear values, by their texture names. What a graph shows as a color is read
    // from its links.
    const auto standard_map_name = [](const char* key)
    {
        const auto* property = find_standard_property(key);
        return property != nullptr ? std::string(property->name) : std::string{};
    };
    const std::array<std::string, 3> linear_maps = {standard_map_name("roughness_map"),
                                                    standard_map_name("metallic_map"),
                                                    standard_map_name("ao_map")};
    const auto is_one_of = [](const auto& names, const std::string& name)
    {
        return std::find(names.begin(), names.end(), name) != names.end();
    };
    size_t tagged = 0;
    auto materials = am.get_assets<material>(group);
    for(const auto& asset : materials)
    {
        auto mat = asset.get();
        const auto* graph = mat ? mat->safe_cast<graph_material>() : nullptr;
        if(graph == nullptr)
        {
            continue;
        }
        const auto color_textures = find_material_graph_color_textures(graph->get_graph());
        for(const auto& texture : graph->get_textures())
        {
            if(texture.is_normal_map)
            {
                tagged += size_t(tag(texture.texture,
                                     texture_importer_meta::color_space::linear,
                                     texture_importer_meta::texture_type::normal_map));
            }
            else if(is_one_of(color_textures, texture.node_id))
            {
                tagged += size_t(asset_actions::use_srgb_color_space(ctx, texture.texture));
            }
            else if(is_one_of(linear_maps, texture.name))
            {
                tagged += size_t(tag(texture.texture, texture_importer_meta::color_space::linear));
            }
        }
    }
    APPLOG_INFO("Color space migration: tagged {} texture(s) from {} material(s).", tagged, materials.size());
    return tagged;
}

void editor_actions::recompile_meshes(const std::string& group)
{
    auto& ctx = engine::context();
    auto& am = ctx.get_cached<asset_manager>();
    auto meshes = am.get_assets<mesh>(group);
    fs::watcher::with_paused(
        [&]
        {
            for(auto& asset : meshes)
            {
                fs::error_code ec;
                auto path = fs::absolute(fs::resolve_protocol(asset.id()).string(), ec);
                fs::watcher::touch(path, false);
            }
        });
}

void editor_actions::recompile_ui(const std::string& group)
{
    auto& ctx = engine::context();
    auto& am = ctx.get_cached<asset_manager>();
    fs::watcher::with_paused(
        [&]
        {
            {
                auto assets = am.get_assets<ui_tree>(group);
                for(auto& asset : assets)
                {
                    fs::error_code ec;
                    auto path = fs::absolute(fs::resolve_protocol(asset.id()).string(), ec);
                    fs::watcher::touch(path, false);
                }
            }
            {
                auto assets = am.get_assets<style_sheet>(group);
                for(auto& asset : assets)
                {
                    fs::error_code ec;
                    auto path = fs::absolute(fs::resolve_protocol(asset.id()).string(), ec);
                    fs::watcher::touch(path, false);
                }
            }
        });
}
auto editor_actions::set_script_debug_mode(bool is_debug_mode) -> bool
{
    if(script_system::get_script_debug_mode() == is_debug_mode)
    {
        return false;
    }
    script_system::set_script_debug_mode(is_debug_mode);
    script_system::set_needs_recompile("app", true);
    return true;
}

void editor_actions::recompile_scripts(const std::string& group)
{
    auto& ctx = engine::context();
    auto& am = ctx.get_cached<asset_manager>();
    auto scripts = am.get_assets<script>(group);
    fs::watcher::with_paused(
        [&]
        {
            for(auto& asset : scripts)
            {
                fs::error_code ec;
                auto path = fs::absolute(fs::resolve_protocol(asset.id()).string(), ec);
                fs::watcher::touch(path, false);
            }
        });
}
void editor_actions::recompile_all(const std::string& group)
{
    auto& ctx = engine::context();
    auto& am = ctx.get_cached<asset_manager>();
    auto assets = am.get_all_assets(group);
    fs::watcher::with_paused(
        [&]
        {
            for(auto& asset : assets)
            {
                fs::error_code ec;
                auto path = fs::absolute(fs::resolve_protocol(asset).string(), ec);
                asset_actions::drop_compiled_document_manifest(path);
                fs::watcher::touch(path, false);
            }
        });
}

auto editor_actions::rebuild_reflection_probes(rtti::context& /*ctx*/, bool force_full_first_frame) -> size_t
{
    size_t count = 0;
    for(auto* scn : scene::get_all_scenes())
    {
        if(!scn || !scn->registry)
        {
            continue;
        }

        count += reflection_probe_system::mark_all_dirty(*scn, force_full_first_frame);
    }
    return count;
}

auto editor_actions::can_enter_play(rtti::context& ctx, std::string* error) -> bool
{
    auto& play = ctx.get_cached<play_mode>();
    if(play.is_active())
    {
        return true;
    }
    auto& scripting = ctx.get_cached<script_system>();
    if(scripting.has_compilation_errors() || editor_script_system::has_compilation_errors(ctx))
    {
        if(error)
        {
            *error = "All compiler errors must be fixed before you can enter Play Mode!";
        }
        return false;
    }
    return true;
}

auto editor_actions::get_play_state(rtti::context& ctx) -> play_state_info
{
    play_state_info info;
    if(!ctx.has<play_mode>())
    {
        return info;
    }
    auto& play = ctx.get_cached<play_mode>();
    info.is_active = play.is_active();
    info.is_paused = play.is_paused();
    info.is_splash = play.is_splash();
    info.is_simulation_running = play.is_simulation_running();
    info.frames_running = play.frames_running();
    info.frames_simulated = play.frames_simulated();
    if(play.is_splash())
    {
        info.phase = "splash";
    }
    else if(play.is_simulation_running())
    {
        info.phase = "running";
    }
    else if(play.is_active())
    {
        info.phase = "active";
    }
    else
    {
        info.phase = "inactive";
    }
    return info;
}

auto editor_actions::set_play_active(rtti::context& ctx, bool active, bool allow_splash, std::string* error) -> bool
{
    if(active && !can_enter_play(ctx, error))
    {
        return false;
    }
    ctx.get_cached<play_mode>().set_active(ctx, active, allow_splash);
    return true;
}

auto editor_actions::toggle_play(rtti::context& ctx, bool allow_splash, std::string* error) -> bool
{
    auto& play = ctx.get_cached<play_mode>();
    if(!play.is_active() && !can_enter_play(ctx, error))
    {
        return false;
    }
    play.toggle(ctx, allow_splash);
    return true;
}

auto editor_actions::set_play_paused(rtti::context& ctx, bool paused, std::string* error) -> bool
{
    auto& play = ctx.get_cached<play_mode>();
    if(!play.is_active())
    {
        if(error)
        {
            *error = "Play mode is not active";
        }
        return false;
    }
    play.set_paused(ctx, paused);
    return true;
}

auto editor_actions::skip_play_frame(rtti::context& ctx, std::string* error) -> bool
{
    auto& play = ctx.get_cached<play_mode>();
    if(!play.is_active())
    {
        if(error)
        {
            *error = "Play mode is not active";
        }
        return false;
    }
    if(!play.is_paused())
    {
        if(error)
        {
            *error = "Play mode must be paused to skip a frame";
        }
        return false;
    }
    play.skip_next_frame();
    return true;
}

auto editor_actions::get_selection(rtti::context& ctx) -> selection_info
{
    selection_info info;
    auto& em = ctx.get_cached<editing_manager>();
    if(auto* active = em.try_get_active_selection_as<entt::handle>())
    {
        info.active_entity_id = entity_id_string(*active);
    }
    for(const auto& handle : em.try_get_selections_as_copy<entt::handle>())
    {
        if(handle)
        {
            info.entity_ids.push_back(entity_id_string(handle));
        }
    }
    return info;
}

auto editor_actions::set_selection(rtti::context& ctx,
                                   const std::vector<std::string>& entity_ids,
                                   bool add,
                                   std::string* error) -> bool
{
    auto& em = ctx.get_cached<editing_manager>();
    auto* scn = em.get_active_scene(ctx);
    if(!scn || !scn->registry)
    {
        if(error)
        {
            *error = "No active scene";
        }
        return false;
    }
    // Every id is resolved before the selection changes, so a bad one leaves it as it was.
    std::vector<entt::handle> entities;
    for(const auto& id : entity_ids)
    {
        auto entity = find_entity_by_id(*scn, id);
        if(!entity)
        {
            if(error)
            {
                *error = "Entity not found: " + id;
            }
            return false;
        }
        entities.push_back(entity);
    }
    // An id given twice selects its entity once.
    std::vector<entt::meta_any> objects;
    for(const auto& entity : entities)
    {
        entt::meta_any object{entity};
        if(std::find(objects.begin(), objects.end(), object) == objects.end())
        {
            objects.push_back(std::move(object));
        }
    }
    if(!objects.empty())
    {
        em.select_objects(objects, fmt::format("Entities ({})", objects.size()), add);
        // The Hierarchy opens and scrolls to it, wherever it is in the tree.
        em.focus(objects.back());
    }
    else if(!add)
    {
        em.unselect();
    }
    return true;
}

void editor_actions::clear_selection(rtti::context& ctx)
{
    ctx.get_cached<editing_manager>().unselect();
}

auto editor_actions::select_asset(rtti::context& ctx, const std::string& key, std::string* error, bool add) -> bool
{
    auto& am = ctx.get_cached<asset_manager>();
    auto& em = ctx.get_cached<editing_manager>();
    const std::string extension = fs::path(key).extension().string();
    const std::string name = fs::path(key).stem().string();
    bool is_selected = false;
    for_each_browser_asset_type(
        [&](auto tag)
        {
            using asset_t = typename std::decay_t<decltype(tag)>::type;
            if(is_selected || !ex::is_format<asset_t>(extension))
            {
                return;
            }
            const auto handle = am.find_asset<asset_t>(key);
            if(!handle)
            {
                return;
            }
            em.select(handle, add ? editing_manager::select_mode::shift : editing_manager::select_mode::normal, name);
            is_selected = true;
        });
    if(!is_selected && error)
    {
        *error = "No asset at " + key;
    }
    return is_selected;
}

auto editor_actions::find_asset_object(rtti::context& ctx, const std::string& key) -> entt::meta_any
{
    auto& am = ctx.get_cached<asset_manager>();
    const std::string extension = fs::path(key).extension().string();
    entt::meta_any object;
    for_each_browser_asset_type(
        [&](auto tag)
        {
            using asset_t = typename std::decay_t<decltype(tag)>::type;
            if(object || !ex::is_format<asset_t>(extension))
            {
                return;
            }
            if(const auto handle = am.find_asset<asset_t>(key))
            {
                object = entt::meta_any{handle};
            }
        });
    return object;
}

auto editor_actions::get_asset_key(const entt::meta_any& object) -> std::string
{
    std::string key;
    for_each_browser_asset_type(
        [&](auto tag)
        {
            using asset_t = typename std::decay_t<decltype(tag)>::type;
            // By its name alone: a handle names its asset before the asset has loaded.
            const auto* handle = key.empty() ? object.try_cast<asset_handle<asset_t>>() : nullptr;
            if(handle != nullptr)
            {
                key = handle->id();
            }
        });
    return key;
}

auto editor_actions::get_entry_path(const entt::meta_any& object) -> fs::path
{
    if(const auto* path = object.try_cast<fs::path>())
    {
        return *path;
    }
    const std::string key = get_asset_key(object);
    return key.empty() ? fs::path{} : asset_actions::resolve_asset_source_path(key);
}

auto editor_actions::get_action_entities(rtti::context& ctx, entt::handle entity) -> std::vector<entt::handle>
{
    auto& em = ctx.get_cached<editing_manager>();
    return em.is_selected(entity) ? em.try_get_selections_as_copy<entt::handle>() : std::vector<entt::handle>{entity};
}

auto editor_actions::get_dragged_entities(rtti::context& ctx, entt::handle entity) -> std::vector<entt::handle>
{
    return transform_component::get_top_level_entities(get_action_entities(ctx, entity));
}

auto editor_actions::get_selected_entries(rtti::context& ctx, const fs::path& folder) -> std::vector<fs::path>
{
    // By the key's folder: only the assets in this one need their path.
    const std::string folder_key = fs::make_path_key(fs::convert_to_protocol(folder).generic_string());
    std::vector<fs::path> entries;
    for(const auto& object : ctx.get_cached<editing_manager>().get_selections())
    {
        if(const auto* path = object.try_cast<fs::path>())
        {
            if(path->parent_path() == folder)
            {
                entries.push_back(*path);
            }
            continue;
        }
        const fs::path key(get_asset_key(object));
        if(!key.empty() && fs::make_path_key(key.parent_path().generic_string()) == folder_key)
        {
            entries.push_back(folder / key.filename());
        }
    }
    if(ctx.has<hub>())
    {
        ctx.get_cached<hub>().get_panels().get_content_browser_panel().remove_hidden_entries(ctx, entries);
    }
    return entries;
}

void editor_actions::unselect_entries(rtti::context& ctx, const std::vector<fs::path>& paths)
{
    std::set<std::string> left_out;
    for(const auto& path : paths)
    {
        left_out.insert(fs::make_path_key(path.generic_string()));
    }
    const auto is_left_out = [&](const entt::meta_any& object)
    {
        // The entry itself, or a folder it lies in.
        auto path = get_entry_path(object);
        while(!path.empty() && left_out.count(fs::make_path_key(path.generic_string())) == 0)
        {
            path = path.has_relative_path() ? path.parent_path() : fs::path{};
        }
        return !path.empty();
    };
    ctx.get_cached<editing_manager>().unselect_if(is_left_out);
}

auto editor_actions::get_action_entries(rtti::context& ctx, const fs::path& path) -> std::vector<fs::path>
{
    auto selected = get_selected_entries(ctx, path.parent_path());
    const bool is_selected = std::find(selected.begin(), selected.end(), path) != selected.end();
    return is_selected ? selected : std::vector<fs::path>{path};
}

void editor_actions::queue_create_from_assets(rtti::context& ctx,
                                              const std::vector<fs::path>& paths,
                                              const asset_entity_factory_t& create_entity)
{
    struct source
    {
        std::string key;
        bool is_prefab{};
    };
    std::vector<source> sources;
    for(const auto& path : paths)
    {
        const std::string extension = path.extension().string();
        const bool is_prefab = ex::is_format<prefab>(extension);
        if(is_prefab || ex::is_format<mesh>(extension))
        {
            sources.push_back({fs::convert_to_protocol(path).generic_string(), is_prefab});
        }
    }
    if(sources.empty())
    {
        return;
    }
    const std::string name = sources.size() > 1 ? fmt::format("Drop {} Assets", sources.size())
                                                : std::string(sources.front().is_prefab ? "Drop Prefab" : "Drop Mesh");
    auto& em = ctx.get_cached<editing_manager>();
    const editing_manager::undo_scope undo(&em);
    em.queue_action<create_entities_action_t>(
        name,
        [&ctx, sources, create_entity]() -> std::vector<entt::handle>
        {
            auto& em = ctx.get_cached<editing_manager>();
            auto* active_scene = em.get_active_scene(ctx);
            if(active_scene == nullptr)
            {
                return {};
            }
            std::vector<entt::handle> entities;
            for(const auto& source : sources)
            {
                if(const auto entity = create_entity(*active_scene, source.key, source.is_prefab))
                {
                    entities.push_back(entity);
                }
            }
            em.select_within_step(entities);
            return entities;
        });
}

auto editor_actions::duplicate_asset_into_project(rtti::context& ctx, const std::string& key) -> std::string
{
    const fs::path name = fs::path(key).filename();
    const fs::path folder = ctx.has<hub>() ? ctx.get_cached<hub>().get_panels().get_content_browser_panel().get_current_folder()
                                           : fs::resolve_protocol("app:/data");
    fs::error_code ec;
    const fs::path target = fs::exists(folder / name, ec)
                                ? asset_actions::get_free_copy_path(folder, name.stem().string(), name.extension().string())
                                : folder / name;
    std::string error;
    const std::string copy = asset_actions::copy_asset_into_project(ctx, key, target, &error);
    if(copy.empty())
    {
        ImGui::PushNotification(ImGuiToast(ImGuiToastType_Error, 6000, "%s", error.c_str()));
        return {};
    }
    reveal_in_content_browser(ctx, copy);
    return copy;
}

namespace
{
/// Focuses the asset at @p key as its locate button does; false for a folder or a file of no asset type.
auto focus_known_asset(rtti::context& ctx, const std::string& key) -> bool
{
    auto& am = ctx.get_cached<asset_manager>();
    auto& em = ctx.get_cached<editing_manager>();
    const std::string extension = fs::path(key).extension().string();
    bool is_focused = false;
    for_each_browser_asset_type(
        [&](auto tag)
        {
            using asset_t = typename std::decay_t<decltype(tag)>::type;
            if(is_focused || !ex::is_format<asset_t>(extension))
            {
                return;
            }
            if(const auto handle = am.find_asset<asset_t>(key))
            {
                em.foucs_asset(handle);
                is_focused = true;
            }
        });
    return is_focused;
}
} // namespace

auto editor_actions::reveal_in_content_browser(rtti::context& ctx, const std::string& key, std::string* error) -> bool
{
    if(!ctx.has<hub>())
    {
        if(error)
        {
            *error = "Hub is not available";
        }
        return false;
    }
    const fs::path absolute = fs::absolute(fs::resolve_protocol(key));
    fs::error_code err;
    if(!fs::exists(absolute, err))
    {
        if(error)
        {
            *error = "Nothing at " + key;
        }
        return false;
    }
    if(!focus_known_asset(ctx, key))
    {
        auto& em = ctx.get_cached<editing_manager>();
        em.focus(absolute);
        em.focus_path(absolute);
    }
    auto& panel = ctx.get_cached<hub>().get_panels().get_content_browser_panel();
    panel.set_visible(true);
    panel.focus();
    return true;
}

auto editor_actions::open_project_settings(rtti::context& ctx, const std::string& category, std::string* error)
    -> bool
{
    if(!ctx.has<hub>() || !ctx.get_cached<project_manager>().has_open_project())
    {
        if(error)
        {
            *error = "No open project";
        }
        return false;
    }
    ctx.get_cached<hub>().open_project_settings(ctx, category);
    return true;
}

auto editor_actions::open_deploy_window(rtti::context& ctx, std::string* error) -> bool
{
    if(!ctx.has<hub>() || !ctx.get_cached<project_manager>().has_open_project())
    {
        if(error)
        {
            *error = "No open project";
        }
        return false;
    }
    ctx.get_cached<hub>().get_panels().get_deploy_panel().show(true);
    return true;
}

auto editor_actions::get_recent_logs(rtti::context& ctx,
                                     level::level_enum min_level,
                                     size_t max_count,
                                     uint64_t after_id) -> std::vector<log_query_entry>
{
    if(!ctx.has<hub>())
    {
        return {};
    }
    auto snapshot = ctx.get_cached<hub>().get_panels().get_console_log_panel().snapshot_logs(min_level,
                                                                                           max_count,
                                                                                           after_id);
    std::vector<log_query_entry> out;
    out.reserve(snapshot.size());
    for(auto& entry : snapshot)
    {
        log_query_entry item;
        item.id = entry.id;
        item.level = entry.level;
        item.text = std::move(entry.text);
        item.filename = std::move(entry.filename);
        item.funcname = std::move(entry.funcname);
        item.line = entry.line;
        item.is_device_system = entry.is_device_system;
        out.push_back(std::move(item));
    }
    return out;
}

auto editor_actions::inspect_entity(rtti::context& ctx,
                                    const std::string& entity_id,
                                    bool include_components,
                                    std::string* error) -> std::string
{
    auto& em = ctx.get_cached<editing_manager>();
    auto* scn = em.get_active_scene(ctx);
    if(!scn || !scn->registry)
    {
        if(error)
        {
            *error = "No active scene";
        }
        return {};
    }
    entt::handle entity;
    if(entity_id.empty())
    {
        if(auto* active = em.try_get_active_selection_as<entt::handle>())
        {
            entity = *active;
        }
        if(!entity)
        {
            if(error)
            {
                *error = "No entity_id provided and no active entity selection";
            }
            return {};
        }
    }
    else
    {
        entity = find_entity_by_id(*scn, entity_id);
        if(!entity)
        {
            if(error)
            {
                *error = "Entity not found: " + entity_id;
            }
            return {};
        }
    }
    auto summary = entity_to_summary_json(entity, 0, 0);
    if(!include_components)
    {
        return summary;
    }
    auto components = entity_components_serialized(entity);
    std::string escaped;
    escaped.reserve(components.size() + 8);
    for(char c : components)
    {
        switch(c)
        {
            case '\\':
                escaped += "\\\\";
                break;
            case '"':
                escaped += "\\\"";
                break;
            case '\n':
                escaped += "\\n";
                break;
            case '\r':
                escaped += "\\r";
                break;
            case '\t':
                escaped += "\\t";
                break;
            default:
                escaped += c;
                break;
        }
    }
    if(!summary.empty() && summary.back() == '}')
    {
        summary.pop_back();
        summary += ",\"components_serialized\":\"" + escaped + "\"}";
    }
    return summary;
}

auto editor_actions::focus_scene_panel(rtti::context& ctx, std::string* error) -> bool
{
    if(!ctx.has<hub>())
    {
        if(error)
        {
            *error = "Hub is not available";
        }
        return false;
    }
    auto& panel = ctx.get_cached<hub>().get_panels().get_scene_panel();
    panel.set_visible(true);
    panel.focus();
    return true;
}

auto editor_actions::focus_game_panel(rtti::context& ctx, std::string* error) -> bool
{
    if(!ctx.has<hub>())
    {
        if(error)
        {
            *error = "Hub is not available";
        }
        return false;
    }
    auto& panel = ctx.get_cached<hub>().get_panels().get_game_panel();
    panel.set_visible(true);
    panel.focus();
    return true;
}

auto editor_actions::show_mcp_window(rtti::context& ctx, std::string* error) -> bool
{
    if(!ctx.has<hub>())
    {
        if(error)
        {
            *error = "Hub is not available";
        }
        return false;
    }
    ctx.get_cached<hub>().get_panels().get_mcp_panel().show(true);
    return true;
}

auto editor_actions::show_material_graph_window(rtti::context& ctx, std::string* error) -> bool
{
    if(!ctx.has<hub>())
    {
        if(error)
        {
            *error = "Hub is not available";
        }
        return false;
    }
    ctx.get_cached<hub>().get_panels().get_material_graph_panel().show(true);
    return true;
}

auto editor_actions::show_audit_window(rtti::context& ctx, std::string* error) -> bool
{
    if(!ctx.has<hub>())
    {
        if(error)
        {
            *error = "Hub is not available";
        }
        return false;
    }
    ctx.get_cached<hub>().get_panels().get_audit_panel().show(true);
    return true;
}

auto editor_actions::rebuild_pending_armatures(rtti::context& ctx) -> std::vector<std::shared_ptr<editing_action_t>>
{
    auto& em = ctx.get_cached<editing_manager>();
    auto& ec = ctx.get_cached<ecs>();
    std::vector<scene*> scenes{&ec.get_scene()};
    if(auto* active_scene = em.get_active_scene(ctx); active_scene != scenes.front())
    {
        scenes.push_back(active_scene);
    }
    std::vector<entt::handle> pending;
    for(auto* scn : scenes)
    {
        scn->registry->view<model_component>().each(
            [&](auto entity, auto&& model_comp)
            {
                if(model_comp.is_armature_rebuild_pending())
                {
                    pending.push_back(scn->create_handle(entity));
                }
            });
    }
    std::vector<std::shared_ptr<editing_action_t>> steps;
    for(auto model_entity : pending)
    {
        auto& model_comp = model_entity.get<model_component>();
        // The rebuild creates the nodes first; the step records them, so undo removes them.
        auto created_roots = model_comp.rebuild_armature();
        if(!created_roots.empty())
        {
            auto create_step = std::make_shared<create_entities_action_t>(
                [created_roots]() -> std::vector<entt::handle>
                {
                    return created_roots;
                });
            create_step->do_action();
            steps.push_back(std::move(create_step));
        }
        auto stale_roots = model_comp.take_stale_armature_entities();
        if(!stale_roots.empty())
        {
            auto delete_step = std::make_shared<delete_entities_action_t>(std::move(stale_roots));
            delete_step->do_action();
            steps.push_back(std::move(delete_step));
        }
    }
    return steps;
}

// Named, not anonymous: the unity build joins sources and their anonymous namespaces.
namespace ragdoll_auto_setup_detail
{
/// Why Auto Setup cannot run on @p owner with @p options, or empty when it can.
auto find_setup_problem(rtti::context& ctx, entt::handle owner, const ragdoll_build_options& options) -> std::string
{
    if(ctx.get_cached<play_mode>().is_active())
    {
        return "Ragdoll Auto Setup works in edit mode only: stop play first.";
    }
    if(!owner || !owner.all_of<ragdoll_component, model_component>())
    {
        return "The entity needs a ragdoll and a skinned model component.";
    }
    if(!std::isfinite(options.total_mass) || options.total_mass <= 0.0f)
    {
        return fmt::format("The total mass must be more than 0 kg, and it is {} kg.", options.total_mass);
    }
    return {};
}

/// Whether @p build holds the bodies and pairs the ragdoll has already.
auto is_same_setup(const ragdoll_component& ragdoll, const ragdoll_build_result& build) -> bool
{
    return ragdoll.get_bodies() == build.bodies && ragdoll.get_disabled_collisions() == build.disabled_collisions;
}

/// Gives the ragdoll the bodies and pairs of @p build, recorded as one undo step through its setters.
void apply_setup(rtti::context& ctx, entt::handle owner, const ragdoll_build_result& build)
{
    const auto type = entt::resolve<ragdoll_component>();
    auto state_before = prefab_override_context::save_component_state(owner, type);
    auto& ragdoll = owner.get<ragdoll_component>();
    ragdoll.set_bodies(build.bodies);
    ragdoll.set_disabled_collisions(build.disabled_collisions);
    ctx.get_cached<editing_manager>().do_action(
        "Ragdoll Auto Setup",
        std::make_shared<entity_component_state_action_t>(owner, type, std::move(state_before)));
}
} // namespace ragdoll_auto_setup_detail

auto editor_actions::auto_setup_ragdoll(rtti::context& ctx, entt::handle owner, const ragdoll_build_options& options)
    -> ragdoll_auto_setup_result
{
    namespace detail = ragdoll_auto_setup_detail;
    ragdoll_auto_setup_result setup;
    setup.build.error = detail::find_setup_problem(ctx, owner, options);
    if(!setup.build.error.empty())
    {
        return setup;
    }
    setup.build = build_humanoid_ragdoll(owner.get<model_component>(), owner, options);
    if(!setup.build.ok || detail::is_same_setup(owner.get<ragdoll_component>(), setup.build))
    {
        return setup;
    }
    detail::apply_setup(ctx, owner, setup.build);
    setup.is_changed = true;
    return setup;
}

auto editor_actions::find_shape_for_model(entt::handle entity) -> hpp::optional<physics_compound_shape>
{
    const auto* model_comp = entity ? entity.try_get<model_component>() : nullptr;
    const auto asset = model_comp != nullptr ? model_comp->get_model().get_lod(0) : asset_handle<mesh>{};
    if(asset.id().empty())
    {
        return {};
    }
    const auto loaded = asset.get();
    if(!loaded || asset_handle<mesh>::is_empty(loaded) || !loaded->get_detail_bounds().is_populated())
    {
        return {};
    }
    // A built-in shape says in its source which generator made it; a model does not.
    mesh_shape shape;
    if(asset.extension() == ex::get_mesh_shape_format())
    {
        load_from_file(asset_actions::resolve_asset_source_path(asset.id()).string(), shape);
    }
    return make_shape_for_mesh(loaded->get_detail_bounds(), shape.kind);
}

void editor_actions::fit_physics_shapes_to_models(rtti::context& ctx, const std::vector<entt::handle>& entities)
{
    const auto type = entt::resolve<physics_component>();
    auto edits = std::make_shared<composite_action_t>();
    for(const auto entity : entities)
    {
        if(find_body_shape_problem(entity).empty())
        {
            continue;
        }
        const auto shape = find_shape_for_model(entity);
        if(!shape)
        {
            continue;
        }
        auto state_before = prefab_override_context::save_component_state(entity, type);
        entity.get<physics_component>().set_shapes({*shape});
        edits->add_sub_action(std::make_shared<entity_component_state_action_t>(entity, type, std::move(state_before)));
    }
    if(!edits->sub_actions.empty())
    {
        ctx.get_cached<editing_manager>().do_action("Fit Physics Shape To Model", edits);
    }
}

auto editor_actions::find_destructible_from_model_problem(rtti::context& ctx, entt::handle owner) -> std::string
{
    if(ctx.get_cached<play_mode>().is_active())
    {
        return "A Destructible is made from a model in edit mode only: stop play first.";
    }
    if(!owner || !owner.all_of<destructible_component, model_component>())
    {
        return "The entity needs a Destructible and a Model component.";
    }
    if(owner.get<model_component>().get_model().get_lod(0).id().empty())
    {
        return "The Model component draws no mesh yet. Pick its mesh first.";
    }
    return {};
}

auto editor_actions::make_destructible_from_model(rtti::context& ctx, entt::handle owner)
    -> destructible_from_model_result
{
    destructible_from_model_result made;
    made.error = find_destructible_from_model_problem(ctx, owner);
    if(!made.error.empty())
    {
        return made;
    }
    const auto model = owner.get<model_component>().get_model().get_lod(0);
    const auto* transform = owner.try_get<transform_component>();
    const math::vec3 scale = transform != nullptr ? transform->get_scale_global() : math::vec3(1.0f);
    made.asset = asset_actions::get_or_create_destructible_for_model(ctx, model, scale);
    if(!made.asset)
    {
        made.error = fmt::format("The Destructible of {} could not be saved in the project.", model.name());
        return made;
    }
    const auto type = entt::resolve<destructible_component>();
    auto state_before = prefab_override_context::save_component_state(owner, type);
    owner.get<destructible_component>().set_asset(made.asset);
    ctx.get_cached<editing_manager>().do_action(
        "Make Destructible From Model",
        std::make_shared<entity_component_state_action_t>(owner, type, std::move(state_before)));
    return made;
}

namespace post_process_material_detail
{
/// Adds or changes the entry of @p mat on @p materials. @return The entry's index.
auto apply_change(post_process_material_component& materials,
                  const asset_handle<material>& mat,
                  const post_process_material_change& change) -> size_t
{
    auto& entry = materials.add(mat);
    if(change.weight)
    {
        entry.weight = std::clamp(*change.weight, 0.0f, 1.0f);
    }
    if(change.enabled)
    {
        entry.enabled = *change.enabled;
    }
    if(change.overrides)
    {
        entry.set_material_instance(*change.overrides);
    }
    return size_t(&entry - materials.entries.data());
}

/// Whether running @p mat on @p target (empty: the scene's global volume) adds an entry rather than changing one.
auto adds_entry(scene& scn, entt::handle target, const asset_handle<material>& mat) -> bool
{
    const entt::handle holder = target ? target : defaults::find_global_volume(scn);
    const auto* materials = holder ? holder.try_get<post_process_material_component>() : nullptr;
    return materials == nullptr || materials->find(mat) == nullptr;
}
} // namespace post_process_material_detail

auto editor_actions::find_post_process_material_problem(rtti::context& ctx,
                                                        entt::handle target,
                                                        const asset_handle<material>& mat) -> std::string
{
    if(ctx.get_cached<play_mode>().is_active())
    {
        return "Post-process materials are added in edit mode: stop play first.";
    }
    const auto loaded = mat ? mat.get() : nullptr;
    if(!loaded || asset_handle<material>::is_empty(loaded) || get_material_domain(*loaded) != material_domain::post_process)
    {
        return "The material is not a Post Process material: its graph's output node must be Post Process Output.";
    }
    if(target && !target.any_of<volume_component, camera_component>())
    {
        return "The entity is neither a post process volume nor a camera: post-process materials run on one of those.";
    }
    return {};
}

void editor_actions::add_post_process_material_step(rtti::context& ctx,
                                                    scene& scn,
                                                    entt::handle target,
                                                    const asset_handle<material>& mat,
                                                    const post_process_material_change& change,
                                                    sequence_action_t& sequence,
                                                    post_process_material_placement& placement)
{
    namespace detail = post_process_material_detail;
    // What the first step found or made, for the second.
    struct step_state
    {
        entt::handle holder;
        bool has_entry{false};
    };
    auto state = std::make_shared<step_state>();
    const auto type = entt::resolve<post_process_material_component>();
    // The holder: the target or the scene's global volume, with the component added when it lacks it; or, with no
    // global volume, a Global Volume made with the entry on it.
    sequence.add_step(
        [&ctx, &scn, &placement, target, mat, change, state, type]() -> std::shared_ptr<editing_action_t>
        {
            state->holder = target ? target : defaults::find_global_volume(scn);
            placement.entity = state->holder;
            if(state->holder)
            {
                if(state->holder.all_of<post_process_material_component>())
                {
                    return nullptr;
                }
                return std::make_shared<entity_add_component_action_t>(state->holder, type);
            }
            placement.added = true;
            placement.created_volume = true;
            state->has_entry = true;
            return std::make_shared<create_entities_action_t>(
                [&ctx, &scn, &placement, mat, change]() -> entt::handle
                {
                    auto volume = defaults::create_volume_entity(ctx, scn, "Global Volume", volume_mode::global);
                    placement.index = detail::apply_change(volume.emplace<post_process_material_component>(), mat, change);
                    placement.entity = volume;
                    return volume;
                });
        });
    // The entry, added or changed: no step when that changes nothing.
    sequence.add_step(
        [&placement, mat, change, state, type]() -> std::shared_ptr<editing_action_t>
        {
            if(state->has_entry)
            {
                return nullptr;
            }
            auto& materials = state->holder.get<post_process_material_component>();
            placement.added = materials.find(mat) == nullptr;
            const auto state_before = prefab_override_context::save_component_state(state->holder, type);
            placement.index = detail::apply_change(materials, mat, change);
            if(prefab_override_context::save_component_state(state->holder, type) == state_before)
            {
                return nullptr;
            }
            return std::make_shared<entity_component_state_action_t>(state->holder, type, state_before);
        });
}

auto editor_actions::set_post_process_material(rtti::context& ctx,
                                               scene& scn,
                                               entt::handle target,
                                               const asset_handle<material>& mat,
                                               const post_process_material_change& change)
    -> post_process_material_placement
{
    post_process_material_placement placement;
    placement.error = find_post_process_material_problem(ctx, target, mat);
    if(!placement.error.empty())
    {
        return placement;
    }
    auto& em = ctx.get_cached<editing_manager>();
    // Undo steps also when the caller opened no undo scope (a panel button).
    const editing_manager::undo_scope scope(&em);
    const bool adds = post_process_material_detail::adds_entry(scn, target, mat);
    auto sequence = std::make_shared<sequence_action_t>();
    add_post_process_material_step(ctx, scn, target, mat, change, *sequence, placement);
    em.do_action(adds ? "Add Post Process Material" : "Edit Post Process Material", sequence);
    return placement;
}

auto editor_actions::find_post_process_material_removal_problem(rtti::context& ctx,
                                                                entt::handle target,
                                                                const asset_handle<material>& mat) -> std::string
{
    if(ctx.get_cached<play_mode>().is_active())
    {
        return "Post-process materials are removed in edit mode: stop play first.";
    }
    const auto* materials = target ? target.try_get<post_process_material_component>() : nullptr;
    if(materials == nullptr || materials->find(mat) == nullptr)
    {
        return "The entity runs no entry of that material.";
    }
    return {};
}

void editor_actions::add_remove_post_process_material_step(entt::handle target,
                                                           const asset_handle<material>& mat,
                                                           sequence_action_t& sequence)
{
    sequence.add_step(
        [target, mat]() -> std::shared_ptr<editing_action_t>
        {
            auto* materials = target ? target.try_get<post_process_material_component>() : nullptr;
            if(materials == nullptr)
            {
                return nullptr;
            }
            const auto type = entt::resolve<post_process_material_component>();
            const auto state_before = prefab_override_context::save_component_state(target, type);
            if(!materials->remove(mat))
            {
                return nullptr;
            }
            return std::make_shared<entity_component_state_action_t>(target, type, state_before);
        });
}

auto editor_actions::remove_post_process_material(rtti::context& ctx,
                                                  entt::handle target,
                                                  const asset_handle<material>& mat,
                                                  std::string& error) -> bool
{
    error = find_post_process_material_removal_problem(ctx, target, mat);
    if(!error.empty())
    {
        return false;
    }
    auto& em = ctx.get_cached<editing_manager>();
    // Undo steps also when the caller opened no undo scope (a panel button).
    const editing_manager::undo_scope scope(&em);
    auto sequence = std::make_shared<sequence_action_t>();
    add_remove_post_process_material_step(target, mat, *sequence);
    em.do_action("Remove Post Process Material", sequence);
    return true;
}

auto editor_actions::request_main_window_focus(rtti::context& ctx, std::string* error) -> bool
{
    if(!ctx.has<renderer>())
    {
        if(error)
        {
            *error = "Renderer is not available";
        }
        return false;
    }
    auto* main_window = ctx.get_cached<renderer>().get_main_window();
    if(!main_window)
    {
        if(error)
        {
            *error = "Main window is not available";
        }
        return false;
    }
    auto& window = main_window->get_window();
    if(!window.is_open())
    {
        if(error)
        {
            *error = "Main window is not open";
        }
        return false;
    }
    if(window.is_minimized())
    {
        window.restore();
    }
    window.show();
    window.raise();
    window.request_focus();
    return true;
}

auto editor_actions::resolve_import_items(const std::vector<std::string>& paths, const fs::path& target_path)
    -> std::vector<import_files_item>
{
    std::vector<import_files_item> items;
    items.reserve(paths.size());
    fs::error_code ec;
    for(const auto& path : paths)
    {
        import_files_item item{};
        fs::path source = fs::path(path).make_preferred();
        fs::path filename = source.filename();
        fs::path dest = target_path / filename;
        if(fs::equivalent(source, dest, ec))
        {
            continue;
        }
        item.source_path = source.generic_string();
        item.dest_path = dest.generic_string();
        item.is_directory = fs::is_directory(source, ec);
        const auto protocol = fs::convert_to_protocol(dest);
        if(!protocol.empty())
        {
            item.dest_key = protocol.generic_string();
        }
        items.push_back(std::move(item));
    }
    return items;
}

auto editor_actions::collect_overwritten_files(const std::vector<import_files_item>& items) -> std::vector<fs::path>
{
    std::vector<fs::path> files;
    const auto meta_ext = ex::get_meta_format();
    const auto add_existing = [&](const fs::path& dest)
    {
        // An error code of its own: the directory walk below stops on any error in ec.
        fs::error_code status_ec;
        if(dest.extension().generic_string() != meta_ext && fs::is_regular_file(dest, status_ec))
        {
            files.push_back(dest);
        }
    };
    for(const auto& item : items)
    {
        if(!item.is_directory)
        {
            add_existing(item.dest_path);
            continue;
        }
        const fs::path source_root(item.source_path);
        const fs::path dest_root(item.dest_path);
        fs::error_code ec;
        if(!fs::exists(dest_root, ec))
        {
            continue;
        }
        for(fs::recursive_directory_iterator it(source_root, ec), end; it != end && !ec; it.increment(ec))
        {
            if(it->is_regular_file(ec))
            {
                add_existing(dest_root / it->path().lexically_relative(source_root));
            }
        }
    }
    return files;
}

// Named, not anonymous: the unity build joins sources and their anonymous namespaces.
namespace import_files_detail
{
/// Whether an import leaves the file at @p dest as it is. An asset that is replaced keeps its .meta: the id in it is
/// what references name.
auto keeps_file(const fs::path& dest, import_existing existing) -> bool
{
    fs::error_code err;
    const bool is_replaceable = existing == import_existing::replace && dest.extension().generic_string() != ex::get_meta_format();
    return !is_replaceable && fs::exists(dest, err);
}

/// Copies a folder with all it holds over the one at @p dest, or into a new one.
void copy_folder(const fs::path& source, const fs::path& dest, import_existing existing, fs::error_code& err)
{
    fs::create_directories(dest, err);
    for(fs::recursive_directory_iterator it(source, err), end; !err && it != end; it.increment(err))
    {
        const fs::path target = dest / it->path().lexically_relative(source);
        if(it->is_directory())
        {
            fs::create_directories(target, err);
        }
        else if(!keeps_file(target, existing))
        {
            fs::copy_file(it->path(), target, fs::copy_options::overwrite_existing, err);
        }
        if(err)
        {
            return;
        }
    }
}

/// Copies one import entry to its place. A failure is logged.
auto copy_item(const import_files_item& item, import_existing existing) -> bool
{
    const fs::path source(item.source_path);
    const fs::path dest(item.dest_path);
    fs::error_code err;
    if(item.is_directory)
    {
        copy_folder(source, dest, existing, err);
    }
    else if(!keeps_file(dest, existing))
    {
        asset_writer::atomic_copy_file(source, dest, err);
    }
    if(err)
    {
        APPLOG_ERROR("{} was not imported. {}", fs::to_utf8_string(source), make_reason_sentence(err.message()));
        return false;
    }
    return true;
}

/// Keeps the files an import is about to replace in the project's trash. A failure is logged.
auto keep_replaced_files(const std::vector<import_files_item>& items) -> bool
{
    const auto replaced = editor_actions::collect_overwritten_files(items);
    if(replaced.empty())
    {
        return true;
    }
    std::string batch;
    std::string error;
    if(!asset_actions::copy_to_trash(replaced, batch, &error))
    {
        APPLOG_ERROR("Nothing was imported, because the files it replaces could not be kept in the trash. {}", error);
        return false;
    }
    APPLOG_INFO("Files replaced by the import: {}. The trash batch {} keeps them as they were.", replaced.size(), batch);
    return true;
}

/// Copies every entry, with the watcher paused for the whole batch, so a glTF with its .bin and textures is never
/// seen half copied.
auto copy_items(const std::vector<import_files_item>& items, import_existing existing) -> bool
{
    fs::watcher::scoped_pause pause_guard;
    if(existing == import_existing::replace && !keep_replaced_files(items))
    {
        return false;
    }
    bool are_all_copied = true;
    for(const auto& item : items)
    {
        APPLOG_INFO("Importing {0}", fs::to_utf8_string(fs::path(item.source_path).filename()));
        if(!copy_item(item, existing))
        {
            are_all_copied = false;
            continue;
        }
        // Ensure the watcher notices the full import even if OS events were coalesced.
        fs::watcher::touch(item.dest_path, item.is_directory);
    }
    return are_all_copied;
}
} // namespace import_files_detail

auto editor_actions::import_files(rtti::context& ctx,
                                  const std::vector<std::string>& paths,
                                  const fs::path& target_path,
                                  bool async,
                                  import_existing existing) -> import_files_result
{
    import_files_result result;
    fs::error_code ec;
    fs::create_directories(target_path, ec);
    result.items = resolve_import_items(paths, target_path);
    auto copy_batch = [items = result.items, existing]() -> bool
    {
        return import_files_detail::copy_items(items, existing);
    };
    if(async)
    {
        auto& ts = ctx.get_cached<threader>();
        auto job = ts.pool->schedule("Importing files", std::move(copy_batch));
        result.future = job.share();
    }
    else
    {
        const bool ok = copy_batch();
        result.future = tpp::make_ready_future<bool>(bool(ok)).share();
    }
    return result;
}

auto editor_actions::wait_import_jobs(import_files_result& result,
                                      std::chrono::milliseconds timeout) -> bool
{
    tpp::this_thread::register_this_thread();
    if(!result.future.valid())
    {
        return false;
    }
    const auto status = result.future.wait_for(timeout);
    if(status != std::future_status::ready)
    {
        return false;
    }
    return result.future.get();
}
} // namespace unravel
