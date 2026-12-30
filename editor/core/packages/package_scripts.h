#pragma once

#include "package_export.h"

#include <asset_compiler/script_checker.h>

#include <string>
#include <vector>

namespace unravel::packages
{

/// What building a package's scripts on their own, as another project would, found.
struct script_resolution
{
    bool builds{true};
    /// The title of the needed package whose scripts do not build; empty when they are the package's own that do not.
    std::string failed_package;
    std::vector<asset_compiler::script_compilation_entry> errors;
    /// Scripts and libraries the plan did not have that the package's scripts and libraries use.
    std::vector<export_entry> added_entries;
    /// The packages this one needs: those the plan had, and those whose scripts its scripts use.
    std::vector<package_dependency> dependencies;
    /// The full names of the types the package's scripts declare outside any namespace.
    std::vector<std::string> global_types;
};

/**
 * @brief Builds the included scripts of an export plan with those of the packages it needs. While the build misses
 * types, adds the project's scripts that declare them, or the packages those scripts belong to, then the packages the
 * folder's package.json names, and builds again. Then adds the project's .NET and native libraries that the built
 * scripts and the package's libraries use, or the packages those belong to. Slow (it runs the C# compiler); any thread.
 */
auto resolve_scripts(export_plan plan) -> script_resolution;

/// A compiler message as a person reads it: "Game.cs line 12: The type ... could not be found."
auto format_compiler_message(const asset_compiler::script_compilation_entry& entry) -> std::string;

} // namespace unravel::packages
