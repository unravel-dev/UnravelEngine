#pragma once

#include "importers/mesh_importer.h"

#include <engine/animation/animation.h>
#include <engine/assets/asset_storage.h>
#include <engine/rendering/mesh.h>

#include <string>
#include <vector>

namespace unravel::asset_compiler
{

/// A model between its source file and its compiled one.
struct mesh_in_compile
{
    mesh::load_data data;
    std::vector<animation_clip> animations;
    std::vector<importer::imported_material> materials;
    std::vector<importer::imported_texture> textures;
    /// The textures that its materials name and that were not found.
    std::vector<std::string> missing_textures;
    /// The submeshes whose levels of detail stand for them from afar only, so that the GI reads them at full detail. Empty for none.
    std::vector<bool> full_detail_submeshes;
};

/**
 * @brief Reads the model at @p source into @p model. One without meshes, as a file of clips, has its clips and materials alone.
 * @return False, with the reason in the log, when the file does not load or is not there as a whole.
 */
auto import_mesh_source(asset_manager& am, const fs::path& source, const mesh_importer_meta& importer, mesh_in_compile& model) -> bool;

/**
 * @brief Brings the vertices and the indices of @p model to what ships: bound to its bones, with the normals of its canopy, and with
 *        its levels of detail.
 * @param source_name What the log calls the model.
 * @return False, with the reason in the log, when its bones cannot be bound.
 */
auto prepare_mesh_geometry(mesh_in_compile& model, const mesh_importer_meta::model_meta& importer, const std::string& source_name) -> bool;

} // namespace unravel::asset_compiler
