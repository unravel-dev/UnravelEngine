#include "project_packages.h"
#include "package_export.h"

#include <algorithm>
#include <set>

namespace unravel::packages
{
namespace
{
/// The folder a data-folder path lies in ("Kit/Ui/A.cs" -> "Kit/Ui"); empty for one directly in the data folder.
auto get_folder_above(const std::string& path) -> std::string
{
    const auto slash = path.rfind('/');
    return slash == std::string::npos ? std::string{} : path.substr(0, slash);
}
} // namespace

project_packages::project_packages(const fs::path& project_root,
                                   const package_registry& registry,
                                   const asset_database::database_t& database)
{
    add_installed(registry);
    add_source_folders(project_root, database);
}

void project_packages::add_installed(const package_registry& registry)
{
    for(const auto& installed : registry.packages)
    {
        for(const auto& file : installed.files)
        {
            installed_owners_.emplace(file.uid, packages_.size());
        }
        project_package package;
        package.name = installed.name;
        package.display_name = installed.display_name;
        package.version = installed.version;
        package.dependencies = installed.dependencies;
        package.own_script_library = installed.own_script_library;
        packages_.push_back(std::move(package));
    }
}

void project_packages::add_source_folders(const fs::path& project_root, const asset_database::database_t& database)
{
    std::set<std::string> folders;
    for(const auto& [uid, meta] : database)
    {
        // The folders above one already known are known too.
        for(auto folder = get_folder_above(get_data_path(meta.location)); !folder.empty() && folders.insert(folder).second;)
        {
            folder = get_folder_above(folder);
        }
    }
    for(const auto& folder : folders)
    {
        const auto file = get_definition_path(project_root, folder);
        fs::error_code ec;
        package_manifest definition;
        std::string err;
        if(fs::exists(file, ec) && load_manifest(file, definition, err) && check_package_name(definition.name).empty())
        {
            add_source_folder(folder, definition);
        }
    }
}

void project_packages::add_source_folder(const std::string& root, const package_manifest& definition)
{
    auto index = find_index(definition.name);
    if(index == packages_.size())
    {
        packages_.push_back({.name = definition.name});
    }
    // The source describes the package as it is now; an installed record, as it was imported.
    auto& package = packages_[index];
    package.display_name = definition.display_name;
    package.version = definition.version;
    package.source_root = root;
    package.dependencies = definition.dependencies;
    package.own_script_library = definition.own_script_library;
    source_owners_.emplace(fs::make_path_key(root), index);
}

auto project_packages::find_index(const std::string& name) const -> std::size_t
{
    const auto found = std::find_if(packages_.begin(),
                                    packages_.end(),
                                    [&name](const project_package& package)
                                    {
                                        return package.name == name;
                                    });
    return std::size_t(found - packages_.begin());
}

auto project_packages::find(const std::string& name) const -> const project_package*
{
    const auto index = find_index(name);
    return index == packages_.size() ? nullptr : &packages_[index];
}

auto project_packages::find_owner(const std::string& key, const hpp::uuid& uid) const -> const project_package*
{
    if(const auto installed = installed_owners_.find(uid); installed != installed_owners_.end())
    {
        return &packages_[installed->second];
    }
    if(source_owners_.empty())
    {
        return nullptr;
    }
    for(auto folder = get_folder_above(get_data_path(key)); !folder.empty(); folder = get_folder_above(folder))
    {
        if(const auto source = source_owners_.find(fs::make_path_key(folder)); source != source_owners_.end())
        {
            return &packages_[source->second];
        }
    }
    return nullptr;
}

auto project_packages::find_dependents(const std::string& name) const -> std::vector<const project_package*>
{
    std::vector<const project_package*> dependents;
    for(const auto& package : packages_)
    {
        if(find_dependency(package.dependencies, name) != nullptr)
        {
            dependents.push_back(&package);
        }
    }
    return dependents;
}

auto project_packages::list_needed(const std::vector<package_dependency>& dependencies, const std::string& except) const
    -> std::vector<const project_package*>
{
    std::vector<const project_package*> needed;
    std::vector<std::string> visited{except};
    add_needed(dependencies, visited, needed);
    return needed;
}

auto project_packages::list_with_own_library() const -> std::vector<const project_package*>
{
    return list_with_own_library_but({});
}

auto project_packages::list_with_own_library_but(const std::string& except) const -> std::vector<const project_package*>
{
    std::vector<const project_package*> own;
    std::vector<std::string> visited;
    for(const auto& package : packages_)
    {
        if(package.own_script_library && package.name != except)
        {
            add_needed({{.name = package.name}}, visited, own);
        }
    }
    return own;
}

auto project_packages::has_own_library(const std::string& name) const -> bool
{
    const auto own = list_with_own_library();
    return std::any_of(own.begin(),
                       own.end(),
                       [&name](const project_package* package)
                       {
                           return package->name == name;
                       });
}

auto project_packages::find_own_library_dependent(const std::string& name) const -> const project_package*
{
    for(const auto* package : list_with_own_library_but(name))
    {
        if(package->name != name && find_dependency(package->dependencies, name) != nullptr)
        {
            return package;
        }
    }
    return nullptr;
}

void project_packages::set_own_library(const std::string& name, bool is_own)
{
    if(const auto index = find_index(name); index != packages_.size())
    {
        packages_[index].own_script_library = is_own;
    }
}

void project_packages::add_needed(const std::vector<package_dependency>& dependencies,
                                  std::vector<std::string>& visited,
                                  std::vector<const project_package*>& needed) const
{
    for(const auto& dependency : dependencies)
    {
        const auto* package = find(dependency.name);
        if(package == nullptr || std::find(visited.begin(), visited.end(), dependency.name) != visited.end())
        {
            continue;
        }
        visited.push_back(dependency.name);
        add_needed(package->dependencies, visited, needed);
        needed.push_back(package);
    }
}

} // namespace unravel::packages
