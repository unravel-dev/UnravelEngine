#include "package_scripts.h"
#include "package_libraries.h"

#include <asset_compiler/script_missing_names.h>
#include <deploy/assembly_references.h>
#include <string_utils/utils.h>

#include <algorithm>
#include <unordered_set>

namespace unravel::packages
{
namespace
{
/// The name of the set of the package's own scripts, which no package can have.
constexpr const char* OWN_SCRIPT_SET = "_own";

/// The paths of the plan's files, as fs::make_path_key gives them; the included ones alone with `only_included`.
auto collect_planned_paths(const export_plan& plan, bool only_included) -> std::unordered_set<std::string>
{
    std::unordered_set<std::string> paths;
    for(const auto& entry : plan.entries)
    {
        if(entry.is_included || !only_included)
        {
            paths.insert(fs::make_path_key(entry.key));
        }
    }
    return paths;
}

/// The project's libraries that a build of the plan's scripts can use: all but those the export was told to leave out.
/// What the built scripts reference says which they need (add_used_libraries).
auto list_usable_libraries(const export_plan& plan) -> std::vector<asset_compiler::project_library>
{
    std::unordered_set<std::string> left_out;
    for(const auto& entry : plan.entries)
    {
        if(!entry.is_included)
        {
            left_out.insert(fs::make_path_key(entry.key));
        }
    }
    std::vector<asset_compiler::project_library> libraries;
    for(const auto& library : plan.scripts->get_libraries())
    {
        if(left_out.count(fs::make_path_key(library.key)) == 0)
        {
            libraries.push_back(library);
        }
    }
    return libraries;
}

/// The scripts to build: those of each package the plan's needs, then its own.
auto make_script_sets(const export_plan& plan) -> std::vector<asset_compiler::script_set>
{
    const auto needed = plan.packages->list_needed(plan.dependencies, plan.definition.name);
    const auto included = collect_planned_paths(plan, true);
    std::vector<asset_compiler::script_set> sets;
    for(const auto* package : needed)
    {
        auto set = make_package_set(*plan.packages, *package);
        for(const auto& script : plan.scripts->get_scripts())
        {
            if(script.package == package->name && included.count(fs::make_path_key(script.key)) == 0)
            {
                set.add(script.key, script.file);
            }
        }
        sets.push_back(std::move(set));
    }
    asset_compiler::script_set own;
    own.name = OWN_SCRIPT_SET;
    for(const auto* package : needed)
    {
        own.references.push_back(package->name);
    }
    for(const auto& script : plan.scripts->get_scripts())
    {
        if(included.count(fs::make_path_key(script.key)) != 0)
        {
            own.add(script.key, script.file);
        }
    }
    sets.push_back(std::move(own));
    return sets;
}

/// Whether the script declares a type the build missed, or, when it belongs to another package, a type of a namespace
/// the build missed: a using line needs the package whichever of its types the script names.
auto declares_missing_name(const project_script& script, const asset_compiler::missing_script_names& missing, bool is_provided)
    -> bool
{
    return std::any_of(script.types.begin(),
                       script.types.end(),
                       [&](const asset_compiler::declared_script_type& type)
                       {
                           return !missing.find_name_of(type).empty() || (is_provided && missing.is_namespace_missing(type));
                       });
}

/// Adds the script or the library `entry` to the plan and to `added`, or the package `provider` that brings it (null for
/// none) to those the plan's needs. Returns whether the plan has one more of either.
auto add_code(const export_entry& entry, const project_package* provider, export_plan& plan, std::vector<export_entry>& added) -> bool
{
    if(provider != nullptr)
    {
        return add_dependency(*provider, plan);
    }
    added.push_back(entry);
    plan.entries.push_back(entry);
    return true;
}

/**
 * @brief Adds to the plan the project's scripts that declare what a build missed, and for a script another package
 * brings, that package.
 * @param added Receives the scripts added.
 * @return Whether the plan has a script or a package more.
 */
auto add_missing_scripts(const asset_compiler::missing_script_names& missing, export_plan& plan, std::vector<export_entry>& added)
    -> bool
{
    bool is_changed = false;
    const auto planned = collect_planned_paths(plan, false);
    for(const auto& script : plan.scripts->get_scripts())
    {
        if(planned.count(fs::make_path_key(script.key)) != 0)
        {
            continue;
        }
        const auto* provider = find_code_provider(plan, script.key, script.uid);
        if(!declares_missing_name(script, missing, provider != nullptr))
        {
            continue;
        }
        const auto entry = make_export_entry(plan, script.key, script.uid, export_reason::script, "A script of the package");
        is_changed = add_code(entry, provider, plan, added) || is_changed;
    }
    return is_changed;
}

/// Lists the packages the folder's package.json names among those the plan's needs, as far as the project holds them:
/// a script can use one in a way that names none of its types, such as an extension method.
/// @return Whether the plan has a package more.
auto add_declared_dependencies(export_plan& plan) -> bool
{
    bool is_changed = false;
    for(const auto& declared : plan.definition.dependencies)
    {
        const auto* package = declared.name == plan.definition.name ? nullptr : plan.packages->find(declared.name);
        is_changed = (package != nullptr && add_dependency(*package, plan)) || is_changed;
    }
    return is_changed;
}

/// The names of the .NET and the native libraries that a package's scripts and libraries use, in lower case.
struct used_libraries
{
    std::unordered_set<std::string> dotnet;
    std::unordered_set<std::string> native;

