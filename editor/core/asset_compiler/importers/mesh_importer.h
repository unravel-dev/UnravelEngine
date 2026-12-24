#pragma once
#include <engine/animation/animation.h>
#include <engine/assets/asset_manager.h>
#include <engine/rendering/material.h>
#include <engine/rendering/mesh.h>

namespace unravel
{
namespace importer
{
struct imported_material
{
    std::string name;
    std::shared_ptr<material> mat;
};

struct imported_texture
{
    std::string name;
    std::string semantic;
    bool inverse{};
    int embedded_index{-1};
    /// Whether the file was found by its name (mesh_import::texture_search), not at the path the model names. It may be
    /// anyone's, so what lies beside it is never taken for an earlier import's output.
    bool is_found_by_name{};
    int process_count{};
    uint32_t flags{std::numeric_limits<uint32_t>::max()};
};

/// Reads the model at @p path with its clips, materials and textures. @p missing_textures, when given, receives the
/// paths of the textures its materials name that were not found (mesh_import::process_materials).
bool load_mesh_data_from_file(asset_manager& am,
                              const fs::path& path,
                              const mesh_importer_meta& import_meta,
                              mesh::load_data& load_data,
                              std::vector<animation_clip>& animations,
                              std::vector<imported_material>& materials,
                              std::vector<imported_texture>& textures,
                              std::vector<std::string>* missing_textures = nullptr);

/// External sidecar files required by a multi-file mesh source (.gltf buffers/images, .obj mtllib).
/// Used by the importer wait path and by asset_compiler::resolve_dependencies<mesh>.
auto collect_mesh_external_dependencies(const fs::path& path) -> std::vector<fs::path>;

void mesh_importer_init();
} // namespace importer
} // namespace unravel
