#pragma once
#include <engine/engine_export.h>

#include <engine/foliage/foliage_renderer.h>
#include <engine/rendering/batch_collector.h>
#include <engine/rendering/gpu_program.h>
#include <engine/rendering/instanced_mesh_source.h>
#include <engine/rendering/light.h>
#include <engine/rendering/material_graph/graph_material_programs.h>
#include <engine/rendering/model_render_records.h>
#include <engine/rendering/shadow_cluster_draws.h>

#include <context/context.hpp>

#include <array>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

namespace unravel
{
class shadow_geometry_source;
struct feature_limits;

namespace shadow
{
struct shadow_visibility_data;

/// The uniforms a light's shadows are read with and its maps are drawn with. Every light sets the same ones to its own
/// values before a draw.
struct shadow_uniforms : uniforms_cache
{
    /// The maps of one light: its cascades, or the faces of a point light.
    static constexpr std::size_t MAP_COUNT = 4;
    using map_uniforms = std::array<gfx::program::uniform_ptr, MAP_COUNT>;

    void cache_uniforms();

    /// z: Shadow Strength, w: cascades.
    gfx::program::uniform_ptr u_params0;
    /// x: depth bias, y: normal offset (both in texels), z and w: the VSM or ESM filter's own parameters.
    gfx::program::uniform_ptr u_params1;
    /// x: contrast of the Inspector's preview, y: whether the coverage shows, z: a texel in the map's uv, w: where the
    /// last cascade starts to fade.
    gfx::program::uniform_ptr u_params2;
    /// z and w: the filter's or the blur's reach across the map and down it.
    gfx::program::uniform_ptr u_sm_sampling_params;
    gfx::program::uniform_ptr u_csm_far_distances;
    /// The depth those distances are measured in (view_depth_axis::make_row).
    gfx::program::uniform_ptr u_csm_depth_row;
    gfx::program::uniform_ptr u_shadow_bias_params;
    gfx::program::uniform_ptr u_csm_texel_world;
    gfx::program::uniform_ptr u_persp_texel_params;
    gfx::program::uniform_ptr u_shadow_axis_u;
    gfx::program::uniform_ptr u_shadow_axis_v;
    gfx::program::uniform_ptr u_light_mtx;
    map_uniforms u_shadow_map_matrices;
    /// The directions of a point light's faces: green, yellow, blue, red.
    map_uniforms u_tetra_normals;
    /// The light's tile in atlas uv (common_shadow.sh shadowMapFetchUV).
    gfx::program::uniform_ptr u_shadow_atlas_rect;
    /// Each map, and the same read through a comparison sampler.
    map_uniforms s_shadow_maps;
    map_uniforms s_shadow_depths;
    /// The static copy a map is restored from (fs_shadowmaps_restore).
    gfx::program::uniform_ptr s_static_depth;
};

/// The programs that draw the lights' shadow maps.
struct shadow_programs
{
    /// A program for each way a map packs its depth (pack_depth).
    using packed_programs = std::array<gpu_program::ptr, std::size_t(pack_depth::count)>;
    /// And for each kind of depth it stores (sm_depth).
    using caster_programs = std::array<packed_programs, std::size_t(sm_depth::count)>;

    explicit shadow_programs(rtti::context& ctx);

    /**
     * @brief A run's wish for the programs a project may leave unused: the skinned batching ones when batching is on, those of
     * clusters when the run @p draws_clusters, the soft shadow (VSM) ones when the run @p allows_soft_shadows and @p has_soft_shadows, a light that casts them.
     * Once built, those stay for as long as some run allows them: a light that switches does not build them again. The
     * programs are built while a run of this or the last frame wishes for them, so views of differing limits do not
     * rebuild them every frame, and released one frame after none does. They are unbuilt at first.
     */
    void request(bool allows_soft_shadows, bool has_soft_shadows, bool skinned_batching, bool draws_clusters);

    /// Splits a stencil-packed point light's map between its faces.
    gpu_program::ptr stencil_mask;
    /// Copies a light's static copy back into its atlas tile (shadow map caching).
    gpu_program::ptr restore;
    packed_programs vertical_blur;
    packed_programs horizontal_blur;
    /// Shows a map as an image (the Inspector's preview, which wants it: it is unbuilt until then).
    gpu_program::ptr draw_depth;

