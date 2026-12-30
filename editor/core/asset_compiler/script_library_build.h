#pragma once

#include "asset_compiler.h"
#include "project_libraries.h"

#include <functional>
#include <string>
#include <vector>

namespace unravel::asset_compiler
{

/// Scripts that belong together: a package's, or a project's. They build into a library for the game and one for the
/// editor.
struct script_set
{
    /// Unique among the sets it is used with.
    std::string name;
    std::vector<fs::path> game_scripts;
    /// The scripts below a folder of editor scripts.
    std::vector<fs::path> editor_scripts;
    /// The names of the sets its scripts can use.
    std::vector<std::string> references;

    auto operator==(const script_set&) const -> bool = default;

    auto get_scripts(bool is_editor) const -> const std::vector<fs::path>&
    {
        return is_editor ? editor_scripts : game_scripts;
    }
    /// Adds the script `file` to the library its asset key builds into.
    void add(const std::string& key, const fs::path& file);
};

/// Where the game or the editor library of a set is, by the set's name.
using script_set_file = std::function<fs::path(const std::string& name, bool is_editor)>;

/// The libraries the game or the editor library of `set` is built against: the engine's, those of the sets it uses, and
/// for editor scripts the editor's and the set's own game library too. A library without scripts has no file.
auto get_set_references(const script_set& set, bool is_editor, const script_set_file& get_file) -> std::vector<fs::path>;

/// A folder of its own below the computer's temporary one, removed with what it holds when this goes.
class script_temp_folder
{
public:
    /// @param prefix What its name begins with; the rest is unique.
    explicit script_temp_folder(const std::string& prefix);
    ~script_temp_folder();
    script_temp_folder(const script_temp_folder&) = delete;
    auto operator=(const script_temp_folder&) -> script_temp_folder& = delete;

    auto get_path() const -> const fs::path&
    {
        return path_;
    }

private:
    fs::path path_;
};

/**
 * @brief Builds the script library `library` from its scripts, against the libraries it references, into `output`
 *        (flags: script_library::compilation_flags), and records its diagnostics. A library without scripts builds no
 *        file and succeeds, but the engine's needs scripts. The project's libraries are built against its .NET libraries,
 *        and those and its native ones for this computer are installed beside `output` (install_libraries). Slow (it runs
 *        the C# compiler); any thread.
 * @param own_sets Scripts of the project that build into parts of its libraries (script_system::get_library_part_file),
 *        each set after those it references. They cannot use the project's other scripts, which can use theirs. A part
 *        whose scripts and references did not change is not compiled again.
 */
auto build_script_library(asset_manager& am,
                          const std::string& library,
                          const std::vector<script_set>& own_sets,
                          const fs::path& output,
                          uint32_t flags) -> bool;

} // namespace unravel::asset_compiler
