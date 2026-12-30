#pragma once

#include <engine/assets/asset_storage.h>
#include <engine/settings/target_platform.h>
#include <filesystem/filesystem.h>
#include <hpp/string_view.hpp>

#include <cstdint>
#include <string>
#include <vector>

/// The libraries a project holds among its assets (.dll, .so, .dylib): .NET ones its scripts are built against, and native
/// ones they call into.
namespace unravel::asset_compiler
{

/// What runs a library.
enum class library_kind : std::uint8_t
{
    /// No library, or one for a platform the engine does not run on.
    unknown,
    dotnet,
    windows,
    linux_desktop,
    macos,
    android,
};

/// Reads what kind of library a file is from its header, whatever its name.
auto read_library_kind(const fs::path& file) -> library_kind;
/// The kind of a library whose bytes, or the first of them, are `bytes`.
auto detect_library_kind(hpp::string_view bytes) -> library_kind;
/// The kind of the native libraries this program can load.
auto get_host_library_kind() -> library_kind;
/// The kind of the native libraries a build for `platform` can load; unknown when it loads none.
auto get_native_library_kind(target_platform platform) -> library_kind;
/// Whether a library is native code.
auto is_native_library(library_kind kind) -> bool;

/// The name code imports a native library by, whatever the platform its file is for: "physx" for "libphysx.so",
/// "physx.dll" and "physx". Lower case, as a file system that ignores case finds it.
auto get_native_library_name(const std::string& file_name) -> std::string;

/// A library among the project's assets.
struct project_library
{
    std::string key;
    hpp::uuid uid{};
    fs::path file;
    library_kind kind{};
    /// It lies below a folder of editor scripts: only they use it, and the game does not get it.
    bool is_editor{};
};

/// Whether an asset key or a path names a library, by its extension.
auto is_library_key(const std::string& key) -> bool;

/// The libraries of the project in `project_root` whose assets `database` lists, by key.
auto list_project_libraries(const fs::path& project_root, const asset_database::database_t& database)
    -> std::vector<project_library>;

/// The libraries of `kind` among `libraries`, by key: the editor's alone, or the game's alone. None of the unknown kind.
/// Scripts find a library by its file name, so of two with one name only the first is given, and an editor's gives way to
/// a game's, which editor scripts use too.
auto pick_libraries(const std::vector<project_library>& libraries, library_kind kind, bool is_editor) -> std::vector<project_library>;

/// A library scripts do not get, because they find another one by its name.
struct shadowed_library
{
    project_library library;
    project_library used;
};

/// Each library that pick_libraries leaves out for its name.
auto list_shadowed_libraries(const std::vector<project_library>& libraries) -> std::vector<shadowed_library>;

/// Logs a warning for each library that scripts cannot use: another one has its name, or it is of no known kind.
void warn_about_unusable_libraries(const std::vector<project_library>& libraries);

/// The files of the .NET libraries that the scripts of the game, or of the editor (`is_editor`), are built against. The
/// editor's use the game's too.
auto get_library_references(const std::vector<project_library>& libraries, bool is_editor) -> std::vector<fs::path>;

/// Makes `folder` hold exactly the files of `libraries` among the libraries in it. False when one could not be written or
/// removed (logged).
auto install_libraries_into(const std::vector<project_library>& libraries, const fs::path& folder) -> bool;

/**
 * @brief Makes the plugin folders of the script library at `script_library` (script_system::get_plugin_folder) hold
 *        exactly these libraries, where its scripts find them. A file that is there already is not written again.
 * @return False when one could not be written or removed (logged).
 */
auto install_libraries(const std::vector<project_library>& dotnet_libraries,
                       const std::vector<project_library>& native_libraries,
                       const fs::path& script_library) -> bool;

} // namespace unravel::asset_compiler
