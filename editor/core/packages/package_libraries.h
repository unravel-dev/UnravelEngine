#pragma once

#include "project_packages.h"

#include <asset_compiler/script_library_build.h>

#include <string>
#include <vector>

namespace unravel
{
class asset_manager;
}

/// Which packages of a project build their scripts into script libraries of their own instead of the project's
/// (Own Script Library): the project's scripts can use theirs, they cannot use the project's.
namespace unravel::packages
{

/// The set of a package's scripts, with the packages it can use and no scripts yet.
auto make_package_set(const project_packages& packages, const project_package& package) -> asset_compiler::script_set;

/// The scripts of the open project's packages that have libraries of their own as they are now, a set for each, after the
/// sets it can use. Any thread.
auto list_own_sets(asset_manager& am) -> std::vector<asset_compiler::script_set>;

/// Builds a script library of the open project as script_system::library_builder does, the packages with libraries of
/// their own into its parts. Slow (it runs the C# compiler); any thread.
auto build_script_library(asset_manager& am, const std::string& library, const fs::path& output, uint32_t flags) -> bool;

/// Whether a package's Own Script Library can be turned on or off.
struct own_library_check
{
    /// Why it cannot, a sentence; empty when it can.
    std::string reason;
    /// The compiler's errors, when the project's scripts would not build that way.
    std::vector<asset_compiler::script_compilation_entry> errors;

    auto is_possible() const -> bool
    {
        return reason.empty();
    }
};

/// Why a package has a script library of its own whatever its option says: `dependent`, the title of one that has, needs it.
auto describe_needed_library(const std::string& dependent) -> std::string;

/**
 * @brief Checks what turning the Own Script Library of the package `name` on or off (`is_own`) would do: the packages
 *        that need it, the types two libraries would share, then a build of the project's scripts that way in a folder
 *        of its own. Changes nothing. Slow (it runs the C# compiler); any thread.
 */
auto check_own_library(const fs::path& project_root,
                       const package_registry& registry,
                       const asset_database::database_t& database,
                       const std::string& name,
                       bool is_own) -> own_library_check;

} // namespace unravel::packages
