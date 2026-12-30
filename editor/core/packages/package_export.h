#pragma once

#include "package_manifest.h"
#include "project_packages.h"
#include "project_scripts.h"

#include <deploy/content.h>

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace unravel::packages
{

/// What an export reads, taken on the main thread so the planning runs on any thread.
struct export_source
{
    deployment::content_source content;
    /// The engine's script components, by full name, with the asset key of each one's file.
    std::unordered_map<std::string, std::string> engine_components;
};

/// Why a file goes into a package.
enum class export_reason : std::uint8_t
{
    /// It lies in the package's folder.
    in_folder,
    /// A file of the package references it.
    referenced,
    /// It defines a script type a scene or prefab of the package uses.
    script,
    /// A .NET or native library the package's scripts or libraries use.
    library,
};

/// A file an export can put into the package.
struct export_entry
{
    std::string key;
    /// Its path below the data folder: where the package installs it.
    std::string path;
    hpp::uuid uid{};
    std::string type;
    std::uint64_t size{};
    export_reason reason{export_reason::in_folder};
    /// The file that led the export to it; empty for a file in the folder.
    std::string used_by;
    /// It lies outside the package's folder, where it is shared with the rest of the project.
    bool is_outside_root{};
    bool is_included{true};
};

/// What exporting a folder would put into a package: every file in it and every file they reach.
struct export_plan
{
    /// The folder ("app:/data/UIKit").
    std::string folder_key;
    /// Its path below the data folder ("UIKit").
    std::string root;
    fs::path project_root;
    /// The folder's package.json; defaults made from the folder when there is none.
    package_manifest definition;
    bool has_definition{};
    /// By path.
    std::vector<export_entry> entries;
    /// The engine assets the files reference.
    std::vector<package_engine_asset> engine_assets;
    /// Script types the scenes and prefabs use that no project or engine script defines now.
    std::vector<std::string> unresolved_script_types;
    /// The packages and the scripts the project holds.
    std::shared_ptr<const project_packages> packages;
    std::shared_ptr<const project_scripts> scripts;
    /// The packages whose scripts and libraries this one uses, with the versions that do. One of another package outside
    /// the folder stays out: the project that imports this one gets it from that package.
    std::vector<package_dependency> dependencies;

    auto get_included_count() const -> std::size_t;
    auto get_included_size() const -> std::uint64_t;
    auto get_included_script_count() const -> std::size_t;
    /// Whether a script or a library is included.
    auto has_included_code() const -> bool;
};

/// The path of the package.json that makes the folder `root` (below the data folder) a package's source.
auto get_definition_path(const fs::path& project_root, const std::string& root) -> fs::path;

/**
 * @brief Plans the export of the folder `folder_key`: its files, then every project file they reference (asset
 * ids, asset paths, the files UI documents link, the files an import writes beside its source) and the scripts that
 * define the script types its scenes and prefabs use, followed until nothing new is reached. Engine assets are
 * listed, not added.
 */
auto plan_export(const export_source& source, const std::string& folder_key) -> export_plan;

/**
 * @brief Writes the package: the included entries with their .meta files, the manifest made from `definition`
 * with every file's hash and the packages the plan found it needs beside those the definition names, and the README.md,
 * LICENSE and CHANGELOG.md of the folder when it has them.
 * @param written Receives the manifest as written.
 */
auto export_package(const export_plan& plan,
                    const package_manifest& definition,
                    const fs::path& output_file,
                    std::string& err,
                    package_manifest* written = nullptr) -> bool;

/// The plan's entry for the project file `key`; `used_by` is what led to it.
auto make_export_entry(const export_plan& plan,
                       const std::string& key,
                       const hpp::uuid& uid,
                       export_reason reason,
                       const std::string& used_by) -> export_entry;

/// The package that brings the script or the library `key` to a project that imports the planned one; null when the
/// package has to hold it itself: one of the folder, or of no other package.
auto find_code_provider(const export_plan& plan, const std::string& key, const hpp::uuid& uid) -> const project_package*;

/// Lists `package` among those the plan's package needs. @return False when it is listed already.
auto add_dependency(const project_package& package, export_plan& plan) -> bool;

/// The data-folder path of a project asset key ("app:/data/UIKit/a.png" -> "UIKit/a.png"); empty for another key.
auto get_data_path(const std::string& key) -> std::string;
/// The project asset key of a data-folder path.
auto get_data_key(const std::string& path) -> std::string;

auto get_export_reason_name(export_reason reason) -> const char*;

} // namespace unravel::packages
