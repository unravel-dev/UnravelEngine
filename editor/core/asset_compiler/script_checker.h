#pragma once

#include "script_library_build.h"

#include <map>
#include <set>
#include <string>
#include <vector>

namespace unravel::asset_compiler
{

/// What a check of script sets found.
struct script_check
{
    bool builds{true};
    /// The first set that does not build; empty when all do.
    std::string failed_set;
    /// The compiler's errors of that set.
    std::vector<script_compilation_entry> errors;
};

/**
 * @brief Builds sets of scripts apart from the project's libraries, into a temporary folder that goes with the checker:
 *        whether scripts build without the rest of the project.
 *
 * A set is built against the engine's library and the sets it references, its editor scripts against its game scripts
 * and the editor's API too. A check builds only the libraries whose scripts or references changed since the last one.
 */
class script_checker
{
public:
    /// Builds the sets in their order, in which a set comes after those it references, up to the first that fails.
    /// Every set can use the .NET ones among `libraries`. Slow (it runs the C# compiler); any thread.
    auto check(const std::vector<script_set>& sets, const std::vector<project_library>& libraries) -> script_check;
    /// The game or the editor library the last check built of a set. A set without such scripts has no file.
    auto get_library_file(const std::string& set_name, bool is_editor) const -> fs::path;

private:
    /// Builds a library of @p set, unless the one an earlier check built is still good.
    auto build(const script_set& set,
               bool is_editor,
               const std::vector<project_library>& libraries,
               std::vector<script_compilation_entry>& errors) -> bool;

    /// One per checker: checks may run side by side.
    script_temp_folder folder_{"unravel-script-check-"};
    /// What each library in the folder was built from, by its file.
    std::map<fs::path, script_build> built_;
    /// The libraries the check under way built.
    std::set<fs::path> new_libraries_;
};

} // namespace unravel::asset_compiler
