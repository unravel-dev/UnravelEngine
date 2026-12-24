#pragma once

#include <asset_compiler/importers/mesh_importer.h>

#include <filesystem/filesystem.h>

#include <vector>

struct aiScene;

namespace unravel
{
namespace importer
{
namespace mesh_import
{

/**
 * @brief Import every scene material as a Standard graph material (make_standard_material), producing the
 * textures they bind.
 *
 * Two passes over the materials: the first collects the texture jobs (embedded extraction and
 * conversions), which then run in parallel; the second binds the produced files and the scalar
 * properties. Embedded textures no material referenced are extracted last. @p textures receives the
 * sorted manifest of everything produced.
 *
 * Binding tags each texture's import settings that are still automatic with the color space and type its slot
 * needs. A normal map stays on Normal Y Auto, which the texture compile reads from the file. Only where the texels
 * the meshes draw read differently from the whole map does the import write Up or Down
 * (asset_compiler::find_normal_green_to_record).
 *
 * A texture missing from its authored path is looked for by name (texture_search). @p missing_textures, when given,
 * receives the authored paths of those not found either, each once, in the order the materials name them.
 */
void process_materials(asset_manager& am,
                       const fs::path& filename,
                       const fs::path& output_dir,
                       const aiScene* scene,
                       std::vector<imported_material>& materials,
                       std::vector<imported_texture>& textures,
                       std::vector<std::string>* missing_textures = nullptr);

} // namespace mesh_import
} // namespace importer
} // namespace unravel
