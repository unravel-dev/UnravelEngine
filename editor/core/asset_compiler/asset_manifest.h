#pragma once

#include <filesystem/filesystem.h>

#include <filesystem/file_fingerprint.h>

#include <chrono>

#include <string>

#include <vector>

#include <engine/assets/impl/asset_extensions.h>



namespace unravel
{

namespace asset_compiler
{

/// Manifest data for compiled assets
struct asset_manifest
{

    /// Content fingerprint of source inputs (xxHash3 128-bit hex).
    std::string source_fingerprint;

    /// Version of the compiled format
    uint64_t format_version = 0;

    /// Fingerprint algorithm version. Legacy manifests use 0 (SHA1).
    uint64_t fingerprint_version = 0;

    /// The parameters the compile resolved beside the source and its settings, such as a texture's
    /// format family and size for its target; empty for assets that have none.
    std::string compile_parameters;

    asset_manifest() = default;

    asset_manifest(const fs::path& key)
    {
        format_version = ex::get_format_version(key.extension().string());

        fingerprint_version = fs::current_source_fingerprint_version;
    }

    /// Compute fingerprint from source file only
    void compute_source_fingerprint(const fs::path& source_key);

    /// Compute fingerprint from the source file plus external dependency paths
    /// (in that order). If dependency_paths is empty, falls back to source-only.
    void compute_source_fingerprint(const fs::path& source_key, const std::vector<fs::path>& dependency_paths);

};



/// Generate manifest file path from compiled asset path
auto get_manifest_path(const fs::path& compiled_asset_path) -> fs::path;

/// The compiled asset a path built from a .meta file's name stands for: "rock.eshader.meta.asset.metal" is
/// "rock.eshader.asset.metal". Only a whole ".meta" of the file name goes; any other path comes back as it is.
auto remove_meta_tag(const fs::path& path) -> fs::path;

/// Save manifest to file
auto save_manifest(const fs::path& manifest_path, const asset_manifest& manifest) -> bool;

/// Load manifest from file
auto load_manifest(const fs::path& manifest_path, asset_manifest& manifest) -> bool;

/// Check if source file has changed compared to manifest (source-only)
auto is_source_file_changed(const fs::path& source_path, const asset_manifest& manifest) -> bool;

/// Check if source file or any of its dependencies have changed compared to manifest
auto is_source_file_changed(const fs::path& source_path,
                            const asset_manifest& manifest,
                            const std::vector<fs::path>& dependency_paths) -> bool;

auto is_compiled_format_changed(const fs::path& source_path, const asset_manifest& manifest) -> bool;

auto is_fingerprint_algorithm_current(const asset_manifest& manifest) -> bool;

/// Whether the manifest beside the compiled file at `output` records `compile_parameters`; false without a manifest.
/// Reads only the manifest: whether the source changed since is the watcher's to see.
auto is_compiled_with_parameters(const fs::path& output, const std::string& compile_parameters) -> bool;

} // namespace asset_compiler

} // namespace unravel

