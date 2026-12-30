#include "package_libraries.h"
#include "project_scripts.h"

#include <asset_compiler/script_checker.h>
#include <engine/assets/asset_manager.h>
#include <engine/scripting/ecs/systems/script_system.h>
#include <engine/scripting/script.h>

#include <logging/logging.h>

#include <algorithm>
#include <map>
#include <utility>

namespace unravel::packages
{
namespace
{
/// The name of the set of the project's own scripts, which no package can have.
constexpr const char* PROJECT_SCRIPT_SET = "_project";

/// The scripts the asset manager holds for the open project.
auto collect_script_assets(asset_manager& am) -> asset_database::database_t
{
    asset_database::database_t scripts;
    for(const auto& asset : am.get_assets<script>("app"))
    {
        if(asset)
        {
            auto& meta = scripts[asset.uid()];
            meta.location = asset.id();
        }
    }
    return scripts;
}

/// A set for each package that has a library of its own, after the sets it can use, with no scripts yet.
auto make_own_sets(const project_packages& packages) -> std::vector<asset_compiler::script_set>
{
    std::vector<asset_compiler::script_set> sets;
    for(const auto* package : packages.list_with_own_library())
    {
        sets.push_back(make_package_set(packages, *package));
    }
    return sets;
}

/// The set of the package `name`; null when its scripts build with the project's.
auto find_set(std::vector<asset_compiler::script_set>& sets, const std::string& name) -> asset_compiler::script_set*
{
    const auto set = std::find_if(sets.begin(),
                                  sets.end(),
                                  [&name](const asset_compiler::script_set& candidate)
                                  {
                                      return candidate.name == name;
                                  });
    return set != sets.end() ? &*set : nullptr;
}

/// The project's scripts by the library they build into: the own sets, then the set of the project's library.
auto make_layout(const project_packages& packages, const project_scripts& scripts) -> std::vector<asset_compiler::script_set>
{
    auto sets = make_own_sets(packages);
    asset_compiler::script_set project;
    project.name = PROJECT_SCRIPT_SET;
    for(const auto& set : sets)
    {
        project.references.push_back(set.name);
    }
    for(const auto& script : scripts.get_scripts())
    {
        auto* set = find_set(sets, script.package);
        (set != nullptr ? *set : project).add(script.key, script.file);
    }
    sets.push_back(std::move(project));
    return sets;
}

/// A partial type whose scripts would build into different libraries; empty when there is none.
auto find_split_type(const project_packages& packages, const project_scripts& scripts) -> std::string
{
    // Where each partial type is: the package whose library has it, empty for the project's. A type of game scripts and
    // one of editor scripts are never the same.
    std::map<std::pair<std::string, bool>, std::string> owners;
    for(const auto& script : scripts.get_scripts())
    {
        const auto owner = packages.has_own_library(script.package) ? script.package : std::string{};
        const bool is_editor = asset_compiler::is_editor_script_key(script.key);
        for(const auto& type : script.types)
        {
            if(type.is_partial && owners.emplace(std::pair(type.full_name, is_editor), owner).first->second != owner)
            {
                return type.full_name;
            }
        }
    }
    return {};
}
} // namespace

auto make_package_set(const project_packages& packages, const project_package& package) -> asset_compiler::script_set
{
    asset_compiler::script_set set;
    set.name = package.name;
    for(const auto* needed : packages.list_needed(package.dependencies, package.name))
    {
        set.references.push_back(needed->name);
    }
    return set;
}

auto describe_needed_library(const std::string& dependent) -> std::string
{
    return fmt::format("{} has a script library of its own and uses this package, which needs one then too.", dependent);
}

auto list_own_sets(asset_manager& am) -> std::vector<asset_compiler::script_set>
{
    const auto project_root = fs::resolve_protocol("app:/");
    package_registry registry;
    std::string err;
    if(!load_registry(get_registry_path(project_root), registry, err))
    {
        APPLOG_WARNING("The packages' scripts build into the project's script library. {}", err);
    }
    const auto scripts = collect_script_assets(am);
    const project_packages packages(project_root, registry, scripts);
    auto sets = make_own_sets(packages);
    if(sets.empty())
    {
        return sets;
    }
    // By key: the same scripts give the same build whatever order the asset manager lists them in.
    std::vector<std::pair<std::string, hpp::uuid>> keys;
    for(const auto& [uid, meta] : scripts)
    {
        keys.emplace_back(meta.location, uid);
    }
    std::sort(keys.begin(), keys.end());
    for(const auto& [key, uid] : keys)
    {
        const auto* owner = packages.find_owner(key, uid);
        if(auto* set = owner != nullptr ? find_set(sets, owner->name) : nullptr)
        {
            set->add(key, fs::resolve_protocol(key));
        }
    }
    return sets;
}

auto build_script_library(asset_manager& am, const std::string& library, const fs::path& output, uint32_t flags) -> bool
{
    const bool is_project_library = script_system::get_library_protocol(library) == "app";
    const auto own_sets = is_project_library ? list_own_sets(am) : std::vector<asset_compiler::script_set>{};
    return asset_compiler::build_script_library(am, library, own_sets, output, flags);
}

auto check_own_library(const fs::path& project_root,
                       const package_registry& registry,
                       const asset_database::database_t& database,
                       const std::string& name,
                       bool is_own) -> own_library_check
{
    project_packages packages(project_root, registry, database);
    packages.set_own_library(name, is_own);
    const auto* package = packages.find(name);
    if(package == nullptr)
    {
        return {.reason = "The project does not have the package " + name + "."};
    }
    if(const auto* dependent = packages.find_own_library_dependent(name); dependent != nullptr && !is_own)
    {
        return {.reason = describe_needed_library(dependent->get_title())};
    }
    const project_scripts scripts(project_root, database, packages);
    if(const auto type = is_own ? find_split_type(packages, scripts) : std::string{}; !type.empty())
    {
        return {.reason = fmt::format("Scripts that would build into different libraries declare the partial type {} "
                                      "together, and a type cannot span two script libraries.",
                                      type)};
    }
    asset_compiler::script_checker checker;
    auto check = checker.check(make_layout(packages, scripts), scripts.get_libraries());
    if(check.builds)
    {
        return {};
    }
    const auto* failed = packages.find(check.failed_set);
    return {.reason = fmt::format("The scripts of {} would not build that way.",
                                  failed == nullptr ? "the project" : failed->get_title()),
            .errors = std::move(check.errors)};
}

} // namespace unravel::packages
