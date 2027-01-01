#include "mesh_defaults.h"
#include "import_defaults.h"

#include <engine/rendering/mesh.h>

#include <mutex>

namespace unravel::asset_compiler
{
namespace
{
using cluster_triangles = mesh_importer_meta::model_meta::cluster_triangles;

std::mutex editor_mesh_defaults_mutex;
settings::asset_settings::mesh_importer_settings editor_mesh_defaults;
} // namespace

auto resolve_min_cluster_triangles(const mesh_importer_meta& importer,
                                   const settings::asset_settings::mesh_importer_settings& defaults) -> std::uint32_t
{
    const auto own = importer.model.min_cluster_triangles;
    const auto chosen = own == cluster_triangles::project_default ? defaults.default_min_cluster_triangles : own;
    return chosen == cluster_triangles::project_default ? mesh::DEFAULT_MIN_CLUSTER_TRIANGLES : std::uint32_t(chosen);
}

auto get_mesh_compile_parameters(std::uint32_t min_cluster_triangles) -> std::string
{
    return min_cluster_triangles == mesh::DEFAULT_MIN_CLUSTER_TRIANGLES
               ? std::string{}
               : "min_cluster_triangles_" + std::to_string(min_cluster_triangles);
}

void set_editor_mesh_defaults(const settings::asset_settings::mesh_importer_settings& defaults)
{
    const std::lock_guard<std::mutex> lock(editor_mesh_defaults_mutex);
    editor_mesh_defaults = defaults;
}

auto get_editor_mesh_defaults() -> settings::asset_settings::mesh_importer_settings
{
    const std::lock_guard<std::mutex> lock(editor_mesh_defaults_mutex);
    return editor_mesh_defaults;
}

auto resolve_editor_min_cluster_triangles(const fs::path& key, const mesh_importer_meta& importer) -> std::uint32_t
{
    return resolve_min_cluster_triangles(
        importer,
        follows_project_defaults(key) ? get_editor_mesh_defaults() : settings::asset_settings::mesh_importer_settings{});
}

auto get_editor_mesh_compile_parameters(const fs::path& key) -> std::string
{
    return get_mesh_compile_parameters(resolve_editor_min_cluster_triangles(key, read_mesh_importer(key)));
}

} // namespace unravel::asset_compiler
