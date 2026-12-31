#include "mesh_clusters.h"

#include <engine/assets/impl/asset_extensions.h>
#include <engine/assets/impl/asset_reader.h>
#include <engine/meta/rendering/mesh.hpp>
#include <engine/rendering/clusters/cluster_mesh.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/mesh_triangles.h>
#include <filesystem/filesystem.h>

#include <unordered_set>
#include <utility>

namespace unravel::deployment
{
namespace
{
constexpr cook_wording CLUSTER_WORDING{"model(s)", "model(s) with clusters", "compiled cache"};

/// Reads the compiled model at @p compiled without its GPU buffers. False for one without triangles, as one of animations.
auto load_compiled_model(const fs::path& compiled, mesh& out) -> bool
{
    mesh::load_data data;
    load_from_file_bin(compiled.string(), data);
    return out.load_mesh(std::move(data), false);
}

auto cook_clusters_of(const std::string& key) -> cook_outcome
{
    cook_outcome outcome;
    const fs::path compiled = asset_reader::resolve_compiled_path(key);
    const fs::path file = get_cluster_mesh_file(compiled.string());
    cluster_mesh built;
    mesh model;
    if(load_compiled_model(compiled, model))
    {
        const std::string fingerprint = get_mesh_triangles_fingerprint(model);
        if(read_cluster_mesh_file(file, fingerprint))
        {
            outcome.files.push_back(file.generic_string());
            return outcome;
        }
        // The cook holds the threads of the pool that the build would spread over.
        built = build_cluster_mesh(model, false);
        if(!built.clusters.empty())
        {
            outcome.files.push_back(file.generic_string());
            outcome.has_failed = !write_cluster_mesh_file(file, fingerprint, built);
            outcome.compiled = outcome.has_failed ? 0 : 1;
            return outcome;
        }
    }
    // No submesh of the model draws from clusters: a file is of what it was before.
    fs::error_code ec;
    fs::remove(file, ec);
    return outcome;
}
} // namespace

auto cluster_cook_plan::has_work() const -> bool
{
    return !meshes.empty();
}

auto draws_clusters(const deploy_settings& params, const settings& runtime_settings) -> bool
{
    const bool is_webgl2_only = params.deploy_target == deploy_platform::web && params.web.graphics == web_graphics::webgl2;
    return runtime_settings.graphics.cluster_rendering && !is_webgl2_only;
}

auto make_cluster_cook_plan(const deploy_settings& params,
                            const settings& runtime_settings,
                            const asset_database::database_t& engine_database,
                            const asset_database::database_t& app_database,
                            const left_out_assets& left_out) -> cluster_cook_plan
{
    cluster_cook_plan plan;
    plan.profile = params.profile;
    if(!draws_clusters(params, runtime_settings))
    {
        return plan;
    }
    for(const auto* database : {&engine_database, &app_database})
    {
        const auto shipped = split_assets(*database, is_asset_key<mesh>, left_out).shipped;
        plan.meshes.insert(plan.meshes.end(), shipped.begin(), shipped.end());
    }
    return plan;
}

auto cook_mesh_clusters(const cluster_cook_plan& plan) -> cook_report
{
    // Nothing is swept: the files lie among the editor's compiled ones.
    std::unordered_set<std::string> kept;
    return cook_shipped(plan.meshes, cook_clusters_of, kept);
}

void cook_clusters(const cluster_cook_plan& plan)
{
    report_cook_or_throw(plan.profile, cook_mesh_clusters(plan), CLUSTER_WORDING);
}

} // namespace unravel::deployment