    void add(const deployment::assembly_info& info)
    {
        for(const auto& name : info.references)
        {
            dotnet.insert(string_utils::to_lower(name));
        }
        for(const auto& name : info.native_libraries)
        {
            native.insert(asset_compiler::get_native_library_name(name));
        }
    }

    auto contains(const asset_compiler::project_library& library, const deployment::assembly_info& info) const -> bool
    {
        if(asset_compiler::is_native_library(library.kind))
        {
            return native.count(asset_compiler::get_native_library_name(library.file.filename().generic_string())) != 0;
        }
        return info.is_managed && dotnet.count(string_utils::to_lower(info.name)) != 0;
    }
};

/// What each .NET library of the project says of itself, in their order; nothing for a native one.
auto read_library_infos(const project_scripts& scripts) -> std::vector<deployment::assembly_info>
{
    std::vector<deployment::assembly_info> infos;
    for(const auto& library : scripts.get_libraries())
    {
        const bool is_dotnet = library.kind == asset_compiler::library_kind::dotnet;
        infos.push_back(is_dotnet ? deployment::read_assembly_info(library.file) : deployment::assembly_info{});
    }
    return infos;
}

/**
 * @brief Adds to the plan the project's libraries that the package's built scripts and its .NET libraries use, those for
 * other platforms too, and for a library another package brings, that package.
 * @param infos read_library_infos of the project.
 * @param added Receives the libraries added.
 * @return Whether the plan has a library or a package more.
 */
auto add_used_libraries(const asset_compiler::script_checker& checker,
                        const std::vector<deployment::assembly_info>& infos,
                        export_plan& plan,
                        std::vector<export_entry>& added) -> bool
{
    const auto planned = collect_planned_paths(plan, false);
    const auto included = collect_planned_paths(plan, true);
    const auto& libraries = plan.scripts->get_libraries();
    used_libraries used;
    for(const bool is_editor : {false, true})
    {
        used.add(deployment::read_assembly_info(checker.get_library_file(OWN_SCRIPT_SET, is_editor)));
    }
    for(std::size_t index = 0; index < libraries.size(); ++index)
    {
        if(included.count(fs::make_path_key(libraries[index].key)) != 0)
        {
            used.add(infos[index]);
        }
    }
    bool is_changed = false;
    for(std::size_t index = 0; index < libraries.size(); ++index)
    {
        const auto& library = libraries[index];
        if(planned.count(fs::make_path_key(library.key)) != 0 || !used.contains(library, infos[index]))
        {
            continue;
        }
        const auto entry = make_export_entry(plan, library.key, library.uid, export_reason::library, "The code of the package");
        is_changed = add_code(entry, find_code_provider(plan, library.key, library.uid), plan, added) || is_changed;
    }
    return is_changed;
}

auto list_global_types(const export_plan& plan) -> std::vector<std::string>
{
    const auto included = collect_planned_paths(plan, true);
    std::vector<std::string> names;
    for(const auto& script : plan.scripts->get_scripts())
    {
        if(included.count(fs::make_path_key(script.key)) == 0)
        {
            continue;
        }
        for(const auto& type : script.types)
        {
            if(type.full_name.find('.') == std::string::npos)
            {
                names.push_back(type.full_name);
            }
        }
    }
    return names;
}
} // namespace

auto resolve_scripts(export_plan plan) -> script_resolution
{
    script_resolution resolution;
    asset_compiler::script_checker checker;
    const auto library_infos = read_library_infos(*plan.scripts);
    while(true)
    {
        auto check = checker.check(make_script_sets(plan), list_usable_libraries(plan));
        resolution.builds = check.builds;
        resolution.errors = std::move(check.errors);
        const bool is_own_failure = check.failed_set == OWN_SCRIPT_SET;
        if(!check.builds && !is_own_failure)
        {
            resolution.failed_package = plan.packages->find(check.failed_set)->get_title();
        }
        bool is_retried = false;
        if(check.builds)
        {
            is_retried = add_used_libraries(checker, library_infos, plan, resolution.added_entries);
        }
        else if(is_own_failure)
        {
            const asset_compiler::missing_script_names missing(resolution.errors);
            is_retried = add_missing_scripts(missing, plan, resolution.added_entries) || add_declared_dependencies(plan);
        }
        if(!is_retried)
        {
            break;
        }
    }
    resolution.global_types = list_global_types(plan);
    resolution.dependencies = std::move(plan.dependencies);
    return resolution;
}

auto format_compiler_message(const asset_compiler::script_compilation_entry& entry) -> std::string
{
    // The compiler repeats the file and the code before the text: "C:\...\Game.cs(12,5): error CS0246: The type ...".
    std::string text = entry.msg;
    const auto code = text.find(entry.code + ": ");
    if(!entry.code.empty() && code != std::string::npos)
    {
        text = text.substr(code + entry.code.size() + 2);
    }
    const auto name = fs::path(entry.file).filename().string();
    return name.empty() ? text : name + " line " + std::to_string(entry.line) + ": " + text;
}

} // namespace unravel::packages
