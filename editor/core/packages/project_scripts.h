#pragma once

#include "project_packages.h"

#include <asset_compiler/project_libraries.h>
#include <asset_compiler/script_source_types.h>

#include <string>
#include <unordered_map>
#include <vector>

namespace unravel::packages
{

/// A script of the project and what its source declares.
struct project_script
{
    std::string key;
    hpp::uuid uid{};
    fs::path file;
    /// The name of the package it belongs to; empty for one of the project's own.
    std::string package;
    std::vector<asset_compiler::declared_script_type> types;
};

/// The scripts of a project and the types they declare, read from their sources: they answer for scripts that do not
/// compile too. With them, the libraries they can use.
class project_scripts
{
public:
    project_scripts() = default;
    /// Reads every script and library of `database`: slow in a large project, any thread.
    project_scripts(const fs::path& project_root,
                    const asset_database::database_t& database,
                    const project_packages& packages);

    /// By key.
    auto get_scripts() const -> const std::vector<project_script>&
    {
        return scripts_;
    }
    /// By key.
    auto get_libraries() const -> const std::vector<asset_compiler::project_library>&
    {
        return libraries_;
    }
    /// The scripts that declare the type `full_name`, or the type it is nested in ("Game.Player+State").
    auto find_declaring(const std::string& full_name) const -> std::vector<const project_script*>;

private:
    std::vector<project_script> scripts_;
    std::vector<asset_compiler::project_library> libraries_;
    std::unordered_multimap<std::string, std::size_t> scripts_by_type_;
};

/// Where a project asset's source is on disk, from the project's folder: no protocol needs to be registered.
auto get_source_path(const fs::path& project_root, const std::string& key) -> fs::path;

} // namespace unravel::packages
