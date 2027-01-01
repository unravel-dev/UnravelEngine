#pragma once

#include "deploy_settings.h"
#include "keys.h"
#include "variant_cook.h"

#include <engine/assets/asset_storage.h>
#include <engine/settings/settings.h>

#include <string>
#include <vector>

/// The clusters a deploy ships with the models of a profile that draws static meshes from them (Clusters in the project's
/// graphics settings): a game builds none for them. They are the same for every profile, so they lie beside the compiled
/// models, where the editor keeps those it draws.
namespace unravel::deployment
{

/// What cooking a deploy's clusters reads, resolved before it runs.
struct cluster_cook_plan
{
    std::string profile;
    /// The keys of the project's and the engine's models the deploy ships; none for a profile that draws no clusters.
    std::vector<std::string> meshes;

    /// Whether the cook has anything to do.
    auto has_work() const -> bool;
};

/// Whether the build of a profile draws from clusters: its settings turn them on, and a graphics API it runs with can. WebGL 2
/// has no compute shaders.
auto draws_clusters(const deploy_settings& params, const settings& runtime_settings) -> bool;

/**
 * @param engine_database The engine's asset index: its shapes have clusters too.
 * @param app_database The project's asset index.
 * @param left_out The assets the content selection leaves out.
 */
auto make_cluster_cook_plan(const deploy_settings& params,
                            const settings& runtime_settings,
                            const asset_database::database_t& engine_database,
                            const asset_database::database_t& app_database,
                            const left_out_assets& left_out) -> cluster_cook_plan;

/// Builds the clusters of every shipped model that draws from them and whose file of them is missing or made from other
/// triangles, and deletes the file of a model that no longer does.
auto cook_mesh_clusters(const cluster_cook_plan& plan) -> cook_report;

/// cook_mesh_clusters for a deploy step: logs what it did and throws with the models whose clusters could not be written.
void cook_clusters(const cluster_cook_plan& plan);

} // namespace unravel::deployment
