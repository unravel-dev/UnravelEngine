#pragma once

#include "importers/mesh_importer.h"

#include <engine/animation/animation.h>
#include <hpp/uuid.hpp>

#include <string>
#include <vector>

namespace unravel::asset_compiler
{

/// Ends the name of the file that get_missing_textures_file names.
constexpr const char* missing_textures_extension = ".missing_textures";

/**
 * @brief Writes the default materials of the model at @p source beside it, but for those edited since an import wrote them
 *        (generated_asset::write_file).
 * @param key The .meta of the model.
 * @param uids Gets the id of each of @p materials, in their order.
 * @return False when one could not be written.
 */
auto write_default_materials(asset_manager& am,
                             const fs::path& key,
                             const fs::path& source,
                             const std::vector<importer::imported_material>& materials,
                             std::vector<hpp::uuid>& uids) -> bool;

/// Deletes the textures that an older import of the model at @p source wrote and this one, which wrote or read @p textures, does not,
/// once nothing names them. Comes after write_default_materials, as the materials of the older import name them.
void remove_former_textures(asset_manager& am, const fs::path& source, const std::vector<importer::imported_texture>& textures);

/// Writes the clips of the model at @p source beside it. False when one could not be written.
auto write_animation_clips(const fs::path& source, const std::vector<animation_clip>& animations) -> bool;

/// Writes the textures @p missing that the compile of the model @p source_name did not find beside the model compiled to
/// @p compiled_mesh_path, for read_missing_textures, or no file for none. False when it could not be written.
auto write_missing_textures(const std::string& compiled_mesh_path, const std::string& source_name, const std::vector<std::string>& missing) -> bool;

} // namespace unravel::asset_compiler
