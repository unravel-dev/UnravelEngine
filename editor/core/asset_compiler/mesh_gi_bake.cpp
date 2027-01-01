#include "mesh_gi_bake.h"

#include <engine/profiler/profiler.h>
#include <engine/rendering/gi/gi_mesh_cards.h>
#include <engine/rendering/gi/mesh_sdf_source.h>
#include <engine/rendering/material.h>
#include <engine/rendering/material_graph/graph_material.h>

#include <concurrency/parallel.h>
#include <logging/logging.h>

#include <algorithm>
#include <chrono>
#include <iterator>
#include <thread>

namespace unravel::asset_compiler
{
namespace
{

/// A field is padded by a few voxels on every side, so it is always somewhat larger than its submesh. One that is this many times
/// larger is not sized to the submesh at all.
constexpr float oversized_field_ratio = 4.0f;
/// A submesh spread over more than this many times its largest connected piece gets a voxel too coarse for that piece. A couple of
/// parts side by side stay below it.
constexpr float sparse_submesh_ratio = 4.0f;
/// How much coarser than asked for a voxel may be and still count as what was asked for: the grid is rounded up to whole bricks.
constexpr float honoured_voxel_slack = 1.05f;
/// How many submeshes a message lists, the worst first.
constexpr size_t most_listed_submeshes = 5;

/// What a submesh's material says about the field that stands for it.
struct sdf_material_traits
{
    /// Blended: light passes through the surface, so a field would block what it should let pass. A cutout is opaque where it is not
    /// discarded and does not count.
    bool is_translucent = false;
    /// Drawn without culling, as cards and sheets are: the surface has no inside for the sign of a field to tell.
    bool is_two_sided = false;
};

/// How the field of a submesh is baked.
struct sdf_bake_job
{
    uint32_t lod = 0;
    mesh_sdf_bake_settings settings;
    sdf_material_traits material;
};

/// What the bake of a submesh found, besides its field.
struct sdf_bake_result
{
    /// None of a submesh that was not baked.
    sdf_component_summary components;
    uint64_t discarded_triangles = 0;
};

/// A submesh whose field is missing or unlikely to follow its shape.
struct sdf_submesh_report
{
    size_t submesh_index = 0;
    sdf_component_summary components;
    /// From here on of its field, if it got one. The longest side of the submesh.
    float extent = 0.0f;
    float field_extent = 0.0f;
    float voxel_size = 0.0f;
    float thickness = 0.0f;
    bool is_oversized = false;
};

/// What there is to say about the fields of a model. A submesh that is missing in the GI draws as usual, so nothing but the log
/// tells why.
struct sdf_bake_report
{
    size_t baked_count = 0;
    size_t surface_bricks = 0;
    size_t memory_bytes = 0;
    size_t scattered_count = 0;
    size_t scattered_bricks = 0;
    size_t skinned_count = 0;
    size_t translucent_count = 0;
    size_t two_sided_by_material_count = 0;
    uint64_t discarded_triangles = 0;
    /// Whether the bake made a shell that neither the settings nor a material asked for.
    bool has_unasked_shells = false;
    /// Baked, but unlikely to follow their shape.
    std::vector<sdf_submesh_report> doubtful;
    /// Not baked, as their parts lie too far apart.
    std::vector<sdf_submesh_report> refused;
};

/// The triangles submesh @p submesh_index has at @p lod, 0 for full detail and at most the number of generated levels. None where the
/// level does not hold the submesh.
auto get_submesh_face_count(const mesh::load_data& data, uint32_t lod, size_t submesh_index) -> uint32_t
{
    if(lod == 0)
    {
        return data.submeshes[submesh_index].face_count;
    }
    const auto& lod_submeshes = data.lods[lod - 1].submeshes;
    return submesh_index < lod_submeshes.size() ? lod_submeshes[submesh_index].face_count : 0u;
}

/// The level that @p lod_index asks for, or the coarsest there is: asking for a level means asking for a cheaper bake.
auto get_available_lod(const mesh::load_data& data, uint32_t lod_index) -> uint32_t
{
    return math::min<uint32_t>(lod_index, uint32_t(data.lods.size()));
}

auto get_largest_side(const math::vec3& dimensions) -> float
{
    return math::max(dimensions.x, math::max(dimensions.y, dimensions.z));
}

auto make_bake_settings(const mesh_importer_meta::sdf_meta& importer) -> mesh_sdf_bake_settings
{
    mesh_sdf_bake_settings settings;
    settings.target_voxel_size = importer.target_voxel_size;
    settings.resolution = importer.resolution;
    settings.min_voxel_size = importer.min_voxel_size;
    settings.max_voxel_size = importer.max_voxel_size;
    settings.max_total_voxels = importer.max_total_voxels;
    settings.two_sided = importer.two_sided;
    settings.two_sided_thickness = importer.two_sided_thickness;
    settings.max_component_spread = importer.max_component_spread;
    return settings;
}

auto get_material_traits(const std::vector<importer::imported_material>& materials, uint32_t data_group) -> sdf_material_traits
{
    const material* mat = data_group < materials.size() ? materials[data_group].mat.get() : nullptr;
    if(mat == nullptr)
    {
        return {};
    }
    const auto* graph = mat->safe_cast<graph_material>();
    return {.is_translucent = graph != nullptr && graph->is_translucent(), .is_two_sided = mat->get_cull_type() == cull_type::none};
}

/// The bakes of the submeshes of @p data, in their order.
auto make_bake_jobs(const mesh::load_data& data,
                    const mesh_sdf_bake_settings& settings,
                    uint32_t lod,
                    const std::vector<importer::imported_material>& materials,
                    const std::vector<bool>& full_detail_submeshes) -> std::vector<sdf_bake_job>
{
    std::vector<sdf_bake_job> jobs(data.submeshes.size());
    for(size_t i = 0; i < jobs.size(); ++i)
    {
        sdf_bake_job& job = jobs[i];
        const bool has_full_detail = i < full_detail_submeshes.size() && full_detail_submeshes[i];
        job.lod = has_full_detail ? 0u : lod;
        job.material = get_material_traits(materials, data.submeshes[i].data_group_id);
        job.settings = settings;
        // For each submesh by itself: of a model put together from solid parts and cards, only the cards become shells.
        job.settings.two_sided = settings.two_sided || job.material.is_two_sided;
    }
    return jobs;
}

/// Bakes the field of submesh @p submesh_index, if it gets one, and its coarser levels, which the runtime falls back to when the
/// finest does not fit in its atlas.
auto bake_submesh_field(mesh::load_data& data, size_t submesh_index, const sdf_bake_job& job, sdf_bake_threading threading)
    -> sdf_bake_result
{
    sdf_bake_result result;
    // The bake reads the bind pose, and skinning moves the surface every frame: the field would block light as a statue at the
    // entity's root. surface_cache_system::update_world leaves such submeshes out too.
    if(data.submeshes[submesh_index].skinned || job.material.is_translucent)
    {
        return result;
    }
    sdf_source_geometry geometry;
    const bool is_extracted = extract_sdf_source_geometry(data, job.lod, submesh_index, geometry);
    result.discarded_triangles = geometry.discarded_triangles;
    if(!is_extracted)
    {
        return result;
    }
    result.components = summarize_connected_components(geometry);
    std::vector<mesh_sdf> chain;
    if(bake_mesh_sdf_mips(geometry, job.settings, chain, mesh_sdf::mip_count, threading))
    {
        data.submesh_sdfs[submesh_index] = std::move(chain.front());
        data.submesh_sdf_coarse_mips[submesh_index].assign(std::make_move_iterator(chain.begin() + 1),
                                                           std::make_move_iterator(chain.end()));
    }
    return result;
}

/// Runs @p jobs, the costliest first: a bake takes from milliseconds to tens of seconds.
auto run_bake_jobs(mesh::load_data& data, const std::vector<sdf_bake_job>& jobs) -> std::vector<sdf_bake_result>
{
    std::vector<double> costs(jobs.size());
    for(size_t i = 0; i < jobs.size(); ++i)
    {
        costs[i] = estimate_mesh_sdf_bake_cost(data.submeshes[i].bbox, get_submesh_face_count(data, jobs[i].lod, i), jobs[i].settings);
    }
    // Either the submeshes run in parallel or each bake does, never both: a parallel range within another waits for work that is
    // queued behind its own thread (sdf_bake_threading). Enough submeshes keep all threads busy by themselves; of fewer, each bake
    // takes all threads.
    const size_t worker_count = math::max<size_t>(std::thread::hardware_concurrency(), 1u);
    const bool are_submeshes_parallel = jobs.size() >= worker_count;
    const auto threading = are_submeshes_parallel ? sdf_bake_threading::serial : sdf_bake_threading::parallel;
    std::vector<sdf_bake_result> results(jobs.size());
    poolstl::for_each_costliest_first_par_if(are_submeshes_parallel,
                                             costs,
                                             [&](size_t i)
                                             {
                                                 results[i] = bake_submesh_field(data, i, jobs[i], threading);
                                             });
    return results;
}

/// Adds the field of submesh @p submesh_index to @p report.
void add_baked_field(const mesh::load_data& data, size_t submesh_index, const sdf_bake_job& job, const sdf_bake_result& result, sdf_bake_report& report)
{
    const mesh_sdf& field = data.submesh_sdfs[submesh_index];
    const uint32_t bricks = field.get_surface_brick_count();
    ++report.baked_count;
    report.surface_bricks += bricks;
    report.memory_bytes += field.get_memory_usage();
    report.has_unasked_shells = report.has_unasked_shells || (field.is_two_sided && !job.settings.two_sided);

    const math::bbox& bounds = data.submeshes[submesh_index].bbox;
    sdf_submesh_report entry{.submesh_index = submesh_index, .components = result.components};
    entry.field_extent = get_largest_side(field.bounds.get_dimensions());
    entry.extent = bounds.is_populated() ? get_largest_side(bounds.get_dimensions()) : entry.field_extent;
    entry.voxel_size = field.voxel_size;
    entry.thickness = field.two_sided_thickness;
    entry.is_oversized = entry.extent > 0.0f && entry.field_extent > entry.extent * oversized_field_ratio;
    // A shell is at least a voxel thick, so that of a large submesh may get far thicker than asked for.
    const bool is_dilated = field.is_two_sided && field.two_sided_thickness > job.settings.two_sided_thickness;
    // Scattered closed parts trip neither of the others: their field has the size of the submesh, and there is no shell.
    const bool is_scattered = entry.components.get_sparsity() > sparse_submesh_ratio;
    if(is_scattered)
    {
        ++report.scattered_count;
        report.scattered_bricks += bricks;
    }
    if(is_dilated || entry.is_oversized || is_scattered)
    {
        report.doubtful.push_back(entry);
    }
}

/// Whether the field of @p lhs is further off than that of @p rhs: one not sized to its submesh is broken, then the sparsity says
/// about how many times too coarse the voxel is, and a thick shell is usually only a coarse setting.
auto is_more_doubtful(const sdf_submesh_report& lhs, const sdf_submesh_report& rhs) -> bool
{
    if(lhs.is_oversized != rhs.is_oversized)
    {
        return lhs.is_oversized;
    }
    const float lhs_sparsity = lhs.components.get_sparsity();
    const float rhs_sparsity = rhs.components.get_sparsity();
    if(lhs_sparsity != rhs_sparsity)
    {
        return lhs_sparsity > rhs_sparsity;
    }
    return lhs.thickness > rhs.thickness;
}

auto make_bake_report(const mesh::load_data& data,
                      const mesh_sdf_bake_settings& settings,
                      const std::vector<sdf_bake_job>& jobs,
                      const std::vector<sdf_bake_result>& results) -> sdf_bake_report
{
    sdf_bake_report report;
    for(size_t i = 0; i < results.size(); ++i)
    {
        const sdf_bake_result& result = results[i];
        const sdf_material_traits& material = jobs[i].material;
        const bool is_skinned = data.submeshes[i].skinned;
        const bool was_baked = result.components.component_count > 0;
        report.skinned_count += is_skinned ? 1 : 0;
        report.translucent_count += !is_skinned && material.is_translucent ? 1 : 0;
        report.two_sided_by_material_count += was_baked && material.is_two_sided && !settings.two_sided ? 1 : 0;
        report.discarded_triangles += result.discarded_triangles;
        // A bake that succeeds makes at least one brick.
        if(data.submesh_sdfs[i].get_surface_brick_count() > 0)
        {
            add_baked_field(data, i, jobs[i], result, report);
        }
        else if(settings.max_component_spread > 0.0f && result.components.get_sparsity() > settings.max_component_spread)
        {
            report.refused.push_back({.submesh_index = i, .components = result.components});
        }
    }
    std::sort(report.doubtful.begin(), report.doubtful.end(), is_more_doubtful);
    std::sort(report.refused.begin(), report.refused.end(), is_more_doubtful);
    return report;
}

void log_refused_submeshes(const sdf_bake_report& report, const std::string& source_name)
{
    if(report.refused.empty())
    {
        return;
    }
    APPLOG_WARNING("  {0}: {1} submeshes were NOT given a distance field. Their geometry "
                   "is scattered so widely that the voxel -- which comes from the bounds, "
                   "not from the parts -- cannot resolve the parts at all, and the field "
                   "would have traced as a solid block the size of the spread. They do not "
                   "occlude or bounce light. Split them by location rather than by "
                   "material to get them back.",
                   source_name,
                   report.refused.size());
    for(size_t i = 0; i < math::min(report.refused.size(), most_listed_submeshes); ++i)
    {
        const auto& entry = report.refused[i];
        APPLOG_WARNING("    submesh {0}: {1} piece(s), largest {2:.2f}, spread over {3:.2f} "
                       "({4:.0f}x)",
                       entry.submesh_index,
                       entry.components.component_count,
                       entry.components.largest_component_extent,
                       entry.components.bounds_extent,
                       entry.components.get_sparsity());
    }
}

/// Tells of the submeshes that got no field, or another than usual, for what they are. Also for a model that got none at all, as a
/// character does.
void log_special_submeshes(const sdf_bake_report& report, const std::string& source_name)
{
    if(report.skinned_count > 0)
    {
        APPLOG_INFO("  {0}: {1} skinned submeshes were not given a distance field. A field "
                    "bakes the bind pose and animation rewrites the surface every frame, so "
                    "it could only occlude as a rigid bind-pose statue. Skinned geometry "
                    "still receives GI. It does not occlude or bounce it.",
                    source_name,
                    report.skinned_count);
    }
    if(report.translucent_count > 0)
    {
        APPLOG_INFO("  {0}: {1} alpha-blended submeshes were not given a distance field. A "
                    "blended surface transmits light, so a field there would occlude bounces "
                    "that should pass through it. Alpha-cutout submeshes are unaffected.",
                    source_name,
                    report.translucent_count);
    }
    if(report.two_sided_by_material_count > 0)
    {
        APPLOG_INFO("  {0}: {1} submeshes were baked as unsigned shells because their material "
                    "disables culling.",
                    source_name,
                    report.two_sided_by_material_count);
    }
}

/// Tells where the limits kept a voxel from being as small as the settings ask for.
void log_coarsened_voxels(const mesh::load_data& data, const mesh_sdf_bake_settings& settings, const sdf_bake_report& report, const std::string& source_name)
{
    if(settings.target_voxel_size <= 0.0f)
    {
        return;
    }
    std::vector<float> coarsened;
    for(const auto& field : data.submesh_sdfs)
    {
        if(field.voxel_size > settings.target_voxel_size * honoured_voxel_slack)
        {
            coarsened.push_back(field.voxel_size);
        }
    }
    if(coarsened.empty())
    {
        return;
    }
    // How many and how typical: the coarsest alone is often one submesh with scattered parts.
    std::sort(coarsened.begin(), coarsened.end());
    APPLOG_INFO("  {0}: Voxel Size {1:.4f} was met on {2} of {3} submeshes. The "
                "other {4} were coarsened by the limits, typically to {5:.4f} and "
                "at worst to {6:.4f}. A submesh far coarser than the rest is "
                "usually one whose parts are scattered rather than one that needs "
                "a bigger budget -- check the scatter report above before raising "
                "Max Total Voxels.",
                source_name,
                settings.target_voxel_size,
                report.baked_count - coarsened.size(),
                report.baked_count,
                coarsened.size(),
                coarsened[coarsened.size() / 2],
                coarsened.back());
}

/// Tells what the fields take of the atlas, which all models of a scene share.
void log_brick_use(const sdf_bake_report& report, uint32_t lod, const std::string& source_name)
{
    if(report.scattered_count > 0)
    {
        APPLOG_WARNING("  {0}: {1} scattered submeshes hold {2} of the {3} bricks ({4}%). "
                       "Their voxel cannot resolve their own parts, so those bricks buy "
                       "phantom occluders rather than detail -- lowering Max Scatter below "
                       "the spreads listed above reclaims them AND removes the phantoms.",
                       source_name,
                       report.scattered_count,
                       report.scattered_bricks,
                       report.surface_bricks,
                       (report.scattered_bricks * 100) / report.surface_bricks);
    }
    APPLOG_INFO("  {0} bricks average per submesh, baked from LOD {1}. Lower the mesh's Max "
                "Total Voxels if the scene overruns the SDF atlas. Both the atlas footprint "
                "and the bake time scale with it. Raising Bake From LOD cuts the bake time "
                "alone.",
                report.surface_bricks / report.baked_count,
                lod);
}

/// The worst of the fields that are unlikely to follow their shape. All that lies within the shell of a triangle reads solid, so
/// gaps narrower than it, as between the cards of leaves, fill in.
void log_doubtful_fields(const sdf_bake_report& report, const mesh_sdf_bake_settings& settings, const std::string& source_name)
{
    if(report.doubtful.empty())
    {
        return;
    }
    // Both settings are named: the voxel is a share of the submesh's longest side, which Resolution sets, and the limit only ever
    // makes it coarser.
    APPLOG_WARNING("  {0}: {1} unsigned submeshes have a shell floored at their voxel "
                   "size rather than the authored {2:.3f}, so detail finer than twice "
                   "that fills in and traces as one solid block. Raise Resolution AND "
                   "Max Total Voxels together -- Max Total Voxels alone only coarsens. "
                   "If a submesh's extent is far larger than the geometry it draws, it "
                   "groups scattered parts and has to be split instead.",
                   source_name,
                   report.doubtful.size(),
                   settings.two_sided_thickness);
    for(size_t i = 0; i < math::min(report.doubtful.size(), most_listed_submeshes); ++i)
    {
        const auto& entry = report.doubtful[i];
        const char* note = entry.components.get_sparsity() > sparse_submesh_ratio ? "  <-- SCATTERED PARTS, VOXEL CANNOT RESOLVE THEM" : "";
        note = entry.is_oversized ? "  <-- FIELD IS NOT SIZED TO THIS SUBMESH" : note;
        APPLOG_WARNING("    submesh {0}: extent {1:.2f}, field {2:.2f}, voxel {3:.3f}, "
                       "shell {4:.3f} | {5} piece(s), largest {6:.2f}, spread {7:.0f}x{8}",
                       entry.submesh_index,
                       entry.extent,
                       entry.field_extent,
                       entry.voxel_size,
                       entry.thickness,
                       entry.components.component_count,
                       entry.components.largest_component_extent,
                       entry.components.get_sparsity(),
                       note);
    }
}

void log_baked_fields(const mesh::load_data& data,
                      const mesh_sdf_bake_settings& settings,
                      uint32_t lod,
                      const sdf_bake_report& report,
                      const std::string& source_name)
{
    APPLOG_INFO("Baked SDF for {0}: {1}/{2} submeshes, {3} surface bricks, {4} KB",
                source_name,
                report.baked_count,
                data.submeshes.size(),
                report.surface_bricks,
                report.memory_bytes / 1024);
    log_coarsened_voxels(data, settings, report, source_name);
    log_brick_use(report, lod, source_name);
    if(report.has_unasked_shells)
    {
        APPLOG_INFO("  {0} has doubled-sheet submeshes (every face paired with a coincident, "
                    "oppositely wound twin), so their SDFs were baked as unsigned shells: such "
                    "geometry renders from both sides and has no inside.",
                    source_name);
    }
    if(report.discarded_triangles > 0)
    {
        APPLOG_INFO("  {0} triangles carried no surface (zero-area slivers or non-finite "
                    "positions) and were excluded. They draw nothing, so including them only "
                    "widened the field bounds -- which is what sets the voxel size.",
                    report.discarded_triangles);
    }
    log_doubtful_fields(report, settings, source_name);
}

void log_failed_bake(const sdf_bake_report& report, const std::string& source_name)
{
    if(!report.refused.empty())
    {
        APPLOG_WARNING("No SDF for {0}: all {1} submeshes are too scattered to resolve. See the "
                       "detail above. The fix is splitting them by location, not a bake setting.",
                       source_name,
                       report.refused.size());
        return;
    }
    APPLOG_WARNING("Could not bake an SDF for {0}. The mesh will not contribute to "
                   "global illumination. Sub-voxel or non-closed geometry usually needs "
                   "a higher SDF resolution or the Two Sided flag.",
                   source_name);
}

/// Bakes a distance field for each submesh of @p data that can have one. Submeshes stand at the places of their own nodes, so one
/// field for the whole mesh would be right for one of them only.
void bake_submesh_fields(mesh::load_data& data,
                         const mesh_importer_meta::sdf_meta& importer,
                         const std::vector<importer::imported_material>& materials,
                         const std::vector<bool>& full_detail_submeshes,
                         const std::string& source_name)
{
    APPLOG_INFO("Baking SDF for {0}", source_name);
    APP_SCOPE_PERF("Bake Mesh SDF");
    data.submesh_sdfs.assign(data.submeshes.size(), mesh_sdf{});
    data.submesh_sdf_coarse_mips.assign(data.submeshes.size(), std::vector<mesh_sdf>{});

    const auto settings = make_bake_settings(importer);
    const uint32_t lod = get_available_lod(data, importer.lod_index);
    const auto jobs = make_bake_jobs(data, settings, lod, materials, full_detail_submeshes);
    const auto results = run_bake_jobs(data, jobs);
    const auto report = make_bake_report(data, settings, jobs, results);

    log_refused_submeshes(report, source_name);
    log_special_submeshes(report, source_name);
    if(report.baked_count == 0)
    {
        data.submesh_sdfs.clear();
        log_failed_bake(report, source_name);
        return;
    }
    log_baked_fields(data, settings, lod, report, source_name);
}

/// Builds the cards of submesh @p submesh_index from @p lod, for the sidedness of the material it imported with. A placement whose
/// material changes that gets the other cards from the runtime card library.
void build_submesh_cards(mesh::load_data& data,
                         const std::vector<importer::imported_material>& materials,
                         uint32_t max_cards,
                         uint32_t lod,
                         size_t submesh_index)
{
    gi_mesh_cards& cards = data.submesh_cards[submesh_index];
    cards.is_mostly_two_sided = get_material_traits(materials, data.submeshes[submesh_index].data_group_id).is_two_sided;
    // Only a submesh with a field takes part in the GI.
    if(!data.submesh_sdfs[submesh_index].is_sampleable())
    {
        return;
    }
    sdf_source_geometry geometry;
    if(extract_sdf_source_geometry(data, lod, submesh_index, geometry))
    {
        build_gi_mesh_cards(geometry, cards.is_mostly_two_sided, max_cards, cards);
    }
}

/// Builds the surface cache cards of every submesh that has a distance field, from one level of the whole mesh: full detail when a
/// submesh asks for it.
void build_mesh_cards(mesh::load_data& data,
                      const mesh_importer_meta::cards_meta& importer,
                      const std::vector<importer::imported_material>& materials,
                      const std::vector<bool>& full_detail_submeshes,
                      const std::string& source_name)
{
    APP_SCOPE_PERF("Build Surface Cache Cards");
    const auto start = std::chrono::steady_clock::now();
    const bool has_full_detail =
        std::find(full_detail_submeshes.begin(), full_detail_submeshes.end(), true) != full_detail_submeshes.end();
    const uint32_t lod = has_full_detail ? 0u : get_available_lod(data, importer.lod_index);
    data.submesh_cards.assign(data.submeshes.size(), gi_mesh_cards{});
    data.cards_lod_index = lod;

    // The most triangles take the longest.
    std::vector<uint32_t> costs(data.submeshes.size());
    for(size_t i = 0; i < costs.size(); ++i)
    {
        costs[i] = get_submesh_face_count(data, lod, i);
    }
    poolstl::for_each_costliest_first_par_if(true,
                                             costs,
                                             [&](size_t i)
                                             {
                                                 build_submesh_cards(data, materials, importer.max_cards, lod, i);
                                             });
    size_t card_count = 0;
    for(const gi_mesh_cards& cards : data.submesh_cards)
    {
        card_count += cards.cards.size();
    }
    const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);
    APPLOG_INFO("Built {0} surface cache cards for {1} ({2} submeshes, LOD {3}) in {4:.1f} ms",
                card_count,
                source_name,
                data.submeshes.size(),
                lod,
                elapsed.count());
}

} // namespace

void bake_mesh_gi(mesh::load_data& data,
                  const mesh_importer_meta& importer,
                  const std::vector<importer::imported_material>& materials,
                  const std::vector<bool>& full_detail_submeshes,
                  const std::string& source_name)
{
    if(importer.sdf.generate_sdf && !data.submeshes.empty())
    {
        bake_submesh_fields(data, importer.sdf, materials, full_detail_submeshes, source_name);
    }
    data.are_cards_disabled = !importer.cards.generate_cards;
    if(importer.cards.generate_cards && !data.submesh_sdfs.empty())
    {
        build_mesh_cards(data, importer.cards, materials, full_detail_submeshes, source_name);
    }
}

} // namespace unravel::asset_compiler
