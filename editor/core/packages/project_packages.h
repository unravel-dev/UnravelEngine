#pragma once

#include "package_manifest.h"
#include "package_registry.h"

#include <engine/assets/asset_storage.h>

#include <string>
#include <unordered_map>
#include <vector>

namespace unravel::packages
{

/// A package the project holds: one it installed, or one whose source folder (the folder with its package.json) it has.
struct project_package
{
    std::string name;
    std::string display_name;
    std::string version;
    /// Its source folder's path below the data folder; empty when the project does not have it.
    std::string source_root;
    std::vector<package_dependency> dependencies;
    /// Its Own Script Library is on; one that is off can need a library all the same (project_packages::has_own_library).
    bool own_script_library{};

    auto get_title() const -> const std::string&
    {
        return display_name.empty() ? name : display_name;
    }
};

/**
 * @brief The packages a project holds, and which of them each of its files belongs to.
 *
 * A file a package installed belongs to it wherever it is now, as the registry knows it by its id. Any other file
 * belongs to the package whose source folder it lies in, the innermost when folders lie in each other.
 */
class project_packages
{
public:
    project_packages() = default;
    /// Looks for package.json files in the folders above the assets of `database`: reads the disk, any thread.
    project_packages(const fs::path& project_root,
                     const package_registry& registry,
                     const asset_database::database_t& database);

    auto find(const std::string& name) const -> const project_package*;
    /// The package the file `key` with the id `uid` belongs to; null for one of the project's own.
    auto find_owner(const std::string& key, const hpp::uuid& uid) const -> const project_package*;
    /// The packages that need the package `name`.
    auto find_dependents(const std::string& name) const -> std::vector<const project_package*>;
    /// The packages `dependencies` name and the ones those need, each after the ones it needs. Packages the project does
    /// not hold are left out, and so is the package `except`.
    auto list_needed(const std::vector<package_dependency>& dependencies, const std::string& except) const
        -> std::vector<const project_package*>;

    /// Whether the package's scripts build into libraries of their own: it says so, or a package that does needs it.
    auto has_own_library(const std::string& name) const -> bool;
    /// A package that needs the package `name` and has a library of its own whether or not that one asks for one; null
    /// when there is none.
    auto find_own_library_dependent(const std::string& name) const -> const project_package*;
    /// The packages with libraries of their own, each after the ones it needs.
    auto list_with_own_library() const -> std::vector<const project_package*>;
    /// Turns the Own Script Library of the package `name` on or off, here alone.
    void set_own_library(const std::string& name, bool is_own);

private:
    void add_installed(const package_registry& registry);
    void add_source_folders(const fs::path& project_root, const asset_database::database_t& database);
    void add_source_folder(const std::string& root, const package_manifest& definition);
    void add_needed(const std::vector<package_dependency>& dependencies,
                    std::vector<std::string>& visited,
                    std::vector<const project_package*>& needed) const;
    /// The packages with libraries of their own, were the package `except` not to ask for one.
    auto list_with_own_library_but(const std::string& except) const -> std::vector<const project_package*>;
    auto find_index(const std::string& name) const -> std::size_t;

    std::vector<project_package> packages_;
    /// The package that installed a file, by the file's id.
    std::unordered_map<hpp::uuid, std::size_t> installed_owners_;
    /// The package a source folder is of, by the folder's path below the data folder, as fs::make_path_key gives it.
    std::unordered_map<std::string, std::size_t> source_owners_;
};

} // namespace unravel::packages