    /// The casters, by how they are drawn (vs_shadowmaps_packdepth.eshader).
    caster_programs casters;
    caster_programs casters_skinned;
    caster_programs casters_instanced;
    /// Casters drawn from clusters (shadow_cluster_draws).
    caster_programs casters_clustered;
    /// Instanced skinned casters, the bones from the skinning palette buffer.
    caster_programs casters_skinned_instanced;
    /// Baked animation casters, the bones from the baked animation store.
    caster_programs casters_baked_instanced;
    /// Foliage casters, each plant read from its component's store. Each builds at its first draw.
    caster_programs casters_foliage;
    /// The FOLIAGE variants' uniforms, made before the programs that read them.
    foliage_draw_uniforms foliage_uniforms;
    /// The shadow casters of graph materials whose Opacity Mask clips (their shaders' shadow variants).
    graph_material_programs graph_materials;

private:
    /// What runs wish for (request).
    struct wishes
    {
        bool soft_shadows{};
        bool skinned_batching{};
        bool clusters{};

        friend auto operator==(const wishes& lhs, const wishes& rhs) -> bool = default;
    };
    /// Builds or releases the programs @p wanted names.
    void apply(const wishes& wanted);

    wishes built_{};
    wishes this_frame_{};
    wishes last_frame_{};
    std::uint32_t frame_{std::numeric_limits<std::uint32_t>::max()};
};

/// Geometry built for the frame (shadow_visibility_data::geometry), gathered for the views of its mask.
struct geometry_caster
{
    const shadow_geometry_source* source = nullptr;
    uint8_t view_mask = 0;
};

/// A model no batch takes, gathered for the views of its mask.
struct individual_caster
{
    const shadow_visibility_data* element = nullptr;
    uint32_t lod_index = 0;
    uint8_t view_mask = 0;
    model_draw_ways ways;
};

/// A mesh whose clusters some of the maps were to be drawn from, a bit each.
struct asked_mesh
{
    const mesh* shape = nullptr;
    uint8_t view_mask = 0;
};

/// A caster that the maps take, by its place in the light's list, and the views that draw it, a bit each.
struct taken_caster
{
    uint32_t index = 0;
    uint8_t view_mask = 0;
};

/// What the maps of one light are about to draw. The lights take turns with the same lists, which keep their room.
struct gathered_casters
{
    gathered_casters();

    void clear();

    /// One entry a view, a cascade or a face: the batched submeshes, those drawn from clusters (shadow_cluster_draws),
    /// the skinned ones (skinned mesh batching), and the runs of packed instances the instanced sources add.
    std::vector<shadow_batch_collector> batches;
    std::vector<shadow_batch_collector> cluster_batches;
    /// The meshes whose clusters the maps were to be drawn from. One may be there more than once.
    std::vector<asked_mesh> asked;
    std::vector<shadow_batch_collector> skinned_batches;
    std::vector<instanced_run_list> runs;
    std::vector<individual_caster> individuals;
    std::vector<geometry_caster> geometry;
    std::vector<taken_caster> taken;
};

/// Which lights of a run cast shadows, in view or not.
struct casting_lights
{
    bool has_any = false;
    /// One of them casts soft shadows (VSM).
    bool has_soft = false;
};

/**
 * @brief What the shadow maps of every light share: one set of uniforms, one of programs and the lists their casters
 * are gathered into (rendering_system owns it, each pipeline and each shadowmap_generator holds on to it).
 */
class shadow_resources
{
public:
    /// Makes the uniforms: before any program that reads shadows, since OpenGL wires a program only from the uniforms
    /// registered before it links.
    shadow_resources();

    auto get_uniforms() const -> const shadow_uniforms&;

    /// The programs, made by the first call.
    auto get_programs() -> shadow_programs&;

    auto get_casters() -> gathered_casters&;

    /**
     * @brief Starts the shadows of a pipeline run. The programs are made by the first run with @p lights that cast, so
     * the frame a scene appears in pays for them rather than the one a light comes into view in, and a project whose
     * lights cast no shadows never does. Wishes for the ones the run may use (shadow_programs::request), and releases
     * those no caster used for a while.
     * @param clusters What the run draws its rigid casters from clusters with; without a store it draws their levels of detail.
     */
    void begin_run(const feature_limits& limits, const casting_lights& lights, const shadow_cluster_run& clusters);

    /// What draws casters from clusters; null while the run draws none.
    auto get_cluster_draws() const -> shadow_cluster_draws*;
    /// Lets go of it, for a project that does not draw from clusters any more.
    void release_cluster_draws();

private:
    shadow_uniforms uniforms_;
    std::unique_ptr<shadow_programs> programs_;
    gathered_casters casters_;
    /// Made by the first run that draws from clusters.
    std::unique_ptr<shadow_cluster_draws> cluster_draws_;
};

} // namespace shadow
} // namespace unravel
