#include "mesh_compile_steps.h"

#include <engine/profiler/profiler.h>
#include <logging/logging.h>

namespace unravel::asset_compiler
{
namespace
{

/// Generates the levels of detail of @p data, without GPU buffers.
void generate_levels(mesh::load_data& data, const mesh_importer_meta::model_meta& importer)
{
    const auto configs = mesh::generate_default_lod_configs(data, importer.lod_target_error);
    if(configs.empty())
    {
        return;
    }
    APP_SCOPE_PERF("Generate LODs for Load Data");
    lod_options options;
    options.preserve_area = importer.lod_preserve_area;
    mesh::generate_lods_for_load_data(data, configs, options);
}

} // namespace

auto import_mesh_source(asset_manager& am, const fs::path& source, const mesh_importer_meta& importer, mesh_in_compile& model) -> bool
{
    const std::string source_name = source.string();
    // Waits for the files that the source names (.gltf with .bin, .obj with .mtl) before it reads any.
    if(!importer::load_mesh_data_from_file(am,
                                           source,
                                           importer,
                                           model.data,
                                           model.animations,
                                           model.materials,
                                           model.textures,
                                           &model.missing_textures))
    {
        APPLOG_ERROR("Failed compilation of {0}", source_name);
        return false;
    }
    // Hand-set roles hold for the model and for every clip of the file.
    model.data.humanoid_overrides = importer.rig.humanoid_overrides;
    for(auto& animation : model.animations)
    {
        animation.humanoid_overrides = importer.rig.humanoid_overrides;
    }
    if(model.data.submeshes.empty())
    {
        APPLOG_INFO("{0} has no meshes to import. Its animation clips and materials are compiled alone.", source_name);
        return true;
    }
    // A source whose other files are still being copied: compiled now, it would count as done.
    if(model.data.vertex_data.empty())
    {
        APPLOG_ERROR("Failed compilation of {0}: imported mesh has no vertex data "
                     "(source companions may still be incomplete)",
                     source_name);
        return false;
    }
    return true;
}

auto prepare_mesh_geometry(mesh_in_compile& model, const mesh_importer_meta::model_meta& importer, const std::string& source_name) -> bool
{
    mesh::load_data& data = model.data;
    // Before all else: it may double vertices and rewrite the indices, so that each submesh has one set of bones.
    if(data.skin_data.has_bones())
    {
        APP_SCOPE_PERF("Apply Skin to Load Data");
        if(!mesh::apply_skin_to_load_data(data))
        {
            APPLOG_ERROR("Failed to apply skinning data before generating LODs for {0}", source_name);
            return false;
        }
    }
    if(data.submeshes.empty())
    {
        return true;
    }
    // The leaf cards are found at full detail. The canopy is baked before the levels, which then carry its bent normals, as do the
    // pieces that Preserve Area grows.
    const bool preserves_area = importer.generate_lods && importer.lod_preserve_area;
    const bool has_canopy = mesh::can_bake_canopy(data);
    auto card_submeshes = has_canopy || preserves_area ? mesh::find_card_submeshes(data) : std::vector<bool>{};
    if(has_canopy)
    {
        APP_SCOPE_PERF("Bake Canopy");
        mesh::bake_canopy(data, card_submeshes, importer.canopy_normals);
    }
    if(importer.generate_lods)
    {
        generate_levels(data, importer);
    }
    // Preserve Area grows the cards of every generated level, which so look like the plant from afar only.
    if(preserves_area)
    {
        model.full_detail_submeshes = std::move(card_submeshes);
    }
    return true;
}

} // namespace unravel::asset_compiler
