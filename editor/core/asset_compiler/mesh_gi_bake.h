#pragma once

#include "importers/mesh_importer.h"

#include <engine/assets/asset_storage.h>
#include <engine/rendering/mesh.h>

#include <string>
#include <vector>

namespace unravel::asset_compiler
{

/**
 * @brief Bakes what the GI reads of a model into @p data: the distance field of each submesh, and the surface cache cards of those
 *        that got one.
 *
 * Needs the vertices and the levels of detail as they ship: what rewrites either comes before. A model whose bake fails still
 * compiles and draws, without a part in the GI. What was left out, and why, goes to the log.
 *
 * @param materials The materials the model imported with, by submesh::data_group_id.
 * @param full_detail_submeshes The submeshes to read at full detail whatever level the settings name; empty for none.
 * @param source_name What the log calls the model.
 */
void bake_mesh_gi(mesh::load_data& data,
                  const mesh_importer_meta& importer,
                  const std::vector<importer::imported_material>& materials,
                  const std::vector<bool>& full_detail_submeshes,
                  const std::string& source_name);

} // namespace unravel::asset_compiler
