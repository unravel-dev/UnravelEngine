#pragma once

#include <engine/assets/asset_storage.h>
#include <engine/settings/settings.h>
#include <filesystem/filesystem.h>

#include <cstdint>
#include <string>

/// The import settings of a model that may be Project Default, and what they resolve to.
namespace unravel::asset_compiler
{

/// The fewest triangles of a submesh that is drawn from clusters (mesh::load_data::min_cluster_triangles): the model's own,
/// else `defaults` (the project's), else mesh::DEFAULT_MIN_CLUSTER_TRIANGLES.
auto resolve_min_cluster_triangles(const mesh_importer_meta& importer,
                                   const settings::asset_settings::mesh_importer_settings& defaults) -> std::uint32_t;

/// What a model's manifest records of the defaults it compiled with, so it compiles again when one it follows changes.
/// Empty for mesh::DEFAULT_MIN_CLUSTER_TRIANGLES, which a compiled model that names no number has.
auto get_mesh_compile_parameters(std::uint32_t min_cluster_triangles) -> std::string;

/// The project's model defaults the editor compiles its models with; any thread.
void set_editor_mesh_defaults(const settings::asset_settings::mesh_importer_settings& defaults);
auto get_editor_mesh_defaults() -> settings::asset_settings::mesh_importer_settings;

/// What the editor compiles the model at `key` with: resolve_min_cluster_triangles by the project's defaults for its models, by
/// a new project's for the engine's and the editor's (import_defaults.h).
auto resolve_editor_min_cluster_triangles(const fs::path& key, const mesh_importer_meta& importer) -> std::uint32_t;

/// The import settings of the model at `key`, read without writing: a model without settings gets a new model's.
auto read_mesh_importer(const fs::path& key) -> mesh_importer_meta;

/// The compile parameters the model at `key` (its source or its .meta) compiles with in the editor now.
auto get_editor_mesh_compile_parameters(const fs::path& key) -> std::string;

} // namespace unravel::asset_compiler
